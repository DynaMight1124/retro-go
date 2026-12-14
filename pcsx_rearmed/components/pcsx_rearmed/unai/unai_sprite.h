/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef UNAI_SPRITE_H
#define UNAI_SPRITE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Draws rows y0..y1-1 of a 4 or 8 bpp sprite span without lighting,
   blending or mask bits, skipping rows with y & ilace. dst is the clipped
   destination, with count > 0 and y1 > y0; tba is the texture row base
   and cba the CLUT, all in little-endian vram. Returns 0, drawing nothing,
   when texture window masking applies or the span overlaps its texture or
   CLUT. */
int unai_sprite_fast(uint16_t *vram, uint16_t *dst, uint32_t count,
	const uint8_t *tba, const uint16_t *cba, uint32_t u, uint32_t v,
	int32_t y0, int32_t y1, uint32_t ilace, uint32_t mask_v00u, int bpp);

#ifdef __cplusplus
}
#endif

#endif
