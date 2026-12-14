#include "rv32_base_asm.h"
/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Rows of a 4 bpp triangle half: flat lighting with dithering, raw
   texels, or raw texels with blending mode 0 (RV32 with Zba and Zbb).
   The row and span state stay in registers. */

/* void unai_poly_4bpp_ld_rows_rv(const struct unai_rows_rv *st)
   Draws st->n rows (n > 0) as the C loop in unai_poly_4bpp_ld_rows().
   Fills light table entries not filled yet as lit_fill().
   With UNAI_ROWS_IL (unai_poly_rows_il.S) the same code builds the bob and
   weave forms: names with _il, the first row by phase and RS_DREW / C_DREW
   set by rows with pixels. */

/* first in iram0_text, ahead of code whose size changes often */
#ifdef UNAI_ROWS_IL
#define UNAI_HOT_TEXT .text
#else
#define UNAI_HOT_TEXT .section .iram1.unai_poly_rows, "ax", @progbits
#endif

#ifdef UNAI_ROWS_IL
#define unai_poly_ft_rv			unai_poly_ft_rv_il
#define unai_poly_4bpp_ld_rows_rv	unai_poly_4bpp_ld_rows_rv_il
#define unai_poly_rows_ap		unai_poly_rows_ap_il
#define unai_poly_rows_fill		unai_poly_rows_fill_il
#define unai_poly_rows_rejoin		unai_poly_rows_rejoin_il
#endif

/* Byte offsets in struct unai_rows_rv (unai_poly.c) */
#define RS_BASE		0
#define RS_N		4
#define RS_X3		8
#define RS_X4		12
#define RS_U3		16
#define RS_V3		20
#define RS_DX3		24
#define RS_DX4		28
#define RS_DU3		32
#define RS_DV3		36
#define RS_XMIN		40
#define RS_XMAX		44
#define RS_DU		48
#define RS_DV		52
#define RS_TBA		56
#define RS_UMASK	60
#define RS_VMASK	64
#define RS_ROWS		68
#define RS_Y		72
#define RS_STEP		76
#define RS_STEPB	80
#define RS_LIT		84
#ifdef UNAI_ROWS_IL
#define RS_DREW		88	/* nonzero after a row with pixels */
#endif

/* Byte offsets in lit (unai_poly.c) */
#define LIT_FILLED	512
#define LIT_NFILLED	544
#define LIT_CLUT	816
#define LIT_BGR		848

/* Frame: ra, s0-s11, a0-a6 of the fill helper, ra of the row loop, CFG
   and the pass of the PIE fill */
#define FRAME		96
#define FR_FILL		52
#define FR_BODY		80
#define FR_CFG		84
#define FR_PASS		88
#define FR_IDX		92	/* color index of a pixel pair (pair rows) */

/* Registers: s0 st, s1 dst, s2 u, s3 v (bytes), s4 u step, s5 v step
   (bytes), s6 u mask, s7 v mask, s8 texture base, s9-s11 and t3 the light
   rows of pixels x..x+3, t4 pixels left, t5 texel row (fixed v), t6
   scratch. Rows: a0
   v step (texels), a1 x3, a2 x4, a3 u3, a4 v3, a5 rows left, a6 y, a7
   VRAM row. t0-t2 scratch. */

/* Call of fill from a slow stub; the pair rows (unai_poly_rows_ap.S) call
   it in the rows object */
.macro fillcall
#ifdef UNAI_ROWS_AP
	call	unai_poly_rows_fill
#else
	jal	fill
#endif
.endm

/* Light table entry of a texel at t0 to t2. Uses t1. */
.macro lookup rk
	srli	t1, s2, 8
	andi	t1, t1, 4
	srl	t0, t0, t1
	andi	t0, t0, 15
	sh2add	t1, t0, \rk
	lw	t2, 0(t1)
.endm

/* Entry t2 >= 0 of texel t0 in row rk: fill it if empty, then store it if
   it is a color; continues at 9 below. Out of line. */
.macro slow rk, off
	.subsection RS_SUB + 1
8:	bnez	t2, 9f
	mv	t1, \rk
	fillcall
	bgez	t2, 9f
	sh	t2, \off(s1)
	j	9f
	.subsection RS_SUB
.endm

/* One pixel with v stepped */
.macro pix rk, off
	and	t0, s3, s7
#ifdef PCSX_VRAM_STRIDE
	srli	t1, t0, 5		/* texel row in rows of 1056 halfwords */
	add	t0, t0, t1
#endif
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t0, t0, s8
	add	t0, t0, t1
	lbu	t0, 0(t0)
	lookup	\rk
	add	s2, s2, s4
	add	s3, s3, s5
	bgez	t2, 8f
	sh	t2, \off(s1)
	slow	\rk, \off
9:
.endm

/* One pixel from the texel row t5 */
.macro pix_row rk, off
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t1, t1, t5
	lbu	t0, 0(t1)
	lookup	\rk
	add	s2, s2, s4
	bgez	t2, 8f
	sh	t2, \off(s1)
	slow	\rk, \off
9:
.endm

/* Store entry t2 (LIT_ON | s & 0x8000 | color): with source bit 15 the
   blend of mode 0, gpuBlendingGeneric<0>() | 0x8000, with t6 = 0x7bde */
.macro blendst off
	slli	t0, t2, 16
	bgez	t0, 6f
	lhu	t0, \off(s1)
	and	t0, t0, t6
	and	t1, t2, t6
	add	t0, t0, t1
	srli	t0, t0, 1
	lui	t1, 0x8
	or	t2, t0, t1
6:	sh	t2, \off(s1)
.endm

/* slow with blending mode 0; fill does not keep t6 */
.macro slowb rk, off
	.subsection RS_SUB + 1
8:	bnez	t2, 9f
	mv	t1, \rk
	fillcall
	li	t6, 0x7bde
	bgez	t2, 9f
	blendst	\off
	j	9f
	.subsection RS_SUB
.endm

/* pix and pix_row with blending mode 0 */
.macro pixb rk, off
	and	t0, s3, s7
#ifdef PCSX_VRAM_STRIDE
	srli	t1, t0, 5
	add	t0, t0, t1
#endif
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t0, t0, s8
	add	t0, t0, t1
	lbu	t0, 0(t0)
	lookup	\rk
	add	s2, s2, s4
	add	s3, s3, s5
	bgez	t2, 8f
	blendst	\off
	slowb	\rk, \off
