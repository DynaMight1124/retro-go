/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef UNAI_POLY_H
#define UNAI_POLY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* VRAM row in memory: PCSX_VRAM_STRIDE halfwords when the build pads rows,
   else 1024. UNAI_TEXEL_ROW() maps a texel row offset in 2048-byte rows
   (v & vmask) to memory. */
#ifdef PCSX_VRAM_STRIDE
#define UNAI_ROW_BYTES		(PCSX_VRAM_STRIDE * 2)
#define UNAI_TEXEL_ROW(b)	((b) + ((b) >> 5))
#else
#define UNAI_ROW_BYTES		2048
#define UNAI_TEXEL_ROW(b)	(b)
#endif

/* The start of gpu_unai_inner_t: texture page and CLUT in little-endian
   vram, 22.10 texture coordinates and steps, the 8-bit light, the Gouraud
   color and its step, and the flat color. */
struct __attribute__((may_alias)) unai_poly_inn {
	const uint8_t *tba;
	const uint16_t *cba;
	uint32_t u, v;
	uint32_t mask_v00u;
	uint32_t unused;
	int32_t u_inc, v_inc;
	uint8_t r5, g5, b5, pad5;
	uint32_t bgr0888;
	uint32_t gcol[2], ginc[2];	/* gcol_t: 5.11 r, g, b and 16 unused bits */
	uint16_t pixel;
};

/* 1 or 2 after a span checked the unblended or the blended light table.
   The GP0 command loop clears it; spans of one command see no other VRAM
   writes. */
extern int unai_poly_checked;

#ifdef PCSX_GPU_APPROX
/* Nonzero: the 4 bpp rows and PIE passes take one texel per pixel pair
   (pcsx_control.c). Read with relaxed atomics per command, per half
   triangle in the rows and per span. */
extern int pcsx_gpu_approx;
/* Nonzero with pcsx_gpu_approx: the Gouraud 4 bpp vector passes also take
   one lighting and dither value per pixel pair */
extern int pcsx_gpu_approx_light;
#endif

/* Draws a span of row y of a 4 bpp polygon with flat lighting and
   dithering, without mask bits. mode is the blending mode 0..3, or -1
   for none; dither the 4x4 dither values. Returns 0, drawing nothing, for
   other modes, when the span overlaps its CLUT or when the texture window
   masks the lowest u bit. */
int unai_poly_4bpp_ld(uint16_t *dst, uint32_t count, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4], int y, int mode);

/* Rows of a triangle half as gpuDrawPolyFT() steps them: 22.10 edges x3,
   x4 and texture start u3, v3 with their row steps, the clip columns and
   the interlace mask of rows to skip (0 or 1). base is the VRAM row of
   ya. */
struct unai_poly_rows {
	uint16_t *base;
	int32_t ya, rows, x3, dx3, x4, dx4, u3, du3, v3, dv3, xmin, xmax;
	uint32_t skip;
};

/* The rows for bob and weave: rows y with (y ^ phase) & skip are skipped. */
struct unai_poly_rows_il {
	struct unai_poly_rows r;
	uint32_t phase;
};

/* Draws the rows of an unblended 4 bpp triangle half with flat lighting
   and dithering as unai_poly_4bpp_ld() would draw each span; inn holds the
   u and v steps along a row. Returns 0, drawing nothing, when skip is more
   than 1 or the texture window masks the lowest u bit. The caller keeps the
   rows off the CLUT row. The _il form takes the phase and returns 2 when a
   row had pixels. */
int unai_poly_4bpp_ld_rows(const struct unai_poly_rows *r, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);
int unai_poly_4bpp_ld_rows_il(const struct unai_poly_rows_il *r, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);

/* Constants of the PIE fill of the flat-lit 8 bpp light tables
   (unai_poly_lit8_pie.S): the CLUT component values 0..31, the right shift
   -7, the field shifts of r, g and b, the dither values of the table rows,
   the light components and the two dither values of each table pair. */
struct unai_lit8_k {
	int16_t s[32];
	int16_t right[8];
	int16_t pos[3][8];
	int16_t dv[8];
	int16_t light[4];
	int16_t pdv[4][2];
} __attribute__((aligned(16)));

/* The rows of an 8 bpp triangle half with flat light and dither (driver
   0x241), without interlace, as gpuDrawPolyFT() draws them; with
   pcsx_gpu_approx one texel per pixel pair as the 4 bpp pair rows. Returns
   0, drawing nothing, when skip is more than 1, or when the half needs new
   light table entries and has under LIT8_MIN_PIXELS pixels: the core loop
   draws it. */
