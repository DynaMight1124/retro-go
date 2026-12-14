/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef UNAI_FILL_H
#define UNAI_FILL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fill of a VRAM rectangle by other hardware, or NULL for the CPU loops.
   Writes color to columns x .. x + w - 1 of the rows y .. y + h - 1 whose
   number is a multiple of step (1 or 2) in the 1024 x 512 vram. Returns
   false, writing nothing, to leave the rectangle to the caller. */
extern bool (*unai_fill)(uint16_t *vram, int x, int y, int w, int h, uint16_t color, int step);

#ifdef __cplusplus
}
#endif

#endif