9:
.endm

.macro pixb_row rk, off
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t1, t1, t5
	lbu	t0, 0(t1)
	lookup	\rk
	add	s2, s2, s4
	bgez	t2, 8f
	blendst	\off
	slowb	\rk, \off
9:
.endm

/* t4 pixels from s1 with the pixel macro m */
.macro span m
	addi	t4, t4, -4
	bltz	t4, 2f
1:	\m	s9, 0
	\m	s10, 2
	\m	s11, 4
	\m	t3, 6
	addi	s1, s1, 8
	addi	t4, t4, -4
	bgez	t4, 1b
2:	addi	t4, t4, 3
	bltz	t4, 3f
	\m	s9, 0
	beqz	t4, 3f
	\m	s10, 2
	addi	t4, t4, -1
	beqz	t4, 3f
	\m	s11, 4
3:
.endm

#ifdef PCSX_GPU_APPROX
/* Half horizontal texture resolution (pcsx_gpu_approx): pixels 2k and
   2k + 1 of a VRAM row take the texel of pixel 2k, each with its own light
   row (dither). A transparent texel leaves both. */

/* Color index of the texel at u s2 (and v s3, or row t5 if fixed) to t0.
   Uses t1. */
.macro tex2 fixed
.if \fixed
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t0, t1, t5
.else
	and	t0, s3, s7
#ifdef PCSX_VRAM_STRIDE
	srli	t1, t0, 5
	add	t0, t0, t1
#endif
	srli	t1, s2, 11
	and	t1, t1, s6
	add	t0, t0, s8
	add	t0, t0, t1
.endif
	lbu	t0, 0(t0)
	srli	t1, s2, 8
	andi	t1, t1, 4
	srl	t0, t0, t1
	andi	t0, t0, 15
.endm

/* Store entry t2 at off, plain or blended */
.macro st2 b, off
.if \b
	blendst	\off
.else
	sh	t2, \off(s1)
.endif
.endm

/* Pixels off and off + 2 from one texel with light rows rke and rko; u
   and v move on two pixels */
.macro pix2 rke, rko, off, fixed, b
	tex2	\fixed
	sh2add	t2, t0, \rke
	lw	t2, 0(t2)
	sh2add	t1, t0, \rko
	lw	ra, 0(t1)
	bgez	t2, 8f
	bgez	ra, 8f
	st2	\b, \off
	mv	t2, ra
	st2	\b, \off + 2
	/* an entry not filled yet or a transparent texel; the texel read
	   once stays for both pixels */
	.subsection RS_SUB + 1
8:	bgtz	t2, 9f
	sw	t0, FR_IDX(sp)
	bltz	t2, .Lp2e\@
	mv	t1, \rke
	fillcall
.if \b
	li	t6, 0x7bde
.endif
	bgez	t2, 9f
.Lp2e\@:
	st2	\b, \off
	lw	t0, FR_IDX(sp)
	sh2add	t1, t0, \rko
	lw	t2, 0(t1)
	bnez	t2, .Lp2o\@
	mv	t1, \rko
	fillcall
.if \b
	li	t6, 0x7bde
.endif
.Lp2o\@:
	st2	\b, \off + 2
	j	9f
	.subsection RS_SUB
9:	sh1add	s2, s4, s2
.if !\fixed
	sh1add	s3, s5, s3
.endif
.endm

/* t4 pixels from s1 in pairs of a VRAM row with the pixel macro m1 for a
   pixel alone */
.macro span2 m1, fixed, b
	andi	t0, s1, 2
	beqz	t0, .Ls2a\@
	\m1	s9, 0
	addi	s1, s1, 2
	/* light rows from pixel x + 1 */
	mv	t1, s9
	mv	s9, s10
	mv	s10, s11
	mv	s11, t3
	mv	t3, t1
	addi	t4, t4, -1
	beqz	t4, .Ls2e\@
.Ls2a\@:
	addi	t4, t4, -4
	bltz	t4, .Ls2t\@
.Ls2l\@:
	pix2	s9, s10, 0, \fixed, \b
	pix2	s11, t3, 4, \fixed, \b
	addi	s1, s1, 8
	addi	t4, t4, -4
	bgez	t4, .Ls2l\@
.Ls2t\@:
	andi	t0, t4, 2
	beqz	t0, .Ls2o\@
	pix2	s9, s10, 0, \fixed, \b
	addi	s1, s1, 4
	mv	s9, s11
.Ls2o\@:
	andi	t0, t4, 1
	beqz	t0, .Ls2e\@
	\m1	s9, 0
.Ls2e\@:
.endm
#endif

/* int unai_poly_ft_rv(const struct unai_poly_ft_cmd *c)
   Sets up and draws a supported 4 bpp polygon command as
   gpuDrawPolyFT() with the rows above: the triangles as polyUseTriangle()
   picks and orders them, the edge and texture slopes with the same
   divisions, the halves clipped to the drawing area. Returns 0, drawing
   nothing, when a half's rows hold the CLUT row; else sets inn->u_inc and
   v_inc to the last triangle's and returns 1. All arithmetic wraps in 32
   bits as the core's s32 arithmetic on RV32. */

/* Byte offsets in struct unai_poly_ft_cmd (unai_poly.h) */
#define C_W		0
#define C_QUAD		4
#define C_VRAM		8
#define C_CROW		12
#define C_XMIN		16
#define C_YMIN		20
#define C_XMAX		24
#define C_YMAX		28
#define C_OFFX		32
#define C_OFFY		36
#define C_SKIP		40
#define C_TBA		44
#define C_UMASK		48
#define C_VMASK		52
#define C_ROWS		56
#define C_LIT		60
#define C_INN		64
#define C_STRIDE	68
#ifdef UNAI_ROWS_IL
#define C_PHASE		80
#define C_DREW		84
#endif
#define INN_UINC	24

/* Frame: the row frame, the vertices (x, y, texture word), four records,
   the last steps, the command, the end of the records, whether a triangle
   was set up and whether a half reached the rows */
#define FT_V		96
#define FT_REC		144
#ifdef UNAI_ROWS_IL
#define FT_FRAME	544
#define REC		92
#define FT_DU		512
#define FT_DV		516
#define FT_CMD		520
#define FT_END		524
#define FT_SET		528
#define FT_LIT		532
#else
#define FT_FRAME	528
#define REC		88
#define FT_DU		496
#define FT_DV		500
#define FT_CMD		504
#define FT_END		508
#define FT_SET		512
#define FT_LIT		516
#endif

