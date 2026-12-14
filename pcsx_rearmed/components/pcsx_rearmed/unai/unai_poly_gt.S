#include "rv32_base_asm.h"
/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Setup and rows of Gouraud textured 4 bpp polygons (RV32 with Zba and
   Zbb), as gpuDrawPolyGT() with the dithered Gouraud span of unai_poly.c.
   With UNAI_ROWS_IL (unai_poly_gt_il.S) the same code builds the bob and
   weave form: unai_poly_gt_rv_il, the first row by phase and G_DREW set by
   rows with pixels. */

/* void unai_poly_gt_rv(const struct unai_poly_gt_cmd *c)
   Sets up the triangles as polyUseTriangle() picks and orders them, the
   edge, texture and color slopes with the same divisions and the halves
   clipped to the drawing area, then steps the rows as the core and draws
   each span as gpuPolySpanFn<0x2a1>: with the PIE pass where
   unai_poly_4bpp_gd() takes it, else per pixel with the core's clamps.
   inn->u, v and gcol are left as the core's last row sets them;
   inn->u_inc, v_inc and ginc hold each triangle's steps while its rows
   draw and the last triangle's at the end. All arithmetic wraps in 32
   bits as the core's s32 arithmetic on RV32. */

/* Byte offsets in struct unai_poly_gt_cmd (unai_poly.h) */
#define G_W		0
#define G_QUAD		4
#define G_VRAM		8
#define G_XMIN		12
#define G_YMIN		16
#define G_XMAX		20
#define G_YMAX		24
#define G_OFFX		28
#define G_OFFY		32
#define G_SKIP		36
#define G_INN		40
#define G_DW		44
#define G_PIE		60
#define G_UMASK		64
#define G_VMASK		68
#define G_TEXEND	72
#ifdef PCSX_GPU_APPROX
#define G_PIEK		84
#endif
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
/* first in iram0_text, ahead of code whose size changes often; in
   flash without PCSX_IRAM_MORE_HOT, as pcsx_memory.lf maps it */
#if defined(UNAI_ROWS_IL) || !defined(CONFIG_PCSX_IRAM_MORE_HOT)
#define UNAI_HOT_TEXT .text
#else
#define UNAI_HOT_TEXT .section .iram1.unai_poly_gt, "ax", @progbits
#endif

#ifdef UNAI_ROWS_IL
#define unai_poly_gt_rv		unai_poly_gt_rv_il
#define G_PHASE		76
#define G_DREW		80	/* nonzero after a row with pixels */
#endif

/* Byte offsets in struct unai_poly_inn */
#define INN_TBA		0
#define INN_CBA		4
#define INN_U		8
#define INN_V		12
#define INN_UINC	24
#define INN_VINC	28
#define INN_GCOL	40
#define INN_GINC	48

#ifdef PCSX_VRAM_STRIDE
#define ROW_BYTES	(PCSX_VRAM_STRIDE * 2)
#else
#define ROW_BYTES	2048
#endif

/* Frame: ra and s0-s11, the vertices (x, y, then u, v, r, g, b), the
   triangle's span slopes (u, v, r, g, b), the starts and steps of edge 3,
   four records, the last triangle's steps and flags */
#define GF_SIZE		768
#define GF_V		64
#define GF_D4		192
#define GF_A3		212
#define GF_D3		232
#define GF_REC		256
#define GREC		100
#define GF_LAST		656
#define GF_SET		672
#define GF_CMD		676
#define GF_END		680
#define GF_INC		684
#define GF_SR		704	/* light steps r, g, b */
#define GF_LST		716	/* their steps of two pixels as lanes */
#define GF_SAVE		728	/* span registers across the pass */
#define GF_PSET		756	/* record whose rows the pass state holds */

/* Record: VRAM row, rows, y, row step, x3, x4 and their steps, edge 3
   starts and steps (u, v, r, g, b), span slopes, packed color step */
#define R_BASE		0
#define R_N		4
#define R_Y		8
#define R_STEP		12
#define R_X3		16
#define R_X4		20
#define R_DX3		24
#define R_DX4		28
#define R_A3		32
#define R_D3		52
#define R_D4		72
#define R_GI0		92
#define R_GI1		96