int unai_poly_8bpp_ld_rows(const struct unai_poly_rows *r, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);
#ifdef PCSX_GPU_APPROX
/* unai_poly_8bpp_ld_rows() for pcsx_gpu_approx on: the light tables per
   dither pair, the colors of a pixel pair from 3 table entries */
int unai_poly_8bpp_lp_rows(const struct unai_poly_rows *r, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);
#endif

/* unai_poly_4bpp_ld_rows() for blending mode 0..3. Halves of modes 0 and 2
   under LB_MIN_PIXELS pixels return 0: their spans are cheaper in the
   core loop. */
int unai_poly_4bpp_lb_rows(const struct unai_poly_rows *r, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4], int mode);

/* A 4 bpp polygon command for unai_poly_ft(): the command words, 1 for
   4 vertices, VRAM, the CLUT row, the drawing area (inclusive left/top,
   exclusive right/bottom as the core), the drawing offset, interlace
   mask and kind; the rest is set by unai_poly_ft(). */
struct unai_poly_ft_cmd {
	const uint32_t *w;
	int32_t quad;
	uint16_t *vram;
	int32_t crow, xmin, ymin, xmax, ymax, off_x, off_y;
	uint32_t skip;
	const uint8_t *tba;
	uint32_t umask, vmask;
	int32_t *const *rows;
	void *lit;
	struct unai_poly_inn *inn;
	uint32_t stride;	/* bytes from one vertex to the next: 8, or 12 with colors */
	const int16_t (*dither)[4];
	int32_t kind;		/* UNAI_FT_LIT, UNAI_FT_RAW or UNAI_FT_BLEND0 */
	/* _il form only */
	uint32_t phase;		/* rows y with (y ^ phase) & skip are skipped */
	int32_t drew;		/* nonzero after a row with pixels */
};

/* Kinds of unai_poly_ft_cmd: flat light with dither (driver 0x221), raw
   texels (0x20, 0x220) and raw texels with blending mode 0 (0x22, 0x222) */
enum { UNAI_FT_LIT, UNAI_FT_RAW, UNAI_FT_BLEND0 };

/* Sets up and draws the command as gpuDrawPolyFT() with the port rows
   (RV32 only), leaving inn->u_inc and v_inc as the core does. Returns 0,
   drawing nothing, when the core must draw it: skip over 1, the texture
   window masks the lowest u bit, or a half's rows hold the CLUT row; else 1.
   The caller checks that the texels and the CLUT need no logical reads. The
   _il form (bob and weave) uses phase and returns 2 when a row had pixels. */
int unai_poly_ft(struct unai_poly_ft_cmd *c, struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);
int unai_poly_ft_il(struct unai_poly_ft_cmd *c, struct unai_poly_inn *inn,
	const int16_t (*dither)[4]);

/* A Gouraud textured 4 bpp polygon command for unai_poly_gt(): the
   command words, 1 for 4 vertices, VRAM, the drawing area and offset, the
   interlace mask and inn; the rest is set by unai_poly_gt(). */
struct unai_poly_gt_cmd {
	const uint32_t *w;
	int32_t quad;
	uint16_t *vram;
	int32_t xmin, ymin, xmax, ymax, off_x, off_y;
	uint32_t skip;
	struct unai_poly_inn *inn;
	uint32_t dw[4];		/* dither values of row y & 3 as bytes, x 0..3 */
	void *pie;		/* PIE pass state, or 0 without the pass */
	uint32_t umask, vmask, tex_end;
	/* _il form only */
	uint32_t phase;		/* rows y with (y ^ phase) & skip are skipped */
	int32_t drew;		/* nonzero after a row with pixels */
#ifdef PCSX_GPU_APPROX
	void *pie_k;		/* the PIE pass entry _k, or its pair form */
#endif
};

/* Sets up and draws the command as gpuDrawPolyGT() with the dithered
   Gouraud span of PolySpanPort<0x2a1> (RV32 only). The caller checks the
   driver, skip <= 1, the lowest u bit of the texture window and that the
   texels and the CLUT need no logical reads. dither_words holds the
   dither values of each row as bytes (the core's DitherLut32). The _il form
   (bob and weave) uses phase; c->drew is then nonzero after a row with
   pixels. */
void unai_poly_gt(struct unai_poly_gt_cmd *c, const uint32_t dither_words[4]);
void unai_poly_gt_il(struct unai_poly_gt_cmd *c, const uint32_t dither_words[4]);
void unai_poly_gt_rv(const struct unai_poly_gt_cmd *c);
void unai_poly_gt_rv_il(struct unai_poly_gt_cmd *c);

/* unai_poly_4bpp_gd() blended with blending mode 0 where the lit texel has
   bit 15, without mask bits (driver 0x2a3, without
   GPU_UNAI_USE_ACCURATE_BLENDING); 8-bit lights up to 255. Returns 0,
   drawing nothing, when the texture window masks the lowest u bit. */