#ifdef PCSX_VRAM_STRIDE
#define UNAI_ROW_BYTES	(PCSX_VRAM_STRIDE * 2)
#else
#define UNAI_ROW_BYTES	2048
#endif

/* (a << 10) / b into d; b != 0 */
.macro div10 d, a, b
	slli	\d, \a, 10
	div	\d, \d, \b
.endm

/* One half: rows ya t1 .. yb t2, x3 t4, x4 ra, u3 a6, v3 a7 with steps
   s6, s9, s7, s10; s3 takes the record. Clips to the drawing area, keeps
   rows off the CLUT row (else returns 0), takes the first row skip keeps.
   Uses t0, s11. */
.macro half
	lw	t0, C_YMIN(s0)
	sub	t0, t0, t1
	blez	t0, 1f
	mul	s11, s6, t0
	add	t4, t4, s11
	mul	s11, s9, t0
	add	ra, ra, s11
	mul	s11, s7, t0
	add	a6, a6, s11
	mul	s11, s10, t0
	add	a7, a7, s11
	add	t1, t1, t0
1:	lw	t0, C_YMAX(s0)
	min	t2, t2, t0
	sub	t2, t2, t1
	blez	t2, 9f
	/* t2: rows; the CLUT row stays in the core */
	lw	t0, C_CROW(s0)
	blt	t0, t1, 2f
	add	s11, t1, t2
	blt	t0, s11, .Lft_core
2:	sw	s0, FT_LIT(sp)		/* the core would check the light table here */
	lw	s11, C_SKIP(s0)
	beqz	s11, 3f
#ifdef UNAI_ROWS_IL
	lw	t0, C_PHASE(s0)
	xor	t0, t0, t1
	andi	t0, t0, 1
#else
	andi	t0, t1, 1
#endif
	beqz	t0, 3f
	addi	t2, t2, -1
	beqz	t2, 9f
	addi	t1, t1, 1
	add	t4, t4, s6
	add	ra, ra, s9
	add	a6, a6, s7
	add	a7, a7, s10
3:	add	t2, t2, s11
	srl	t2, t2, s11
	sw	t2, RS_N(s3)
	sw	t1, RS_Y(s3)
	sw	t4, RS_X3(s3)
	sw	ra, RS_X4(s3)
	sw	a6, RS_U3(s3)
	sw	a7, RS_V3(s3)
	sll	t0, s6, s11
	sw	t0, RS_DX3(s3)
	sll	t0, s9, s11
	sw	t0, RS_DX4(s3)
	sll	t0, s7, s11
	sw	t0, RS_DU3(s3)
	sll	t0, s10, s11
	sw	t0, RS_DV3(s3)
	addi	s11, s11, 1
	sw	s11, RS_STEP(s3)
	li	t0, UNAI_ROW_BYTES
	mul	s11, s11, t0
	sw	s11, RS_STEPB(s3)
	mul	t0, t0, t1
	lw	s11, C_VRAM(s0)
	add	t0, t0, s11
	sw	t0, RS_BASE(s3)
	lw	t0, C_XMIN(s0)
	sw	t0, RS_XMIN(s3)
	lw	t0, C_XMAX(s0)
	sw	t0, RS_XMAX(s3)
	lw	t0, FT_DU(sp)
	sw	t0, RS_DU(s3)
	lw	t0, FT_DV(sp)
	sw	t0, RS_DV(s3)
	lw	t0, C_TBA(s0)
	sw	t0, RS_TBA(s3)
	lw	t0, C_UMASK(s0)
	sw	t0, RS_UMASK(s3)
	lw	t0, C_VMASK(s0)
	sw	t0, RS_VMASK(s3)
	lw	t0, C_ROWS(s0)
	sw	t0, RS_ROWS(s3)
	lw	t0, C_LIT(s0)
	sw	t0, RS_LIT(s3)
#ifdef UNAI_ROWS_IL
	sw	zero, RS_DREW(s3)
#endif
	addi	s3, s3, REC
9:
.endm

#ifndef UNAI_ROWS_AP
	UNAI_HOT_TEXT
	.balign 4
	.global unai_poly_ft_rv
	.type unai_poly_ft_rv, @function
unai_poly_ft_rv:
	addi	sp, sp, -FT_FRAME
	sw	ra, 0(sp)
	sw	s0, 4(sp)
	sw	s1, 8(sp)
	sw	s2, 12(sp)
	sw	s3, 16(sp)
	sw	s4, 20(sp)
	sw	s5, 24(sp)
	sw	s6, 28(sp)
	sw	s7, 32(sp)
	sw	s8, 36(sp)
	sw	s9, 40(sp)
	sw	s10, 44(sp)
	sw	s11, 48(sp)
	mv	s0, a0
	sw	a0, FT_CMD(sp)
	lw	s1, C_W(s0)
	lw	s2, C_QUAD(s0)
	lw	t3, C_STRIDE(s0)
	/* vertices: x and y sign-extended from 11 bits, the texture word */
	addi	t0, sp, FT_V
	addi	t1, s1, 4
	addi	t2, s2, 3
1:	lw	a0, 0(t1)
	lw	t6, 4(t1)
	slli	t4, a0, 21
	srai	t4, t4, 21
	slli	t5, a0, 5
	srai	t5, t5, 21
	sw	t4, 0(t0)
	sw	t5, 4(t0)
	sw	t6, 8(t0)
	addi	t0, t0, 12
	add	t1, t1, t3
	addi	t2, t2, -1
	bnez	t2, 1b
	addi	s2, s2, 1		/* triangles */
	addi	s3, sp, FT_REC
	li	s4, 0
	sw	zero, FT_SET(sp)
	sw	zero, FT_LIT(sp)
.Lft_tri:
	sh1add	t0, s4, s4
	slli	t0, t0, 2
	add	t0, t0, sp
	addi	t0, t0, FT_V
	lw	a0, 0(t0)
	lw	a1, 4(t0)
	lw	a2, 12(t0)
	lw	a3, 16(t0)
	lw	a4, 24(t0)
	lw	a5, 28(t0)
	/* polyUseTriangle(): x range, least and highest y with its tie rules */
	min	t1, a0, a2
	min	t1, t1, a4
	max	t2, a0, a2
	max	t2, t2, a4
	li	t3, 0
	mv	t4, a1
	ble	a1, a3, 2f
	li	t3, 1
	mv	t4, a3
