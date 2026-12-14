#include <stddef.h>
#include <stdlib.h>
#include "carma_dual_profile.h"
#include "carma_profile.h"
#include "esp_cpu.h"

enum { TRIANGLE_ROWS = 200, MIN_PARALLEL_ROWS = 24, MIN_PARALLEL_PIXELS = 768 };

typedef struct {
    struct perspective_scan tsl;
    struct scan_parameter pu, pv, pq;
    struct { void *base; } texture;
    uint8_t *blend_table;
    uint32_t start_z;
    x86_reg a, b, c, d, bp, di, si;
    int dirn, udirn, vdirn;
} triangle_row_t;

typedef struct {
    char *start, *end, *zstart;
    void *texture;
    int32_t u, v, q, du, dv, dq;
    int32_t dz, denominator_step, source;
    uint32_t start_z;
    uint8_t dirn, udirn, vdirn;
} compact_row_t;

static struct {
    void *rows;
    unsigned count, pixels;
    bool compact;
} triangle;
static bool collecting_rows;
static bool profile_track_triangle;
// Sample queued rows before either core starts drawing this triangle.
// Match the rotated 16-bit depth and carry rules used by DrawSubdividedRow.
static void SampleTrackDepth(const compact_row_t *row, unsigned pixels)
{
    const uint16_t *depth = (const uint16_t *)row->zstart;
    uint32_t z = (row->start_z >> 16) | (row->start_z << 16);
    uint32_t dz = row->dz;
    unsigned rejected = 0;
    for (unsigned i = 0; i < pixels; ++i) {
        int offset = row->dirn == DIR_F ? (int)i : -(int)i;
        rejected += (uint16_t)z > depth[offset];
        if (row->dirn == DIR_F) {
            uint32_t next = z + dz;
            z = next + (next < dz);
        } else {
            uint32_t next = z - dz;
            z = next - (z < dz);
        }
    }
    carma_profile_depth_sample(pixels, rejected);
}

// Adapted from frank-carma's subdivided perspective span.
enum { PERSPECTIVE_BLOCK = 16 };
static inline bool DrawSubdividedRow(int dirn, const struct perspective_scan *scan,
                                     const struct scan_parameter *u_param,
                                     const struct scan_parameter *v_param,
                                     const struct scan_parameter *q_param,
                                     const uint8_t *tex, uint32_t start_z)
{
    enum { lw = 6, wm = 63 };
    const uint32_t src = scan->source;
    uint8_t *dest = (uint8_t *)scan->start;
    const uint8_t *const end = (const uint8_t *)scan->end;
    uint16_t *zd = (uint16_t *)scan->zstart;
    uint32_t z = ((uint32_t)start_z >> 16) | ((uint32_t)start_z << 16);
    const uint32_t dz = scan->dz;
    int n = (dirn == DIR_F ? (int)(end - dest) : (int)(dest - end)) + 1;
    float q = (float)(int32_t)q_param->current, dq = (float)(int32_t)q_param->grad_x;
    float pu = (float)(int32_t)u_param->current, du = (float)(int32_t)u_param->grad_x;
    float pv = (float)(int32_t)v_param->current, dv = (float)(int32_t)v_param->grad_x;
    if (dirn == DIR_B) {
        dq = -dq;
        du = -du;
        dv = -dv;
    }
    if (n < 1)
        n = 1;
    // With positive Q, each texture coordinate is monotonic along the row.
    // Bound both endpoints before converting to fixed point or writing pixels.
    float last = (float)(n - 1);
    float q_end = q + dq * last;
    if (q <= 0 || q_end <= 0 ||
        __builtin_fabsf(pu) > 8000.0f * q || __builtin_fabsf(pv) > 8000.0f * q ||
        __builtin_fabsf(pu + du * last) > 8000.0f * q_end ||
        __builtin_fabsf(pv + dv * last) > 8000.0f * q_end)
        return false;

    /* in 16.16, with 1024 texels added (positive for the conversion) */
    const float bu = (float)(src & wm) + 1024.0f, bv = (float)((src >> lw) & wm) + 1024.0f;
    float iq = 1.0f / q;
    int32_t u = (int32_t)((pu * iq + bu) * 65536.0f), v = (int32_t)((pv * iq + bv) * 65536.0f);
    while (n > 0) {
        int m = n < PERSPECTIVE_BLOCK ? n : PERSPECTIVE_BLOCK;
        /* the next block's first pixel, or this span's last */
        const int ahead = n > m ? m : m - 1;
        int32_t u1 = u, v1 = v, su = 0, sv = 0;
        if (ahead > 0) {
            q += dq * (float)ahead;
            pu += du * (float)ahead;
            pv += dv * (float)ahead;
            iq = 1.0f / q;
            u1 = (int32_t)((pu * iq + bu) * 65536.0f);
            v1 = (int32_t)((pv * iq + bv) * 65536.0f);
            if (ahead == PERSPECTIVE_BLOCK) {
                su = (u1 - u) >> 4;
                sv = (v1 - v) >> 4;
            } else {
                su = (u1 - u) / ahead;
                sv = (v1 - v) / ahead;
            }
        }
        n -= m;
        do {
            const uint8_t t = tex[((((uint32_t)v >> 16) & wm) << lw) | (((uint32_t)u >> 16) & wm)];
            if ((uint16_t)z <= *zd && t != 0) {
                *zd = (uint16_t)z;
                *dest = t;
            }
            if (dirn == DIR_F) {
                dest++;
                zd++;
                uint32_t s2 = z + dz;
                z = s2 + (s2 < dz);
            } else {
                dest--;
                zd--;
                uint32_t s2 = z - dz;
                z = s2 - (z < dz);
            }
            u += su;
            v += sv;
        } while (--m);
        u = u1;
        v = v1;
    }
    return true;
}