/* struct gd_pie (unai_poly.c): vector rows, the lights and the scalars */
#define ST_LIGHTS	(21 * 16)
#define ST_U		(24 * 16 + 8)
#define ST_V		(24 * 16 + 12)
#define ST_UINC		(24 * 16 + 16)
#define ST_VINC		(24 * 16 + 20)

/* Light step s of a triangle (st in t0) as pie_light(): the step of two
   pixels to the frame, the rows of 8 steps up (s >= 0) and down. Uses
   t2-t4. */
.macro pie_steps s, k, up, down
	slli	t2, \s, 1
	srli	t3, \s, 31
	sub	t3, t2, t3
	slli	t3, t3, 16
	zext.h	t2, t2
	or	t2, t2, t3
	sw	t2, GF_LST + \k(sp)
	slli	t2, \s, 3
	zext.h	t2, t2
	slli	t3, t2, 16
	or	t2, t2, t3
	neg	t3, \s
	slli	t3, t3, 3
	zext.h	t3, t3
	slli	t4, t3, 16
	or	t3, t3, t4
	bltz	\s, 1f
	li	t3, 0
	j	2f
1:	li	t2, 0
2:	.irp w, 0, 4, 8, 12
	sw	t2, \up + \w(t0)
	sw	t3, \down + \w(t0)
	.endr
.endm

/* Lights of pixels 0-7 from the 16-bit light c (st in t0). Uses t1-t3. */
.macro pie_light c, k, off
	lw	t1, GF_SR + \k(sp)
	add	t2, \c, t1
	slli	t2, t2, 16
	or	t2, t2, \c
	lw	t3, GF_LST + \k(sp)
	sw	t2, \off(t0)
	add	t2, t2, t3
	sw	t2, \off + 4(t0)
	add	t2, t2, t3
	sw	t2, \off + 8(t0)
	add	t2, t2, t3
	sw	t2, \off + 12(t0)
.endm

/* Light t0 and light + step * (count - 1) (count - 1 in t3) in 0..t2,
   else the span stays off the pass. Uses t1. */
.macro light_in k
	bltu	t2, t0, .Lgt_px
	lw	t1, GF_SR + \k(sp)
	mul	t1, t1, t3
	add	t1, t1, t0
	bltu	t2, t1, .Lgt_px
.endm

/* Channel k at xa: A3 + (D4 * f >> 10) + 512, f in t4; then A3 steps to
   the next row. Uses t0, t1. */
.macro chan_at k, r
	lw	t0, R_D4 + \k(s0)
	mul	t0, t0, t4
	srai	t0, t0, 10
	lw	t1, R_A3 + \k(s0)
	add	\r, t1, t0
	addi	\r, \r, 512
	lw	t0, R_D3 + \k(s0)
	add	t1, t1, t0
	sw	t1, R_A3 + \k(s0)
.endm

/* A3 of channel k steps to the next row. Uses t0, t1. */
.macro chan_step k
	lw	t0, R_A3 + \k(s0)
	lw	t1, R_D3 + \k(s0)
	add	t0, t0, t1
	sw	t0, R_A3 + \k(s0)
.endm

/* Channel k += D4 * t4 (clip at xmin). Uses t0. */
.macro chan_clip k, r
	lw	t0, R_D4 + \k(s0)
	mul	t0, t0, t4
	add	\r, \r, t0
.endm

/* Pixel registers: 31, the mask bit, v mask */
.macro pix_regs
	li	a7, 31
	lui	t5, 0xffff8
	lw	t6, G_VMASK(s11)
.endm

/* One pixel at a0 as gpuPolySpanFn<0x2a1>: texel at u a2, v * 2 a3, CLUT
   color, gpuLightingTXTGouraudDither() with c0 a4 (r, g), c1 a5 (b) and
   the dither byte of a6; then steps. tba s1, u mask s2, CLUT s7, steps
   s3-s6. Uses t0-t4. */
.macro gdpix
	srli	t0, a2, 11
	and	t0, t0, s2
	and	t1, a3, t6
	add	t0, t0, s1
	add	t0, t0, t1
#ifdef PCSX_VRAM_STRIDE
	srli	t1, t1, 5
	add	t0, t0, t1