2:	ble	t4, a5, 3f
	li	t3, 2
	mv	t4, a5
3:	li	t5, 1
	mv	t6, a3
	bge	a3, a1, 4f
	li	t5, 0
	mv	t6, a1
4:	blt	a5, t6, 5f
	li	t5, 2
	mv	t6, a5
5:	sub	a6, t2, t1
	li	a7, 1024
	bge	a6, a7, .Lft_next
	sub	a6, t6, t4
	li	a7, 512
	bge	a6, a7, .Lft_next
	lw	a6, C_OFFX(s0)
	add	a6, a6, t1
	slli	a6, a6, 21
	srai	a6, a6, 21
	sub	a6, a6, t1
	lw	a7, C_OFFY(s0)
	add	a7, a7, t4
	slli	a7, a7, 21
	srai	a7, a7, 21
	sub	a7, a7, t4
	lw	ra, C_XMIN(s0)
	add	t1, t1, a6
	max	t1, t1, ra
	lw	ra, C_XMAX(s0)
	add	t2, t2, a6
	min	t2, t2, ra
	bge	t1, t2, .Lft_next
	lw	ra, C_YMIN(s0)
	add	t4, t4, a7
	max	t4, t4, ra
	lw	ra, C_YMAX(s0)
	add	t6, t6, a7
	min	t6, t6, ra
	bge	t4, t6, .Lft_next
	/* order by y: q0 least, q1 = (least + highest) ^ 3, q2 highest */
	sh1add	t1, t3, t3
	slli	t1, t1, 2
	add	t1, t1, t0
	add	t2, t3, t5
	xori	t2, t2, 3
	sh1add	t2, t2, t2
	slli	t2, t2, 2
	add	t2, t2, t0
	sh1add	t4, t5, t5
	slli	t4, t4, 2
	add	t4, t4, t0
	lw	a0, 0(t1)
	lw	a1, 4(t1)
	lw	t3, 8(t1)
	lw	a2, 0(t2)
	lw	a3, 4(t2)
	lw	t5, 8(t2)
	lw	a4, 0(t4)
	lw	a5, 4(t4)
	lw	t6, 8(t4)
	add	a0, a0, a6
	add	a1, a1, a7
	add	a2, a2, a6
	add	a3, a3, a7
	add	a4, a4, a6
	add	a5, a5, a7
	/* x0 a0 y0 a1 x1 a2 y1 a3 x2 a4 y2 a5; texture words t3 t5 t6 */
	sub	t1, a5, a1		/* y2 - y0 */
	sub	t2, a5, a3		/* y2 - y1 */
	/* dx4 s9, du4 s10, dv4 s11 cross products */
	sub	t0, a4, a2
	mul	s9, t0, t1
	sub	t0, a4, a0
	mul	t0, t0, t2
	sub	s9, s9, t0
	zext.b	t4, t6			/* u2 */
	zext.b	t0, t5			/* u1 */
	sub	t0, t4, t0
	mul	s10, t0, t1
	zext.b	t0, t3			/* u0 */
	sub	t0, t4, t0
	mul	t0, t0, t2
	sub	s10, s10, t0
	srli	t4, t6, 8
	zext.b	t4, t4			/* v2 */
	srli	t0, t5, 8
	zext.b	t0, t0			/* v1 */
	sub	t0, t4, t0
	mul	s11, t0, t1
	srli	t0, t3, 8
	zext.b	t0, t0			/* v0 */
	sub	t0, t4, t0
	mul	t0, t0, t2
	sub	s11, s11, t0
	mv	s8, s9			/* dx: its sign picks the long edge */
	bgez	s9, 6f
	neg	s9, s9
	neg	s10, s10
	neg	s11, s11
6:	li	t0, 0
	li	t4, 0
	beqz	s9, 7f
	div10	t0, s10, s9
	div10	t4, s11, s9
7:	sw	t0, FT_DU(sp)
	sw	t4, FT_DV(sp)
	sw	s0, FT_SET(sp)		/* a triangle was set up */
	/* first half: ya t1 = y0, yb t2 = y1 */
	mv	t1, a1
	mv	t2, a3
	slli	t4, a0, 10
	mv	ra, t4
	zext.b	a6, t3
	slli	a6, a6, 10
	srli	a7, t3, 8
	zext.b	a7, a7
	slli	a7, a7, 10
	li	s6, 0
	li	s7, 0
	li	s10, 0
	bgez	s8, 8f
	/* dx < 0: edge 3 from 0 to 2, edge 4 from 0 to 1 */
	sub	s11, a5, a1
	beqz	s11, 10f
	sub	t0, a4, a0
	div10	s6, t0, s11
	zext.b	t0, t6
	zext.b	s9, t3
	sub	t0, t0, s9
	div10	s7, t0, s11
	srli	t0, t6, 8
	zext.b	t0, t0
	srli	s9, t3, 8
	zext.b	s9, s9
	sub	t0, t0, s9
	div10	s10, t0, s11
10:	li	s9, 0
	sub	s11, a3, a1
	beqz	s11, 12f
	sub	t0, a2, a0
	div10	s9, t0, s11
	j	12f
8:	/* dx >= 0: edge 3 from 0 to 1, edge 4 from 0 to 2 */
	sub	s11, a3, a1
	beqz	s11, 11f
	sub	t0, a2, a0
	div10	s6, t0, s11
	zext.b	t0, t5
	zext.b	s9, t3
	sub	t0, t0, s9
	div10	s7, t0, s11
	srli	t0, t5, 8
	zext.b	t0, t0
	srli	s9, t3, 8
	zext.b	s9, s9
	sub	t0, t0, s9
	div10	s10, t0, s11
11:	li	s9, 0
	sub	s11, a5, a1
	beqz	s11, 12f
	sub	t0, a4, a0
	div10	s9, t0, s11
12:	half
	/* second half: ya = y1, yb = y2 */
	beq	a3, a5, .Lft_next
	mv	t1, a3
	mv	t2, a5
	sub	s11, a3, a1		/* y1 - y0 */
	bgez	s8, 13f
	/* dx < 0: edge 3 goes on, edge 4 from 1 to 2 */
	slli	t4, a0, 10
	mul	t0, s6, s11
	add	t4, t4, t0
	slli	ra, a2, 10
	zext.b	a6, t3
	slli	a6, a6, 10
	mul	t0, s7, s11
	add	a6, a6, t0
	srli	a7, t3, 8
	zext.b	a7, a7
	slli	a7, a7, 10
	mul	t0, s10, s11
	add	a7, a7, t0
	li	s9, 0
	sub	s11, a5, a3
	beqz	s11, 14f
	sub	t0, a4, a2
	div10	s9, t0, s11
	j	14f