static void DrawQueuedRow(const triangle_row_t *input, bool subdivided)
{
    if (subdivided &&
        DrawSubdividedRow(input->dirn, &input->tsl, &input->pu, &input->pv,
                          &input->pq, input->texture.base, input->start_z))
        return;

    triangle_row_t row = *input;
    x86_reg eax = row.a, ebx = row.b, ecx = row.c, edx = row.d;
    x86_reg ebp = row.bp, edi = row.di, esi = row.si;
    struct { int cf; uint32_t x86_swap; } x86_state = {0};
    int dirn = row.dirn, udirn = row.udirn, vdirn = row.vdirn;
    const tSize_specific_params *sized_params = &size_specific_params[eTrapezium_size_64x64];
    const tFog_enabled fogging = eFog_no;
    const tBlend_enabled blend = eBlend_no;

    // Use the same arithmetic with private registers and scanline workspace.
#define work row
#undef work_pz_current
#define work_pz_current row.start_z
#include "scanline_zpt_body.inc"
#undef work
#undef work_pz_current
#define work_pz_current workspace.s_z
}

static void DrawCompactRow(const compact_row_t *input, bool subdivided)
{
    struct perspective_scan scan = {
        .start = input->start, .end = input->end, .zstart = input->zstart,
        .dz = input->dz, .ddenominator = input->denominator_step, .source = input->source,
    };
    struct scan_parameter pu = {.current = input->u, .grad_x = input->du};
    struct scan_parameter pv = {.current = input->v, .grad_x = input->dv};
    struct scan_parameter pq = {.current = input->q, .grad_x = input->dq};
    if (subdivided &&
        DrawSubdividedRow(input->dirn, &scan, &pu, &pv, &pq, input->texture, input->start_z))
        return;

    // The exact loop initializes its registers from these scanline inputs.
    const triangle_row_t row = {
        .tsl = scan, .pu = pu, .pv = pv, .pq = pq,
        .texture = {input->texture}, .start_z = input->start_z,
        .dirn = input->dirn, .udirn = input->udirn, .vdirn = input->vdirn,
    };
    DrawQueuedRow(&row, false);
}

static void CaptureFullRow(triangle_row_t *row, int dirn, int udirn, int vdirn)
{
    *row = (triangle_row_t){
        .tsl = work.tsl, .pu = work.pu, .pv = work.pv, .pq = work.pq,
        .texture = {work.texture.base}, .start_z = work_pz_current,
        .a = eax, .b = ebx, .c = ecx, .d = edx, .bp = ebp, .di = edi, .si = esi,
        .dirn = dirn, .udirn = udirn, .vdirn = vdirn,
    };
}