#endif
	lbu	t0, 0(t0)
	srli	t1, a2, 8
	andi	t1, t1, 4
	srl	t0, t0, t1
	andi	t0, t0, 15
	sh1add	t0, t0, s7
	lhu	t2, 0(t0)
	add	a2, a2, s3
	add	a3, a3, s4
	beqz	t2, 1f
	sext.b	t3, a6
	andi	t0, t2, 31
	srli	t1, a4, 8
	zext.b	t1, t1
	mul	t0, t0, t1
	add	t0, t0, t3
	max	t0, t0, zero
	srai	t0, t0, 7
	minu	t0, t0, a7
	srli	t1, t2, 5
	andi	t1, t1, 31
	srli	t4, a4, 24
	mul	t1, t1, t4
	add	t1, t1, t3
	max	t1, t1, zero
	srai	t1, t1, 7
	minu	t1, t1, a7
	slli	t1, t1, 5
	or	t0, t0, t1
	srli	t1, t2, 10
	andi	t1, t1, 31
	srli	t4, a5, 8
	zext.b	t4, t4
	mul	t1, t1, t4
	add	t1, t1, t3
	max	t1, t1, zero
	srai	t1, t1, 7
	minu	t1, t1, a7
	slli	t1, t1, 10
	or	t0, t0, t1
	and	t2, t2, t5
	or	t0, t0, t2
	sh	t0, 0(a0)
1:	addi	a0, a0, 2
	rori	a6, a6, 8
	add	a4, a4, s5
	add	a5, a5, s6
.endm

/* (a << 10) / b into d; b != 0 */
.macro div10 d, a, b
	slli	\d, \a, 10
	div	\d, \d, \b
.endm

/* Edge 3 steps of the five channels: (q1 - q0) << 10 / dy with dy in t0
   (zero: zero steps); q0 and q1 vertex pointers. Uses t3-t6. */
.macro edge3 q0, q1
	bnez	t0, 1f
	.irp k, 0, 4, 8, 12, 16
	sw	zero, GF_D3 + \k(sp)
	.endr
	j	2f
1:	.irp k, 0, 4, 8, 12, 16
	lw	t4, 8 + \k(\q1)
	lw	t5, 8 + \k(\q0)
	sub	t4, t4, t5
	div10	t6, t4, t0
	sw	t6, GF_D3 + \k(sp)
	.endr
2:
.endm

/* Edge 3 starts: q << 10, plus the steps times t0 if add */
.macro start3 q, add
	.irp k, 0, 4, 8, 12, 16
	lw	t4, 8 + \k(\q)
	slli	t4, t4, 10
.if \add
	lw	t5, GF_D3 + \k(sp)
	mul	t5, t5, t0
	add	t4, t4, t5
.endif
	sw	t4, GF_A3 + \k(sp)
	.endr
.endm

/* Edge 3 starts += steps times t0 */
.macro step3
	.irp k, 0, 4, 8, 12, 16
	lw	t4, GF_A3 + \k(sp)
	lw	t6, GF_D3 + \k(sp)
	mul	t6, t6, t0
	add	t4, t4, t6
	sw	t4, GF_A3 + \k(sp)
	.endr
.endm

/* One half: rows ya t1 .. yb t2, x3 s10, x4 s11 with steps a6, a7, the
   channels in the frame; s3 takes the record. Clips to the drawing area,
   takes the first row skip keeps. Uses t0, t3-t6, s8. */
.macro half
	lw	t0, G_YMIN(s0)
	sub	t0, t0, t1
	blez	t0, 3f
	mul	t3, a6, t0
	add	s10, s10, t3
	mul	t3, a7, t0
	add	s11, s11, t3
	step3
	add	t1, t1, t0
3:	lw	t0, G_YMAX(s0)
	min	t2, t2, t0
	sub	t2, t2, t1
	blez	t2, 9f
	lw	s8, G_SKIP(s0)
	beqz	s8, 4f
#ifdef UNAI_ROWS_IL
	lw	t0, G_PHASE(s0)
	xor	t0, t0, t1
	andi	t0, t0, 1
#else
	andi	t0, t1, 1