13:	/* dx >= 0: edge 3 from 1 to 2, edge 4 goes on */
	slli	t4, a2, 10
	slli	ra, a0, 10
	mul	t0, s9, s11
	add	ra, ra, t0
	zext.b	a6, t5
	slli	a6, a6, 10
	srli	a7, t5, 8
	zext.b	a7, a7
	slli	a7, a7, 10
	li	s6, 0
	li	s7, 0
	li	s10, 0
	sub	s11, a5, a3
	beqz	s11, 14f
	sub	t0, a4, a2
	div10	s6, t0, s11
	zext.b	t0, t6
	zext.b	s7, t5
	sub	t0, t0, s7
	div10	s7, t0, s11
	srli	t0, t6, 8
	zext.b	t0, t0
	srli	s10, t5, 8
	zext.b	s10, s10
	sub	t0, t0, s10
	div10	s10, t0, s11
14:	half
.Lft_next:
	addi	s4, s4, 1
	blt	s4, s2, .Lft_tri
	/* the light table check, when the core would make it */
	lw	t0, FT_LIT(sp)
	beqz	t0, 18f
	lw	a0, FT_CMD(sp)
	call	unai_poly_ft_lit
18:	/* draw the records */
	mv	t1, s3
	sw	s3, FT_END(sp)
	addi	s0, sp, FT_REC
	bgeu	s0, t1, 15f
16:	jal	.Lbody
#ifdef UNAI_ROWS_IL
	lw	t0, RS_DREW(s0)
	beqz	t0, 19f
	lw	t1, FT_CMD(sp)
	sw	t0, C_DREW(t1)
19:
#endif
	lw	t0, FT_END(sp)
	addi	s0, s0, REC
	bltu	s0, t0, 16b
15:	lw	s0, FT_CMD(sp)
	/* the last triangle's steps, as the core leaves them */
	lw	a0, FT_DU(sp)
	lw	a1, FT_DV(sp)
	lw	t1, C_INN(s0)
	lw	t2, FT_SET(sp)
	beqz	t2, 17f
	sw	a0, INN_UINC(t1)
	sw	a1, INN_UINC + 4(t1)
17:	li	a0, 1
	j	.Lft_ret
.Lft_core:
	li	a0, 0
.Lft_ret:
	lw	ra, 0(sp)
	lw	s0, 4(sp)
	lw	s1, 8(sp)
	lw	s2, 12(sp)
	lw	s3, 16(sp)
	lw	s4, 20(sp)
	lw	s5, 24(sp)
	lw	s6, 28(sp)
	lw	s7, 32(sp)
	lw	s8, 36(sp)
	lw	s9, 40(sp)
	lw	s10, 44(sp)
	lw	s11, 48(sp)
	addi	sp, sp, FT_FRAME
	ret
	.size unai_poly_ft_rv, . - unai_poly_ft_rv
#endif

/* The row loop of .Lbody with the pixel macros p and pr; b: blending
   mode 0 (t6 holds 0x7bde in the spans) */
.macro rows sfx, p, pr, b, ap=0
.Lrow\sfx:
	/* xa and xb as gpuDrawPolyFT(); a row without pixels goes on at once */
	lw	t5, RS_XMIN(s0)
	lw	t6, RS_XMAX(s0)
	addi	t0, a1, 1023
	srai	t0, t0, 10
	addi	t4, a2, 1023
	srai	t4, t4, 10
	min	t4, t4, t6
	max	t6, t0, t5
	sub	t4, t4, t6
	blez	t4, .Lnext\sfx
#ifdef UNAI_ROWS_IL
	sw	t4, RS_DREW(s0)
#endif
	/* u and v at xa */
	slli	t1, t0, 10
	sub	t1, t1, a1
	mul	t2, s4, t1
	mul	t1, a0, t1
	srai	t2, t2, 10
	srai	t1, t1, 10
	add	s2, a3, t2
	add	s3, a4, t1
	addi	s2, s2, 512
	addi	s3, s3, 512
	blt	t0, t5, .Lclip\sfx
.Lclipped\sfx:
	sh1add	s1, t6, a7
	slli	s3, s3, 1
	/* light rows of [y & 3][(dst >> 1) & 3] */
	lw	t1, RS_ROWS(s0)
	andi	t2, a6, 3
	slli	t2, t2, 6
	add	t1, t1, t2
	srli	t2, s1, 1
	andi	t2, t2, 3
	slli	t2, t2, 4
	add	t1, t1, t2
	lw	s9, 0(t1)
	lw	s10, 4(t1)
	lw	s11, 8(t1)
	lw	t3, 12(t1)
.if \b
	li	t6, 0x7bde
.endif
	beqz	a0, .Lfixed\sfx
.if \ap
	span2	\p, 0, \b
.else
	span	\p
.endif
.Lnext\sfx:
	lw	t0, RS_DX3(s0)
	lw	t1, RS_DX4(s0)
	lw	t2, RS_DU3(s0)
	add	a1, a1, t0
	add	a2, a2, t1
	add	a3, a3, t2
	lw	t0, RS_DV3(s0)
	lw	t1, RS_STEPB(s0)
	lw	t2, RS_STEP(s0)
	add	a4, a4, t0
	add	a7, a7, t1
	add	a6, a6, t2
	addi	a5, a5, -1
	bnez	a5, .Lrow\sfx
	lw	ra, FR_BODY(sp)
	ret
	/* xa clipped to xmin: u and v move on to it */
.Lclip\sfx:
	sub	t2, t5, t0
	mul	t1, s4, t2
	mul	t2, a0, t2
	add	s2, s2, t1
	add	s3, s3, t2
	j	.Lclipped\sfx
.Lfixed\sfx:
	and	t5, s3, s7
#ifdef PCSX_VRAM_STRIDE
	srli	t1, t5, 5
	add	t5, t5, t1
#endif
	add	t5, t5, s8
.if \ap
	span2	\pr, 1, \b
.else
	span	\pr
.endif
	j	.Lnext\sfx
.endm

#ifndef UNAI_ROWS_AP
	UNAI_HOT_TEXT
	.balign 4
	.global unai_poly_4bpp_ld_rows_rv
	.type unai_poly_4bpp_ld_rows_rv, @function
