/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* The PIE CFG register of the current core, for the boot checks of the PIE
   kernels. Host tests define pie_cfg_read() and pie_cfg_write(). */

#ifndef PIE_CFG_H
#define PIE_CFG_H

#include <stdint.h>

/* vxrm, bits 7:4: the rounding mode of instructions with rm = DYNAMIC */
#define PIE_CFG_VXRM 0xf0
/* vxsat_en, vxrm, mis_ld and mis_st; rm_exc and vxsat are read-only */
#define PIE_CFG_WRITABLE 0x1f3

#ifdef ESP_PLATFORM
/* PIE instructions take x8-x15 only: bind a4 on GCC 14 */
static inline uint32_t pie_cfg_read(void)
{
    register uint32_t v __asm__("a4");

    __asm__ volatile("esp.movx.r.cfg %0" : "=r"(v) : : "memory");
    return v;
}

static inline void pie_cfg_write(uint32_t v)
{
    register uint32_t arg __asm__("a4") = v;
    __asm__ volatile("esp.movx.w.cfg %0" : : "r"(arg) : "memory");
}
#else
uint32_t pie_cfg_read(void);
void pie_cfg_write(uint32_t v);
#endif

/* Selects rounding mode m (0-7) for one kernel call of a check. Returns
   CFG before. */
static inline uint32_t pie_cfg_check_begin(unsigned m)
{
    uint32_t cfg = pie_cfg_read();

    pie_cfg_write((cfg & ~PIE_CFG_VXRM) | (m & 7) << 4);
    return cfg;
}

/* Writes cfg back. Returns 1 if the call left the writable fields as
   pie_cfg_check_begin(m) set them. */
static inline int pie_cfg_check_end(uint32_t cfg, unsigned m)
{
    uint32_t now = pie_cfg_read();

    pie_cfg_write(cfg);
    return !((now ^ ((cfg & ~PIE_CFG_VXRM) | (m & 7) << 4)) & PIE_CFG_WRITABLE);
}

#endif