#endif
	beqz	t0, 4f
	addi	t2, t2, -1
	beqz	t2, 9f
	addi	t1, t1, 1
	add	s10, s10, a6
	add	s11, s11, a7
	li	t0, 1
	step3
4:	add	t2, t2, s8
	srl	t2, t2, s8
	sw	t2, R_N(s3)
	sw	t1, R_Y(s3)
	addi	t0, s8, 1
	sw	t0, R_STEP(s3)
	sw	s10, R_X3(s3)
	sw	s11, R_X4(s3)
	sll	t0, a6, s8
	sw	t0, R_DX3(s3)
	sll	t0, a7, s8
	sw	t0, R_DX4(s3)
	.irp k, 0, 4, 8, 12, 16
	lw	t4, GF_A3 + \k(sp)
	sw	t4, R_A3 + \k(s3)
	lw	t4, GF_D3 + \k(sp)
	sll	t4, t4, s8
	sw	t4, R_D3 + \k(s3)
	lw	t4, GF_D4 + \k(sp)
	sw	t4, R_D4 + \k(s3)
	.endr
	lw	t0, GF_INC(sp)
	sw	t0, R_GI0(s3)
	lw	t0, GF_INC + 4(sp)
	sw	t0, R_GI1(s3)
	li	t0, ROW_BYTES
	mul	t0, t0, t1
	lw	t3, G_VRAM(s0)
	add	t0, t0, t3
	sw	t0, R_BASE(s3)
	addi	s3, s3, GREC
9:
.endm

	UNAI_HOT_TEXT
	.balign 4
	.global unai_poly_gt_rv
	.type unai_poly_gt_rv, @function
unai_poly_gt_rv:
	addi	sp, sp, -GF_SIZE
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
	sw	a0, GF_CMD(sp)
	lw	s1, G_W(s0)
	lw	s2, G_QUAD(s0)
	/* vertices: color, xy and uv words, 12 bytes apart */
	addi	t0, sp, GF_V
	addi	t2, s2, 3
1:	lw	t3, 0(s1)
	lw	t4, 4(s1)
	lw	t5, 8(s1)
	slli	t6, t4, 21
	srai	t6, t6, 21
	sw	t6, 0(t0)
	slli	t6, t4, 5
	srai	t6, t6, 21
	sw	t6, 4(t0)
	zext.b	t6, t5
	sw	t6, 8(t0)
	srli	t6, t5, 8
	zext.b	t6, t6
	sw	t6, 12(t0)
	zext.b	t6, t3
	sw	t6, 16(t0)
	srli	t6, t3, 8
	zext.b	t6, t6
	sw	t6, 20(t0)
	srli	t6, t3, 16
	zext.b	t6, t6
	sw	t6, 24(t0)
	addi	t0, t0, 32
	addi	s1, s1, 12
	addi	t2, t2, -1
	bnez	t2, 1b
	addi	s2, s2, 1		/* triangles */
	addi	s3, sp, GF_REC
	li	s4, 0
	sw	zero, GF_SET(sp)