unai_poly_4bpp_ld_rows_rv:
	addi	sp, sp, -FRAME
	sw	ra, 0(sp)
	sw	s0, 4(sp)
	sw	s1, 8(sp)
	sw	s2, 12(sp)
	sw	s3, 16(sp)
	sw	s4, 20(sp)
	sw	s5, 24(sp)
	sw	s6, 28(sp)
	sw	s7, 32(sp)
	sw	s8, 36(sp)
	sw	s9, 40(sp)
	sw	s10, 44(sp)
	sw	s11, 48(sp)
	mv	s0, a0
	jal	.Lbody
	j	.Lret

/* The rows of the record at s0; returns with ra, keeps nothing but s0
   and sp. Uses the frame of its caller. */
.Lbody:
	sw	ra, FR_BODY(sp)
	lw	a0, RS_DV(s0)
	lw	a1, RS_X3(s0)
	lw	a2, RS_X4(s0)
	lw	a3, RS_U3(s0)
	lw	a4, RS_V3(s0)
	lw	a5, RS_N(s0)
	lw	a6, RS_Y(s0)
	lw	a7, RS_BASE(s0)
	lw	s4, RS_DU(s0)
	slli	s5, a0, 1
	lw	s6, RS_UMASK(s0)
	lw	s7, RS_VMASK(s0)
	lw	s8, RS_TBA(s0)
	lw	t0, RS_LIT(s0)
	la	t1, unai_poly_lit_blend0
#ifdef PCSX_GPU_APPROX
	lui	t2, %hi(pcsx_gpu_approx)
	lw	t2, %lo(pcsx_gpu_approx)(t2)
	beqz	t2, 1f
	jump	unai_poly_rows_ap, t3
1:
	.global unai_poly_rows_rejoin
unai_poly_rows_rejoin:
#endif
	beq	t0, t1, .Lrowb
	/* Each row loop with its slow stubs next to it, in reach of its
	   branches; the return and the fill after them */
	.set	RS_SUB, 2
	.subsection RS_SUB
	rows	a, pix, pix_row, 0
	.set	RS_SUB, 4
	.subsection RS_SUB
	rows	b, pixb, pixb_row, 1
	.subsection 10

.Lret:
	lw	ra, 0(sp)
	lw	s0, 4(sp)
	lw	s1, 8(sp)
	lw	s2, 12(sp)
	lw	s3, 16(sp)
	lw	s4, 20(sp)
	lw	s5, 24(sp)
	lw	s6, 28(sp)
	lw	s7, 32(sp)
	lw	s8, 36(sp)
	lw	s9, 40(sp)
	lw	s10, 44(sp)
	lw	s11, 48(sp)
	addi	sp, sp, FRAME
	ret


/* Fills color t0 in the half of light row t1 as lit_fill() in unai_poly.c
   and returns the entry of t1 in t2. Keeps all registers but t0-t2, t6. */
.macro entry off, k
	addi	t0, a1, \k
	add	t2, a0, t0
	srai	t2, t2, 7
	max	t2, t2, zero
	min	t2, t2, a6
	or	a3, t6, t2
	slli	t2, t0, 5
	add	t2, t2, a4
	srai	t2, t2, 12
	max	t2, t2, zero
	min	t2, t2, a6
	slli	t2, t2, 5
	or	a3, a3, t2
	slli	t2, t0, 10
	add	t2, t2, a5
	srai	t2, t2, 17
	max	t2, t2, zero
	min	t2, t2, a6
	slli	t2, t2, 10
	or	a3, a3, t2
	sw	a3, \off(a2)
.endm

/* entry from r a0, g a4, b a5 with the dither value in them, at a3 + off.
   Uses t0, t2. */
.macro fentry off
	srai	t0, a0, 7
	or	t2, t6, t0
	srai	t0, a4, 12
	slli	t0, t0, 5
	or	t2, t2, t0
	srai	t0, a5, 17
	slli	t0, t0, 10
	or	t2, t2, t0
	sw	t2, \off(a3)
.endm

#ifdef PCSX_GPU_APPROX
	.global unai_poly_rows_fill
unai_poly_rows_fill:
#endif
fill:
	sw	a0, FR_FILL(sp)
	sw	a2, FR_FILL + 8(sp)
	sw	a3, FR_FILL + 12(sp)
	sw	a4, FR_FILL + 16(sp)
	sw	a5, FR_FILL + 20(sp)
	sh2add	t1, t0, t1
	lw	a0, RS_LIT(s0)
	/* the half: start 0 or 32 entries; filled[] gets start + c */
	sub	a2, t1, a0
	srai	a2, a2, 2
	andi	a2, a2, 32
#ifdef PCSX_UNAI_PIE
	la	a3, unai_poly_fill_pie
	lw	a3, 0(a3)
	beqz	a3, 5f
	/* in reach from the _il rows outside IRAM too */
	la	t0, unai_poly_fill_half
	jr	t0
5:
#endif
	add	a3, a2, t0
	lw	a4, LIT_NFILLED(a0)
	add	t2, a0, a4
	sb	a3, LIT_FILLED(t2)
	addi	a4, a4, 1
	sw	a4, LIT_NFILLED(a0)
	sh2add	a3, a3, a0
	sh1add	t2, t0, a0
	lhu	t6, LIT_CLUT(t2)
	bnez	t6, 1f
	lui	t2, 0x40000		/* LIT_SKIP */
	sw	t2, 0(a3)
	sw	t2, 64(a3)
	sw	t2, 256(a3)
	sw	t2, 320(a3)
	j	2f