int unai_poly_4bpp_gb(uint16_t *dst, uint32_t count, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4], int y);

/* Draws a span of row y of an untextured Gouraud polygon with dithering,
   without blending or mask check; mask sets the mask bit. Returns 0,
   drawing nothing, when a color with dithering could leave 0..31. */
int unai_poly_gouraud_d(uint16_t *dst, uint32_t count, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4], int y, uint32_t mask);

/* Draws a span of row y of a 4 bpp polygon with dithered Gouraud lighting,
   without blending or mask check; mask sets the mask bit. Returns 0,
   drawing nothing, when the 8-bit light could pass 130 or the texture
   window masks the lowest u bit. */
int unai_poly_4bpp_gd(uint16_t *dst, uint32_t count, const struct unai_poly_inn *inn,
	const int16_t (*dither)[4], int y, uint32_t mask);

/* Compares the vector pass of unai_poly_4bpp_gd() with its C loop on test
   spans in each rounding mode and logs the result, the time and cycles per pixel. The first span
   runs it on the drawing task. The pass works only after it passed; a
   mismatch keeps it off. Returns 1 when it is in use, else 0. */
int unai_poly_check(void);

/* Draws count > 0 pixels of color, as a flat untextured polygon span
   without blending or mask check. */
void unai_poly_fill(uint16_t *dst, uint32_t count, uint32_t color);

/* Draws count > 0 pixels of color blended with blending mode 0..3, as a
   flat untextured polygon span without mask check (mode 0 without
   GPU_UNAI_USE_ACCURATE_BLENDING); mask sets the mask bit. Returns 0,
   drawing nothing, for a color with bit 15. */
int unai_poly_blend(uint16_t *dst, uint32_t count, uint32_t color, int mode, uint32_t mask);

/* Nonzero when unai_poly_blend() matches the core loop for blending mode 0:
   the core's mode 0 without GPU_UNAI_USE_ACCURATE_BLENDING */
#ifdef GPU_UNAI_USE_ACCURATE_BLENDING
#define UNAI_POLY_BLEND0 0
#else
#define UNAI_POLY_BLEND0 1
#endif

/* cf is the gpuPolySpanFn() template value: bit 0 light, 1 blending,
   2 mask check, 3-4 blending mode, 5-6 texture mode, 7 Gouraud, 8 mask
   set, 9 dither. */

/* Nonzero for the cf values unai_poly_span() draws: 4 bpp with flat light
   and dither, unblended or with blending mode 1 or 3; flat untextured,
   unblended or blended (mode 0 as UNAI_POLY_BLEND0 says);
   dithered Gouraud untextured; 4 bpp with dithered Gouraud light,
   unblended or with blending mode 0 as UNAI_POLY_BLEND0 says. */
#define UNAI_POLY_HAS(cf) \
	((((cf) & 0x3e5) == 0x221 && ((cf) & 0xa) != 0x2) || ((cf) & 0xff) == 0 || \
	 (((cf) & 0xe7) == 0x002 && (UNAI_POLY_BLEND0 || ((cf) & 0x18))) || \
	 ((cf) & 0x2ff) == 0x281 || ((cf) & 0x2ff) == 0x2a1 || \
	 (UNAI_POLY_BLEND0 && ((cf) & 0x3ff) == 0x2a3))

/* Draws a span of row y for cf, or returns 0 to leave it to gpuPolySpanFn() */
static inline int unai_poly_span(int cf, uint16_t *dst, uint32_t count,
	const struct unai_poly_inn *inn, const int16_t (*dither)[4], int y)
{
	if ((cf & 0xff) == 0) {
		unai_poly_fill(dst, count, inn->pixel | (cf & 0x100 ? 0x8000 : 0));
		return 1;
	}
	if ((cf & 0xe7) == 0x002 && (UNAI_POLY_BLEND0 || (cf & 0x18)))
		return unai_poly_blend(dst, count, inn->pixel, (cf >> 3) & 3, cf & 0x100 ? 0x8000 : 0);
	if ((cf & 0x2ff) == 0x281)
		return unai_poly_gouraud_d(dst, count, inn, dither, y, cf & 0x100 ? 0x8000 : 0);
	if ((cf & 0x2ff) == 0x2a1)
		return unai_poly_4bpp_gd(dst, count, inn, dither, y, cf & 0x100 ? 0x8000 : 0);
	if ((cf & 0x3ff) == 0x2a3)
		return unai_poly_4bpp_gb(dst, count, inn, dither, y);
	return unai_poly_4bpp_ld(dst, count, inn, dither, y, cf & 2 ? (cf >> 3) & 3 : -1);
}

#ifdef __cplusplus
}
#endif

#endif