.Lgt_tri:
	slli	t0, s4, 5
	add	t0, t0, sp
	addi	t0, t0, GF_V
	lw	a0, 0(t0)
	lw	a1, 4(t0)
	lw	a2, 32(t0)
	lw	a3, 36(t0)
	lw	a4, 64(t0)
	lw	a5, 68(t0)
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
	bge	a6, a7, .Lgt_next
	sub	a6, t6, t4
	li	a7, 512
	bge	a6, a7, .Lgt_next
	lw	a6, G_OFFX(s0)
	add	a6, a6, t1
	slli	a6, a6, 21
	srai	a6, a6, 21
	sub	a6, a6, t1
	lw	a7, G_OFFY(s0)
	add	a7, a7, t4
	slli	a7, a7, 21
	srai	a7, a7, 21
	sub	a7, a7, t4
	lw	ra, G_XMIN(s0)
	add	t1, t1, a6
	max	t1, t1, ra
	lw	ra, G_XMAX(s0)
	add	t2, t2, a6
	min	t2, t2, ra
	bge	t1, t2, .Lgt_next
	lw	ra, G_YMIN(s0)
	add	t4, t4, a7
	max	t4, t4, ra
	lw	ra, G_YMAX(s0)
	add	t6, t6, a7
	min	t6, t6, ra
	bge	t4, t6, .Lgt_next
	/* order by y: q0 s5 least, q1 s6 = (least + highest) ^ 3, q2 s7 highest */
	slli	s5, t3, 5
	add	s5, s5, t0
	add	s6, t3, t5
	xori	s6, s6, 3
	slli	s6, s6, 5
	add	s6, s6, t0
	slli	s7, t5, 5
	add	s7, s7, t0
	lw	a0, 0(s5)
	lw	a1, 4(s5)
	lw	a2, 0(s6)
	lw	a3, 4(s6)
	lw	a4, 0(s7)
	lw	a5, 4(s7)
	add	a0, a0, a6
	add	a1, a1, a7
	add	a2, a2, a6
	add	a3, a3, a7
	add	a4, a4, a6
	add	a5, a5, a7
	/* x0 a0 y0 a1 x1 a2 y1 a3 x2 a4 y2 a5 */
	sub	t1, a5, a1		/* y2 - y0 */
	sub	t2, a5, a3		/* y2 - y1 */
	sub	t0, a4, a2
	mul	s8, t0, t1
	sub	t0, a4, a0
	mul	t0, t0, t2
	sub	s8, s8, t0		/* dx4 */
	.irp k, 0, 4, 8, 12, 16
	lw	t4, 8 + \k(s7)
	lw	t5, 8 + \k(s6)
	lw	t6, 8 + \k(s5)
	sub	t5, t4, t5
	mul	t5, t5, t1
	sub	t6, t4, t6
	mul	t6, t6, t2
	sub	t5, t5, t6
	sw	t5, GF_D4 + \k(sp)
	.endr
	mv	s9, s8			/* dx: its sign picks the long edge */
	srai	t1, s8, 31		/* -1 when dx4 < 0 */
	xor	s8, s8, t1
	sub	s8, s8, t1
	bnez	s8, 7f
	.irp k, 0, 4, 8, 12, 16
	sw	zero, GF_D4 + \k(sp)
	.endr
	j	8f
7:	.irp k, 0, 4, 8, 12, 16
	lw	t5, GF_D4 + \k(sp)
	xor	t5, t5, t1
	sub	t5, t5, t1
	div10	t6, t5, s8
	sw	t6, GF_D4 + \k(sp)
	.endr
8:
	/* gpuPackGouraudColInc(): (d >> 2) + (d < 0), 16 bits each */
	lw	t0, GF_D4 + 8(sp)
	srai	t3, t0, 2
	srli	t0, t0, 31
	add	t3, t3, t0
	zext.h	t3, t3
	lw	t0, GF_D4 + 12(sp)
	srai	t4, t0, 2
	srli	t0, t0, 31
	add	t4, t4, t0
	slli	t4, t4, 16
	or	t3, t3, t4
	lw	t0, GF_D4 + 16(sp)
	srai	t4, t0, 2
	srli	t0, t0, 31
	add	t4, t4, t0
	zext.h	t4, t4
	sw	t3, GF_INC(sp)
	sw	t4, GF_INC + 4(sp)
	sw	t3, GF_LAST + 8(sp)
	sw	t4, GF_LAST + 12(sp)
	lw	t0, GF_D4(sp)
	sw	t0, GF_LAST(sp)
	lw	t0, GF_D4 + 4(sp)
	sw	t0, GF_LAST + 4(sp)
	sw	s0, GF_SET(sp)		/* a triangle was set up */
	/* first half: ya t1 = y0, yb t2 = y1, x3 = x4 = x0 */
	slli	s10, a0, 10
	mv	s11, s10
	bgez	s9, 10f
	/* dx < 0: edge 3 from 0 to 2, edge 4 from 0 to 1 */
	sub	t0, a5, a1
	li	a6, 0
	beqz	t0, 11f
	sub	t3, a4, a0
	div10	a6, t3, t0
11:	edge3	s5, s7
	li	a7, 0
	sub	t0, a3, a1
	beqz	t0, 12f
	sub	t3, a2, a0
	div10	a7, t3, t0
	j	12f