1:	lw	a5, LIT_BGR(a0)
	andi	a0, t6, 0x1f
	zext.b	t2, a5
	mul	a0, a0, t2		/* r */
	srli	t2, a5, 8
	zext.b	t2, t2
	andi	a4, t6, 0x3e0
	mul	a4, a4, t2		/* g */
	srli	t2, a5, 16
	zext.b	t2, t2
	li	t0, 0x7c00
	and	a5, t6, t0
	mul	a5, a5, t2		/* b */
	lui	t2, 0x8
	and	t6, t6, t2
	addi sp, sp, -16
	sw t5, 0(sp)
	lui t5, 0x80000
	or t6, t6, t5
	lw t5, 0(sp)
	addi sp, sp, 16		/* LIT_ON | s & 0x8000 */
	addi	a2, a2, -64		/* dither value of the first row */
	/* products in 64..4047: with dither values -64..48 no clamp acts */
	li	t2, 4048 - 64
	addi	t0, a0, -64
	bgeu	t0, t2, 4f
	srli	t0, a4, 5
	addi	t0, t0, -64
	bgeu	t0, t2, 4f
	srli	t0, a5, 10
	addi	t0, t0, -64
	bgeu	t0, t2, 4f
	/* r, g and b with the dither value of the first row, stepped */
	add	a0, a0, a2
	slli	t0, a2, 5
	add	a4, a4, t0
	slli	t0, a2, 10
	add	a5, a5, t0
	fentry	0
	addi	a0, a0, 16
	addi	a4, a4, 512
	lui	t2, 4
	add	a5, a5, t2
	fentry	64
	addi	a0, a0, 48
	addi	a4, a4, 1536
	lui	t2, 12
	add	a5, a5, t2
	fentry	256
	addi	a0, a0, 16
	addi	a4, a4, 512
	lui	t2, 4
	add	a5, a5, t2
	fentry	320
	j	2f
4:	sw	a1, FR_FILL + 4(sp)
	sw	a6, FR_FILL + 24(sp)
	mv	a1, a2
	mv	a2, a3
	li	a6, 31
	entry	0, 0
	entry	64, 16
	entry	256, 64
	entry	320, 80
	lw	a1, FR_FILL + 4(sp)
	lw	a6, FR_FILL + 24(sp)
2:	lw	t2, 0(t1)
	lw	a0, FR_FILL(sp)
	lw	a2, FR_FILL + 8(sp)
	lw	a3, FR_FILL + 12(sp)
	lw	a4, FR_FILL + 16(sp)
	lw	a5, FR_FILL + 20(sp)
	ret
	/* the size includes the row loops and their slow stubs */
	.size unai_poly_4bpp_ld_rows_rv, . - unai_poly_4bpp_ld_rows_rv

#if defined(PCSX_UNAI_PIE) && !defined(UNAI_ROWS_IL)
/* CFG bits 7:4: vxrm, the rounding mode of instructions with rm = DYNAMIC */
#define CFG_VXRM	0xf0
/* fill_scr: s & 0x8000 and the entry's upper halfword of colors 0-7 and
   8-15, then the light r, g, b */
#define SCR_LIGHT	64

/* One dither row of eight colors: dv from a2, s & 0x8000 and the upper
   halfwords from t6, entries to a1, which then moves on by step. q0-q2 b,
   g, r products, q3 and q7 the shift counts 5 and -7, a3 0, a4 4095
   ((x >> 7) clamped to 31 is (x clamped to 4095) >> 7 for x >= -128). */
.macro vrow step
	/* IDF 5.5 assembler only accepts word-aligned increments. */
	esp.vldbc.16.ip	q4, a2, 0
	addi	a2, a2, 2
	esp.vld.128.ip	q6, t6, 16
	esp.vadd.s16	q5, q2, q4
	esp.vsat.s16	q5, q5, a3, a4
	esp.vsld.16	q5, q5, q7
	esp.orq	q5, q5, q6
	esp.vadd.s16	q6, q0, q4
	esp.vsat.s16	q6, q6, a3, a4
	esp.vsld.16	q6, q6, q7
	esp.vsld.16	q6, q6, q3
	esp.vadd.s16	q4, q1, q4
	esp.vsat.s16	q4, q4, a3, a4
	esp.vsld.16	q4, q4, q7
	esp.orq	q4, q4, q6
	esp.vsld.16	q4, q4, q3
	esp.vld.128.ip	q6, t6, -16
	esp.orq	q5, q5, q4
	esp.vzip.16	q5, q6
	esp.vst.128.ip	q5, a1, 16
	esp.vst.128.ip	q6, a1, \step
.endm

/* fill of unai_poly_rows.S with PIE: all 16 colors of the half at once as
   lit_fill() fills one; filled[] gets 64 + start. Entered from fill with
   a0 lit, a2 start, t1 the entry to return in t2, a0 and a2-a5 saved; t0
   is free.
   Returns to fill's caller. Clobbers q0-q7 and SAR; CFG is written back.
   Internal to the rows assembly. */
	.section .text.unai_poly_fill_half, "ax", @progbits
	.balign 4
	.global unai_poly_fill_half
	.type unai_poly_fill_half, @function
unai_poly_fill_half:
	sw	a1, FR_FILL + 4(sp)
	lw	a4, LIT_NFILLED(a0)
	add	a3, a0, a4
	ori	a5, a2, 64
	sb	a5, LIT_FILLED(a3)
	addi	a4, a4, 1
	sw	a4, LIT_NFILLED(a0)
	/* the light components as halfwords */
	lw	a5, LIT_BGR(a0)
	zext.b	a3, a5
	la	t6, fill_scr
	sh	a3, SCR_LIGHT(t6)
	srli	a3, a5, 8
	zext.b	a3, a3
	sh	a3, SCR_LIGHT + 2(t6)
	srli	a3, a5, 16
	zext.b	a3, a3
	sh	a3, SCR_LIGHT + 4(t6)
	/* rounding mode FLOOR for the right shifts */
	esp.movx.r.cfg	a3
	sw	a3, FR_CFG(sp)
	andi	a3, a3, ~CFG_VXRM
	esp.movx.w.cfg	a3
	la	a5, fill_k
	esp.vld.128.ip	q3, a5, 16
	esp.vld.128.ip	q7, a5, 16
	li	a3, 0
	sh2add	a1, a2, a0
	srli	a2, a2, 2
	sw	a2, FR_FILL + 24(sp)
	sw	zero, FR_PASS(sp)
	/* colors 0-7, then 8-15: CLUT colors to products and the rows of s &
	   0x8000 and of the upper halfword (LIT_ON or LIT_SKIP), then the four
	   dither rows */
