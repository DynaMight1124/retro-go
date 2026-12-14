/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "unai_fill.h"

#include "unai_poly.h"

/* Use the donor CPU span kernel instead of its board-specific DMA hook. */
static bool fill_rows(uint16_t *vram, int x, int y, int w, int h, uint16_t color, int step)
{
	if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > 1024 || y + h > 512 || step <= 0)
		return false;
	for (int i = 0; i < h; i += step)
		unai_poly_fill(vram + (y + i) * 1024 + x, w, color);
	return true;
}

bool (*unai_fill)(uint16_t *, int, int, int, int, uint16_t, int) = fill_rows;