10:	/* dx >= 0: edge 3 from 0 to 1, edge 4 from 0 to 2 */
	sub	t0, a3, a1
	li	a6, 0
	beqz	t0, 13f
	sub	t3, a2, a0
	div10	a6, t3, t0
13:	edge3	s5, s6
	li	a7, 0
	sub	t0, a5, a1
	beqz	t0, 12f
	sub	t3, a4, a0
	div10	a7, t3, t0
12:	start3	s5, 0
	mv	t1, a1
	mv	t2, a3
	half
	/* second half: ya = y1, yb = y2 */
	beq	a3, a5, .Lgt_next
	sub	t0, a3, a1		/* y1 - y0 */
	bgez	s9, 14f
	/* dx < 0: edge 3 goes on, edge 4 from 1 to 2 */
	slli	s10, a0, 10
	mul	t3, a6, t0
	add	s10, s10, t3
	slli	s11, a2, 10
	start3	s5, 1
	li	a7, 0
	sub	t0, a5, a3
	beqz	t0, 15f
	sub	t3, a4, a2
	div10	a7, t3, t0
	j	15f
14:	/* dx >= 0: edge 3 from 1 to 2, edge 4 goes on */
	slli	s11, a0, 10
	mul	t3, a7, t0
	add	s11, s11, t3
	slli	s10, a2, 10
	sub	t0, a5, a3
	li	a6, 0
	beqz	t0, 16f
	sub	t3, a4, a2
	div10	a6, t3, t0
16:	edge3	s6, s7
	start3	s6, 0
15:	mv	t1, a3
	mv	t2, a5
	half
.Lgt_next:
	addi	s4, s4, 1
	blt	s4, s2, .Lgt_tri

	/* the rows of the records */
	sw	s3, GF_END(sp)
	addi	s0, sp, GF_REC
	bgeu	s0, s3, .Lgt_done
	lw	s11, GF_CMD(sp)
	lw	t0, G_INN(s11)
	lw	s1, INN_TBA(t0)
	lw	s7, INN_CBA(t0)
	lw	s2, G_UMASK(s11)
	sw	zero, GF_PSET(sp)
.Lgt_rec:
	/* the triangle's steps: inn as the core, s3-s6 for the spans */
	lw	t1, G_INN(s11)
	lw	s3, R_D4(s0)
	sw	s3, INN_UINC(t1)
	lw	s4, R_D4 + 4(s0)
	sw	s4, INN_VINC(t1)
	slli	s4, s4, 1
	lw	s5, R_GI0(s0)
	sw	s5, INN_GINC(t1)
	lw	s6, R_GI1(s0)
	sw	s6, INN_GINC + 4(t1)
	lw	s8, R_Y(s0)
	lw	s9, R_BASE(s0)
	lw	s10, R_N(s0)
#ifdef PCSX_UNAI_PIE
	/* light steps r, g, b as gd_pie() */
	sext.h	t0, s5
	sw	t0, GF_SR(sp)
	srli	t1, s5, 16
	srli	t0, t0, 31
	add	t1, t1, t0
	sext.h	t1, t1
	sw	t1, GF_SR + 4(sp)
	sext.h	t0, s6
	sw	t0, GF_SR + 8(sp)
#endif
.Lgt_row:
	/* xa, xb and u, v, r, g, b at xa as gpuDrawPolyGT() */
	lw	t0, R_X3(s0)
	lw	t1, R_X4(s0)
	addi	t2, t0, 1023
	srai	t2, t2, 10
	addi	t3, t1, 1023
	srai	t3, t3, 10
	/* xa, xb clipped: t5, t6. An empty row other than the record's last
	   only steps the channels. */
	lw	t5, G_XMIN(s11)
	max	t5, t2, t5
	lw	t6, G_XMAX(s11)
	min	t6, t3, t6
	blt	t5, t6, 3f
	li	t4, 1
	beq	s10, t4, 3f
	.irp k, 0, 4, 8, 12, 16
	chan_step \k
	.endr
	j	.Lgt_step
3:	slli	t4, t2, 10
	sub	t4, t4, t0
	chan_at	0, a2
	chan_at	4, a3
	chan_at	8, a4
	chan_at	12, a5
	chan_at	16, a6
	beq	t2, t5, 1f
	sub	t4, t5, t2
	mv	t2, t5
	chan_clip 0, a2
	chan_clip 4, a3
	chan_clip 8, a4
	chan_clip 12, a5
	chan_clip 16, a6