1:	lw	a4, FR_PASS(sp)
	add	t6, a0, a4
	addi	t6, t6, LIT_CLUT
	esp.vld.128.ip	q0, t6, 0
	la	t6, fill_scr
	sh1add	t6, a4, t6
	la	a5, fill_k + 32
	esp.vld.128.ip	q4, a5, 16	/* 0x8000 */
	esp.zero.q	q6
	esp.andq	q5, q0, q4
	esp.vcmp.eq.s16	q6, q0, q6
	esp.vst.128.ip	q5, t6, 16
	esp.vld.128.ip	q5, a5, 16	/* 0xc000 */
	esp.andq	q6, q6, q5
	esp.xorq	q6, q6, q4
	esp.vst.128.ip	q6, t6, -16
	la	a2, fill_scr + SCR_LIGHT
	esp.vld.128.ip	q4, a5, 16	/* 0x1f */
	/* IDF 5.5 assembler only accepts word-aligned increments. */
	esp.vldbc.16.ip	q6, a2, 0
	addi	a2, a2, 2
	esp.andq	q5, q0, q4
	esp.movx.w.sar	a3
	esp.vmul.s16	q2, q5, q6	/* r */
	esp.vld.128.ip	q4, a5, 16	/* 0x3e0 */
	/* IDF 5.5 assembler only accepts word-aligned increments. */
	esp.vldbc.16.ip	q6, a2, 0
	addi	a2, a2, 2
	esp.andq	q5, q0, q4
	li	a4, 5
	esp.movx.w.sar	a4
	esp.vmul.s16	q1, q5, q6	/* g */
	esp.vld.128.ip	q4, a5, 16	/* 0x7c00 */
	/* IDF 5.5 assembler only accepts word-aligned increments. */
	esp.vldbc.16.ip	q6, a2, 0
	addi	a2, a2, 2
	esp.andq	q5, q0, q4
	li	a4, 10
	esp.movx.w.sar	a4
	esp.vmul.s16	q0, q5, q6	/* b */
	/* dither values from start - 64 */
	la	a2, fill_dv
	lw	a4, FR_FILL + 24(sp)
	add	a2, a2, a4
	li	a4, 4095
	vrow	48
	vrow	176
	vrow	48
	vrow	-304		/* to colors 8-15 of row 0 */
	lw	a4, FR_PASS(sp)
	addi	a4, a4, 16
	sw	a4, FR_PASS(sp)
	li	a5, 32
	bltu	a4, a5, 1b
	lw	a3, FR_CFG(sp)
	esp.movx.w.cfg	a3
	lw	t2, 0(t1)
	lw	a0, FR_FILL(sp)
	lw	a1, FR_FILL + 4(sp)
	lw	a2, FR_FILL + 8(sp)
	lw	a3, FR_FILL + 12(sp)
	lw	a4, FR_FILL + 16(sp)
	lw	a5, FR_FILL + 20(sp)
	ret
	.size unai_poly_fill_half, . - unai_poly_fill_half

/* int32_t unai_poly_fill_half_call(struct lit_table *t, int start)
   unai_poly_fill_half() from C for the boot check: fills the half start
   (0 or 32) of t and returns t->e[start]. */
	.section .text.unai_poly_fill_half_call, "ax", @progbits
	.balign 4
	.global unai_poly_fill_half_call
	.type unai_poly_fill_half_call, @function
unai_poly_fill_half_call:
	addi	sp, sp, -FRAME
	sw	ra, 0(sp)
	sw	a0, FR_FILL(sp)
	sw	a2, FR_FILL + 8(sp)
	sw	a3, FR_FILL + 12(sp)
	sw	a4, FR_FILL + 16(sp)
	sw	a5, FR_FILL + 20(sp)
	mv	a2, a1
	sh2add	t1, a2, a0
	jal	unai_poly_fill_half
	mv	a0, t2
	lw	ra, 0(sp)
	addi	sp, sp, FRAME
	ret
	.size unai_poly_fill_half_call, . - unai_poly_fill_half_call

/* void unai_poly_lit_clear(int32_t *e)
   Zeroes e[0..31] and e[64..95] (e 16-byte aligned): a half filled by
   unai_poly_fill_half(). Clobbers q0. After the rows code: its own section,
   as that code uses subsections. */
	.section .iram1.unai_poly_lit_clear, "ax", @progbits
	.balign 4
	.global unai_poly_lit_clear
	.type unai_poly_lit_clear, @function
unai_poly_lit_clear:
	esp.zero.q	q0
	.rept 7
	esp.vst.128.ip	q0, a0, 16
	.endr
	esp.vst.128.ip	q0, a0, 144
	.rept 8
	esp.vst.128.ip	q0, a0, 16
	.endr
	ret
	.size unai_poly_lit_clear, . - unai_poly_lit_clear

	/* PSRAM, as EXT_RAM_BSS_ATTR */
	.section .ext_ram.bss.fill_scr, "aw", @nobits
	.balign	16
fill_scr:
	.space	SCR_LIGHT + 8

	.section .rodata
	.balign	16
/* shift counts 5 and -7, then the masks in the order of use */
fill_k:
	.rept 8
	.half	5
	.endr
	.rept 8
	.half	-7
	.endr
	.rept 8
	.half	0x8000
	.endr
	.rept 8
	.half	0xc000
	.endr
	.rept 8
	.half	0x1f
	.endr
	.rept 8
	.half	0x3e0
	.endr
	.rept 8
	.half	0x7c00
	.endr
/* dither values of rows {0, 1, 4, 5} and {2, 3, 6, 7} */
fill_dv:
	.half	-64, -48, 0, 16, -32, -16, 32, 48
#endif
#endif

#ifdef UNAI_ROWS_AP
/* void unai_poly_rows_ap(void): the rows of .Lbody above with one texel per
   pixel pair, entered from .Lbody with its registers set (t0 RS_LIT, t1
   unai_poly_lit_blend0); returns with the frame's ra as .Lbody. In flash. */
	.text
	.balign 4
	.global unai_poly_rows_ap
	.type unai_poly_rows_ap, @function
unai_poly_rows_ap:
	/* pairs where |du| and |dv| are at most t2 (pcsx_gpu_approx, 1/1024
	   texel per pixel; all ones: everywhere), else the rows above */
	addi	t3, t2, 1
	beqz	t3, 1f
	neg	t3, s4
	max	t3, s4, t3
	neg	t4, a0
	max	t4, a0, t4
	maxu	t3, t3, t4
	bleu	t3, t2, 1f
	jump	unai_poly_rows_rejoin, t3
1:
	.set	RS_SUB, 0
	.subsection RS_SUB
	beq	t0, t1, .Lrowd
	rows	c, pix, pix_row, 0, 1
	.set	RS_SUB, 2
	.subsection RS_SUB
	rows	d, pixb, pixb_row, 1, 1
	.subsection 4
	.size unai_poly_rows_ap, . - unai_poly_rows_ap
#endif

