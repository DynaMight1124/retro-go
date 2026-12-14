/* 64x64 affine-lit raster span adapted from frank-carma's frank_draw_pow2.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "esp_cpu.h"
#include "carma_profile.h"
#include "carma_dual_profile.h"

static inline __attribute__((always_inline)) uint32_t RotateActorDepth(uint32_t x) {
    return (x >> 16) | (x << 16);
}

/* z (rotated) += dz with the carry of the add added in (DIR_F), or -= dz
 * with the borrow taken off (DIR_B) */
static inline __attribute__((always_inline)) uint32_t StepActorDepth(uint32_t z, uint32_t dz, int dirn) {
    if (dirn == DIR_F) {
        uint32_t s = z + dz;
        return s + (s < dz);
    } else {
        uint32_t s = z - dz;
        return s - (z < dz);
    }
}

typedef struct {
    const uint8_t *tex, *shade;
    uint8_t *colour, *depth;
    uint32_t cstride, dstride, scan, dep;
    uint32_t minor, dminor, xm, xm_f, dxm, dxm_f;
    uint32_t z, i, u, v, dzx, dix, dux, dvx;
    uint32_t dzy[2], diy[2], duy[2], dvy[2];
    uint32_t rows;
    int direction;
} actor_span_t;

static inline actor_span_t CaptureActorSpan(uint32_t minor, uint32_t step, int32_t count, int dirn)
{
    return (actor_span_t){
        .tex = work.texture.base, .shade = work.shade_table,
        .colour = work.colour.base, .depth = work.depth.base,
        .cstride = work.colour.stride_b, .dstride = work.depth.stride_b,
        .scan = workspace.scanAddress, .dep = workspace.depthAddress,
        .minor = minor, .dminor = step,
        .xm = workspace.xm, .xm_f = workspace.xm_f,
        .dxm = workspace.d_xm, .dxm_f = workspace.d_xm_f,
        .z = workspace.s_z, .i = workspace.s_i, .u = workspace.s_u, .v = workspace.s_v,
        .dzx = workspace.d_z_x, .dix = workspace.d_i_x,
        .dux = workspace.d_u_x, .dvx = workspace.d_v_x,
        .dzy = {workspace.d_z_y_0, workspace.d_z_y_1},
        .diy = {workspace.d_i_y_0, workspace.d_i_y_1},
        .duy = {workspace.d_u_y_0, workspace.d_u_y_1},
        .dvy = {workspace.d_v_y_0, workspace.d_v_y_1},
        .rows = (uint32_t)count + 1, .direction = dirn,
    };
}

static inline __attribute__((always_inline)) void DrawActorSpan64(const actor_span_t *span, int dirn)
{
    uint32_t minor = span->minor, xm = span->xm, xm_f = span->xm_f;
    uint32_t s_z = span->z, s_i = span->i, s_u = span->u, s_v = span->v;
    uint32_t scan = span->scan, dep = span->dep;

    for (uint32_t row = 0; row < span->rows; ++row) {
        int32_t first = xm >> 16;
        int32_t last = minor >> 16;
        uint32_t z = RotateActorDepth(s_z);
        uint32_t u = s_u, v = s_v, i = s_i;
        for (int32_t x = first; dirn == DIR_F ? x <= last : x >= last; x += dirn == DIR_F ? 1 : -1) {
            uint16_t *pixel_depth = (uint16_t *)(span->depth + (dep + 2u * (uint32_t)x));
            uint16_t zi = (uint16_t)z;
            if (zi <= *pixel_depth) {
                uint8_t t = span->tex[((u >> 16) & 63u) | ((v >> 10) & 4032u)];
                if (t != 0) {
                    *pixel_depth = zi;
                    span->colour[scan + (uint32_t)x] = span->shade[t | ((i >> 8) & 0xff00u)];
                }
            }
            z = StepActorDepth(z, span->dzx, dirn);
            i += dirn == DIR_F ? span->dix : -span->dix;
            u += dirn == DIR_F ? span->dux : -span->dux;
            v += dirn == DIR_F ? span->dvx : -span->dvx;
        }
        uint32_t fraction = xm_f + span->dxm_f;
        bool carry = fraction < span->dxm_f;
        xm_f = fraction;
        s_i += span->diy[carry];
        s_z += span->dzy[carry];
        s_u += span->duy[carry];
        s_v += span->dvy[carry];
        dep += span->dstride;
        scan += span->cstride;
        minor += span->dminor;
        xm += span->dxm;
    }
}

static void DrawCapturedActorSpan(const actor_span_t *span)
{
    if (span->direction == DIR_F)
        DrawActorSpan64(span, DIR_F);
    else
        DrawActorSpan64(span, DIR_B);
}

static inline void AdvanceActorSpan(const actor_span_t *span, uint32_t *minor, int32_t *count)
{
    // The high half counts every fractional edge carry across the trapezoid.
    uint64_t fraction = span->xm_f + (uint64_t)span->rows * span->dxm_f;
    uint32_t carry = fraction >> 32;
    uint32_t no_carry = span->rows - carry;
    *minor = span->minor + span->rows * span->dminor;
    *count = -1;
    workspace.xm = span->xm + span->rows * span->dxm;
    workspace.xm_f = (uint32_t)fraction;
    workspace.s_z = span->z + no_carry * span->dzy[0] + carry * span->dzy[1];
    workspace.s_i = workspace.c_i = span->i + no_carry * span->diy[0] + carry * span->diy[1];
    workspace.s_u = workspace.c_u = span->u + no_carry * span->duy[0] + carry * span->duy[1];
    workspace.s_v = workspace.c_v = span->v + no_carry * span->dvy[0] + carry * span->dvy[1];
    workspace.scanAddress = span->scan + span->rows * span->cstride;
    workspace.depthAddress = span->dep + span->rows * span->dstride;
}

static void DrawOptimizedActorSpan(uint32_t *minor, uint32_t step, int32_t *count, int dirn)
{
    if (*count < 0)
        return;
    actor_span_t span = CaptureActorSpan(*minor, step, *count, dirn);
    DrawCapturedActorSpan(&span);
    AdvanceActorSpan(&span, minor, count);
}

#include "carma_actor_queue.inc"

static void DrawLitSpan(uint32_t *minor, uint32_t *step, int dirn, int32_t *count, int pow2)
{
    if (pow2 == 6 && carma_optimized_actor_span_enabled() && carma_profile_actor_active()) {
        if (actor_queue_active) {
            if (*count >= 0)
                QueueActorSpan(minor, *step, count, dirn);
            return;
        }
        DrawOptimizedActorSpan(minor, *step, count, dirn);
        return;
    }
    DRAW_ZTI_I8_D16_POW2(minor, step, dirn, count, pow2);
}