static void DrawQueuedRows(void *context, unsigned first, unsigned stride)
{
    (void)context;
    bool subdivided = carma_subdivided_perspective_enabled();
    if (triangle.compact) {
        const compact_row_t *rows = triangle.rows;
        for (unsigned i = first; i < triangle.count; i += stride)
            DrawCompactRow(&rows[i], subdivided);
    } else {
        const triangle_row_t *rows = triangle.rows;
        for (unsigned i = first; i < triangle.count; i += stride)
            DrawQueuedRow(&rows[i], subdivided);
    }
}

static void BeginParallelTriangle(void)
{
    int rows = (work_top_count >= 0 ? work_top_count + 1 : 0)
             + (work_bot_count >= 0 ? work_bot_count + 1 : 0);
    if (rows < MIN_PARALLEL_ROWS || rows > TRIANGLE_ROWS || !carma_dual_track_active()
        || !carma_dual_ready())
        return;
    bool compact = carma_subdivided_perspective_enabled();
    if (triangle.compact != compact) {
        // All work from the previous triangle has joined before this point.
        free(triangle.rows);
        triangle.rows = NULL;
        triangle.compact = compact;
    }
    if (!triangle.rows) {
        size_t row_size = compact ? sizeof(compact_row_t) : sizeof(triangle_row_t);
        triangle.rows = carma_dual_alloc(TRIANGLE_ROWS * row_size);
        if (!triangle.rows)
            return;
    }
    triangle.count = 0;
    triangle.pixels = 0;
    collecting_rows = true;
}

static void DrawPerspectiveRow(int dirn, tSize_specific_params *params, int udirn, int vdirn,
                               tFog_enabled fogging, tBlend_enabled blend)
{
    if (collecting_rows) {
        if (triangle.count < TRIANGLE_ROWS) {
            ptrdiff_t delta = work.tsl.end - work.tsl.start;
            unsigned pixels = (unsigned)(dirn == DIR_F ? delta : -delta) + 1;
            unsigned index = triangle.count++;
            if (triangle.compact) {
                compact_row_t *rows = triangle.rows;
                rows[index] = (compact_row_t){
                    .start = work.tsl.start, .end = work.tsl.end, .zstart = work.tsl.zstart,
                    .texture = work.texture.base, .start_z = work_pz_current,
                    .u = work.pu.current, .v = work.pv.current, .q = work.pq.current,
                    .du = work.pu.grad_x, .dv = work.pv.grad_x, .dq = work.pq.grad_x,
                    .dz = work.tsl.dz, .source = work.tsl.source, .denominator_step = work.tsl.ddenominator,
                    .dirn = dirn, .udirn = udirn, .vdirn = vdirn,
                };
            } else {
                triangle_row_t *rows = triangle.rows;
                CaptureFullRow(&rows[index], dirn, udirn, vdirn);
            }
            triangle.pixels += pixels;
            static unsigned sample_phase;
            if (profile_track_triangle && triangle.compact && ++sample_phase == 31) {
                sample_phase = 0;
                if (pixels && pixels <= 320)
                    SampleTrackDepth(&((compact_row_t *)triangle.rows)[index], pixels);
            }
            return;
        }

        // Finish buffered rows before falling back to immediate drawing.
        DrawQueuedRows(NULL, 0, 1);
        collecting_rows = false;
    }
    if (!(params == &size_specific_params[eTrapezium_size_64x64] &&
        fogging == eFog_no && blend == eBlend_no &&
        carma_subdivided_perspective_enabled() &&
        DrawSubdividedRow(dirn, &work.tsl, &work.pu, &work.pv, &work.pq,
                          work.texture.base, work_pz_current)))
        ScanlineRender_ZPT_I8_D16(dirn, params, udirn, vdirn, fogging, blend);
}

static void FinishParallelTriangle(void)
{
    if (!collecting_rows)
        return;
    collecting_rows = false;
    if (triangle.count < 2 || triangle.pixels < MIN_PARALLEL_PIXELS
        || !carma_dual_run(DrawQueuedRows, NULL))
        DrawQueuedRows(NULL, 0, 1);
}