1:	mv	t3, t6
	/* gcol as gpuPackGouraudCol(): c0 a4, c1 a5 */
	srli	a4, a4, 2
	zext.h	a4, a4
	srli	a5, a5, 2
	slli	a5, a5, 16
	or	a4, a4, a5
	srli	a6, a6, 2
	zext.h	a5, a6
	/* inn->u, v and gcol of the record's last row: only the command's last
	   row stays, as the core leaves them */
	li	t0, 1
	bne	s10, t0, 2f
	lw	t0, G_INN(s11)
	sw	a2, INN_U(t0)
	sw	a3, INN_V(t0)
	sw	a4, INN_GCOL(t0)
	sw	a5, INN_GCOL + 4(t0)
2:	sub	t4, t3, t2
	blez	t4, .Lgt_step
#ifdef UNAI_ROWS_IL
	sw	t4, G_DREW(s11)
#endif
	/* span: dst a0, end a1, u a2, v * 2 a3, dither bytes a6 from pixel x */
	sh1add	a0, t2, s9
	sh1add	a1, t4, a0
	slli	a3, a3, 1
	andi	t0, s8, 3
	sh2add	t0, t0, s11
	lw	a6, G_DW(t0)
	srli	t1, a0, 1
	andi	t1, t1, 3
	slli	t1, t1, 3
	ror	a6, a6, t1
	pix_regs
#ifdef PCSX_UNAI_PIE
	/* the PIE pass as unai_poly_4bpp_gd(): from 16 pixels after an odd
	   one, lights in 0..0x82ff, not over its CLUT or texels */
	lw	t0, G_PIE(s11)
	beqz	t0, .Lgt_px
	srli	t1, a0, 1
	andi	t1, t1, 1
	addi	t1, t1, 16
	bltu	t4, t1, .Lgt_px
	addi	t3, t4, -1
	li	t2, 0x82ff
	zext.h	t0, a4
	light_in 0
	srli	t0, a4, 16
	light_in 4
	zext.h	t0, a5
	light_in 8
	/* pie_overlap() */
	addi	t0, s7, 32
	bgeu	a0, t0, 3f
	bltu	s7, a1, .Lgt_px
3:	bgeu	s1, a1, .Lgt_pie
	lw	t0, G_TEXEND(s11)
	add	t0, t0, s1
	bltu	t0, a0, .Lgt_pie
	bgeu	s1, a0, .Lgt_px
	sub	t0, a0, s1
	li	t2, ROW_BYTES
	divu	t1, t0, t2
	mul	t3, t1, t2
	sub	t3, t0, t3
	bgeu	s2, t3, .Lgt_px
	sub	t4, a1, a0
	add	t4, t4, t3
	bgeu	t2, t4, .Lgt_pie
	addi	t1, t1, 1
	mul	t1, t1, t2
	lw	t0, G_TEXEND(s11)
	sub	t0, t0, s2
	bgeu	t0, t1, .Lgt_px
.Lgt_pie:
	andi	t0, a0, 2
	beqz	t0, 4f
	gdpix
4:	lw	t0, G_PIE(s11)
	/* the triangle's rows and steps, at its first pass */
	lw	t1, GF_PSET(sp)
	beq	t1, s0, 5f
	sw	s0, GF_PSET(sp)
	lw	t1, GF_SR(sp)
	pie_steps t1, 0, 0, 16		/* rows ROW_R, ROW_R + 1 */
	lw	t1, GF_SR + 4(sp)
	pie_steps t1, 4, 80, 96		/* ROW_G + 1, + 2 */
	lw	t1, GF_SR + 8(sp)
	pie_steps t1, 8, 176, 192	/* ROW_B + 1, + 2 */
	sw	s3, ST_UINC(t0)
	sw	s4, ST_VINC(t0)
