/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native triangle setup adapted from frank-carma's frank_setup_float.h
 * and fpsetup.c. The caller supplies clipped, screen-space vertices.
 */
#include <math.h>
#include <stdint.h>
#include <stdbool.h>

static inline uint32_t frank_fixed16(float x) {
    float y = x * 65536.0f;
    if (y > -2147483520.0f && y < 2147483520.0f)
        return (uint32_t)(int32_t)(y >= 0.0f ? y + 0.5f : y - 0.5f);
    return (uint32_t)(int64_t)y;
}

/* floor of a positive float as the x87 code does it, with integer operations */
static inline uint32_t frank_float_floor(float f) {
    union { float f; uint32_t u; } b = { f };
    uint32_t sh = ((((127u + 23u) << 23) | 0x07fffffu) - b.u) >> 23;
    return ((b.u & 0x007fffffu) | (1u << 23)) >> (sh & 31);
}

static inline uint32_t frank_float_bits(float f) {
    union { float f; uint32_t u; } b = { f };
    return b.u;
}


static inline bool SetupNativeTriangle(brp_vertex *v0, brp_vertex *v1, brp_vertex *v2, brp_vertex **sorted)
{
    const float x0 = v0->comp_f[C_SX], y0 = v0->comp_f[C_SY];
    const float dx1 = v1->comp_f[C_SX] - x0, dx2 = v2->comp_f[C_SX] - x0;
    const float dy1 = v1->comp_f[C_SY] - y0, dy2 = v2->comp_f[C_SY] - y0;
    const float area = fmaf(dx1, dy2, -(dx2 * dy1));
    // Keep the original path for ill-conditioned and degenerate triangles.
    if (!(fabsf(area) >= 0.125f) || y0 < 1.0f || v1->comp_f[C_SY] < 1.0f || v2->comp_f[C_SY] < 1.0f) {
        return false;
    }
    const float a = 1.0f / area;

    /* the order of the vertices in Y: the compares of the float bits */
    const uint32_t b0 = frank_float_bits(y0), b1 = frank_float_bits(v1->comp_f[C_SY]),
                   b2 = frank_float_bits(v2->comp_f[C_SY]);
    const uint32_t order = (uint32_t)(b1 < b0) << 2 | (uint32_t)(b2 < b0) << 1 | (uint32_t)(b2 < b1);
    brp_vertex *const vt = workspace.v0_array[sort_table_0[order]];
    brp_vertex *const vm = workspace.v0_array[sort_table_1[order]];
    brp_vertex *const vb = workspace.v0_array[sort_table_2[order]];

    const float xt = vt->comp_f[C_SX], yt = vt->comp_f[C_SY];
    const float xm = vm->comp_f[C_SX], ym = vm->comp_f[C_SY];
    const float xb = vb->comp_f[C_SX], yb = vb->comp_f[C_SY];
    uint32_t y_t = frank_float_floor(yt), y_m = frank_float_floor(ym);
    const uint32_t y_b = frank_float_floor(yb);
    float dsy1 = ym - yt, dsy2 = yb - ym;
    if (y_t == y_m) {
        if (y_t == y_b) {
            workspace.topCount = -1;
            workspace.bottomCount = -1;
            return true;
        }
        dsy1 = 1.0f;
    } else if (y_m == y_b) {
        dsy2 = 1.0f;
    }
    const float dsy3 = yb - yt;

    if (dsy1 < 0.015625f || dsy2 < 0.015625f || dsy3 < 0.015625f) {
        // Nearly horizontal edges may overflow the signed 16.16 slope.
        return false;
    }
    const uint32_t dir = (flip_table[order] ^ frank_float_bits(a)) >> 31;
    workspace.flip = dir;

    /* the edge gradients: top to middle, top to bottom (major), middle to bottom */
    const float g1 = (xm - xt) / dsy1;
    const float gm = (xb - xt) / dsy3;
    const float g2 = (xb - xm) / dsy2;

    /* the counts */
    y_t++;
    workspace.t_y = y_t;
    workspace.topCount = (int32_t)(y_m - y_t);
    y_m++;
    workspace.bottomCount = (int32_t)(y_b - y_m);

    /* the X intercepts with the top and middle scanlines */
    const float t_dy = (float)(int32_t)y_t - yt;
    const float m_dy = (float)(int32_t)y_m - ym;
    const uint32_t fxt = frank_fixed16(xt);
    const uint32_t d_x1 = frank_fixed16(g1), d_xm = frank_fixed16(gm), d_x2 = frank_fixed16(g2);
    workspace.x1 = fxt + frank_fixed16(t_dy * g1) + (dir ? 0x10000u : 0);
    workspace.xm = fxt + frank_fixed16(t_dy * gm) + (dir ? 0 : 0x10000u);
    workspace.x2 = frank_fixed16(xm) + frank_fixed16(m_dy * g2) + (dir ? 0x10000u : 0);
    workspace.d_x1 = d_x1;
    workspace.d_xm = d_xm;
    workspace.d_x2 = d_x2;

    /* the start's X offset, the X steps of the major edge */
    const int32_t t_x = (int32_t)workspace.xm >> 16;
    const int32_t xstep = (int32_t)d_xm >> 16;
    const float t_dx = (float)t_x - xt;
    const float ix1 = dx1 * a, ix2 = dx2 * a, iy1 = dy1 * a, iy2 = dy2 * a;
    if (sorted) {
        sorted[0] = vt;
        sorted[1] = vm;
        sorted[2] = vb;
        work.tsl.direction = dir;
        workspace.flip = flip_table[order];
        workspace.iarea = frank_float_bits(a);
        workspace.t_dx = frank_float_bits(t_dx);
        workspace.t_dy = frank_float_bits(t_dy);
        workspace.xstep_0 = frank_float_bits((float)xstep);
        workspace.xstep_1 = frank_float_bits((float)(xstep + 1));
    }
    // BRender stores two vertical increments for the major edge carry.
    const int components[] = { C_SZ, C_U, C_V, C_I };
    uint32_t *starts[] = { &workspace.s_z, &workspace.s_u, &workspace.s_v, &workspace.s_i };
    uint32_t *steps[] = { &workspace.d_z_x, &workspace.d_u_x, &workspace.d_v_x, &workspace.d_i_x };
    uint32_t *even[] = { &workspace.d_z_y_0, &workspace.d_u_y_0, &workspace.d_v_y_0, &workspace.d_i_y_0 };
    uint32_t *odd[] = { &workspace.d_z_y_1, &workspace.d_u_y_1, &workspace.d_v_y_1, &workspace.d_i_y_1 };
    for (int i = 0; i < (sorted ? 3 : 4); ++i) {
        const int c = components[i];
        const float b = v1->comp_f[c] - v0->comp_f[c];
        const float d = v2->comp_f[c] - v0->comp_f[c];
        const float x = b * iy2 - d * iy1;
        const float y = d * ix1 - b * ix2;
        const float start = vt->comp_f[c] + x * t_dx + y * t_dy;
        *starts[i] = frank_fixed16(start) ^ (c == C_SZ ? 0x80000000u : 0);
        *steps[i] = frank_fixed16(x);
        *even[i] = frank_fixed16(y + x * xstep);
        *odd[i] = frank_fixed16(y + x * (xstep + 1));
    }
    return true;
}