5:
	/* dither rows: d01 t1, d23 t2 as lanes of the dither bytes */
	sext.b	t1, a6
	zext.h	t1, t1
	slli	t2, a6, 16
	srai	t2, t2, 24
	slli	t2, t2, 16
	or	t1, t1, t2
	srli	t2, a6, 16
	sext.b	t2, t2
	zext.h	t2, t2
	srai	t3, a6, 24
	slli	t3, t3, 16
	or	t2, t2, t3
	.irp r, 32, 112, 208	/* rows ROW_R + 2, ROW_G + 3, ROW_B + 3 */
	sw	t1, \r(t0)
	sw	t2, \r + 4(t0)
	sw	t1, \r + 8(t0)
	sw	t2, \r + 12(t0)
	.endr
	zext.h	t4, a4
	pie_light t4, 0, ST_LIGHTS
	srli	t4, a4, 16
	pie_light t4, 4, (ST_LIGHTS + 16)
	zext.h	t4, a5
	pie_light t4, 8, (ST_LIGHTS + 32)
	sw	a2, ST_U(t0)
	sw	a3, ST_V(t0)
	sw	a0, GF_SAVE(sp)
	sw	a1, GF_SAVE + 4(sp)
	sw	a2, GF_SAVE + 8(sp)
	sw	a3, GF_SAVE + 12(sp)
	sw	a4, GF_SAVE + 16(sp)
	sw	a5, GF_SAVE + 20(sp)
	sw	a6, GF_SAVE + 24(sp)
	/* full passes; the last 3-7 pixels as one more pass (k in a3) */
	sub	a1, a1, a0
	srli	a3, a1, 1
	andi	a3, a3, 7
	srli	a1, a1, 4
	li	t1, 3
	bltu	a3, t1, 6f
	addi	a1, a1, 1
	j	7f
6:	li	a3, 8			/* all passes full */
7:	mv	a2, t0
#ifdef PCSX_GPU_APPROX
	/* the pass poly_gt() chose for this command */
	lw	t1, G_PIEK(s11)
	jalr	t1
#else
	call	unai_poly_4bpp_gd_esp_pie_k
#endif
	mv	t4, a0			/* pixels drawn */
	lw	a0, GF_SAVE(sp)
	lw	a1, GF_SAVE + 4(sp)
	lw	a2, GF_SAVE + 8(sp)
	lw	a3, GF_SAVE + 12(sp)
	lw	a4, GF_SAVE + 16(sp)
	lw	a5, GF_SAVE + 20(sp)
	lw	a6, GF_SAVE + 24(sp)
	sh1add	a0, t4, a0
	mul	t1, t4, s3
	add	a2, a2, t1
	mul	t1, t4, s4
	add	a3, a3, t1
	mul	t1, t4, s5
	add	a4, a4, t1
	mul	t1, t4, s6
	add	a5, a5, t1
	pix_regs
	bgeu	a0, a1, .Lgt_step
#endif
.Lgt_px:
	gdpix
	bltu	a0, a1, .Lgt_px
.Lgt_step:
	.irp k, R_X3, R_X4
	lw	t0, \k(s0)
	lw	t1, \k + 8(s0)
	add	t0, t0, t1
	sw	t0, \k(s0)
	.endr
	lw	t0, R_STEP(s0)
	add	s8, s8, t0
	li	t1, ROW_BYTES
	mul	t0, t0, t1
	add	s9, s9, t0
	addi	s10, s10, -1
	bnez	s10, .Lgt_row
	addi	s0, s0, GREC
	lw	t0, GF_END(sp)
	bltu	s0, t0, .Lgt_rec
.Lgt_done:
	/* the last triangle's steps, as the core leaves them */
	lw	t0, GF_SET(sp)
	beqz	t0, 3f
	lw	t1, GF_CMD(sp)
	lw	t1, G_INN(t1)
	lw	t0, GF_LAST(sp)
	sw	t0, INN_UINC(t1)
	lw	t0, GF_LAST + 4(sp)
	sw	t0, INN_VINC(t1)
	lw	t0, GF_LAST + 8(sp)
	sw	t0, INN_GINC(t1)
	lw	t0, GF_LAST + 12(sp)
	sw	t0, INN_GINC + 4(t1)
3:	lw	ra, 0(sp)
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
	addi	sp, sp, GF_SIZE
	ret
	.size unai_poly_gt_rv, . - unai_poly_gt_rv
