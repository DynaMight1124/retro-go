#include "rv32_base_asm.h"
/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifdef UNAI_PIE_AP
#define unai_poly_4bpp_gd_esp_pie	unai_poly_4bpp_gd_esp_pie_ap
#define unai_poly_4bpp_gd_esp_pie_k	unai_poly_4bpp_gd_esp_pie_k_ap
#define UNAI_PIE_PAIRS
#elif defined(UNAI_PIE_A2)
#define unai_poly_4bpp_gd_esp_pie	unai_poly_4bpp_gd_esp_pie_a2
#define unai_poly_4bpp_gd_esp_pie_k	unai_poly_4bpp_gd_esp_pie_k_a2
#define UNAI_PIE_PAIRS
#elif defined(UNAI_PIE_BLEND)
/* the blended form (unai_poly_esp_pie_b0.S): blending mode 0 */
#define unai_poly_4bpp_gd_esp_pie	unai_poly_4bpp_gd_esp_pie_b0
#define unai_poly_4bpp_gd_esp_pie_k	unai_poly_4bpp_gd_esp_pie_k_b0
#endif
/* first in iram0_text, ahead of code whose size changes often */
#if defined(UNAI_ROWS_IL) || defined(UNAI_PIE_PAIRS) || defined(UNAI_PIE_BLEND)
#define UNAI_HOT_TEXT .text
#else
#define UNAI_HOT_TEXT .section .iram1.unai_poly_esp_pie, "ax", @progbits
#endif


/* 4 bpp spans with dithered Gouraud lighting with ESP PIE (RISC-V XespV),
   eight pixels per pass in 16-bit lanes. See unai_poly.c for the layout of
   the state and the value ranges. */

/* unsigned unai_poly_4bpp_gd_esp_pie(uint16_t *dst, unsigned groups,
                                      struct gd_pie *st)
   dst: 4-byte aligned. st: 16-byte aligned. Draws up to groups passes of
   eight pixels and returns the passes drawn; it stops before a pass with a
   transparent texel. Clobbers q0-q7 and SAR (caller-saved; the FreeRTOS
   port saves them per task). CFG is per core and not saved per task: the
   pass clears its rounding mode (FLOOR) for the right shifts and writes the
   configuration read at entry back on return. Saves s0, s1, s3, s4 and
   s8-s11 (and s2 with padded VRAM rows). Calls nothing. A full pass
   before the last full pass may read the texels of the next full pass
   before it stores its own, so the caller checks that the pixels from dst
   hold no CLUT entry and no texel of the window.

   unsigned unai_poly_4bpp_gd_esp_pie_k(uint16_t *dst, unsigned groups,
                                        struct gd_pie *st, unsigned k)
   The same with k (a3) in 3..8: the last pass draws k pixels when k <= 7,
   all passes are full when k = 8. Returns the pixels drawn; a last pass
   with a transparent texel among its k pixels is not drawn. The pixels
   past k read no texel and are not stored. */

/* Byte offsets in struct gd_pie: 18 vector rows in the order of use, the
   rows 0x1f, 0xff and -8, the lights (stepped in place), the scalars. */
#define ST_CONST	(18 * 16)
#define ST_LIGHTS	(21 * 16)
#define ST_TBA		(24 * 16)
#define ST_CBA		(ST_TBA + 4)
#define ST_U		(ST_TBA + 8)
#define ST_V		(ST_TBA + 12)
#define ST_UINC		(ST_TBA + 16)
#define ST_VINC		(ST_TBA + 20)
#define ST_UMASK	(ST_TBA + 24)
#define ST_VMASK	(ST_TBA + 28)
#ifdef UNAI_PIE_A2
/* the rows and lights of pixel pairs (struct gd_pie a2_row), same layout */
#define ST_ROWS		(26 * 16)
#else
#define ST_ROWS		0
#endif

/* CFG bits 7:4: vxrm, the rounding mode of instructions with rm = DYNAMIC */
#define CFG_VXRM	0xf0

/* Registers of the PIE instructions: a0 dst, a2 st, a3 row pointer, a4 and
   a5 scratch, s0 0 and s1 4095 (clamp: x clamped to 4095 >> 7 is x >> 7
   clamped to 31 for x >= 0, so lights may reach 255). The texel loop uses t0 u, t1 v,
   t2 u step, t3 v step, t4 u mask, t5 v mask, t6 texture base, a6 CLUT, a7
   passes drawn. */

/* CLUT color of the next pixel to reg (a3 or a4); leaves on a transparent
   texel. */
.macro texel reg
	srli	a4, t0, 11
	and	a4, a4, t4
	and	a5, t1, t5
#ifdef PCSX_VRAM_STRIDE
	/* texel row in VRAM rows of 1056 halfwords: v + v / 32 */
	srli	s2, a5, 5
	add	a5, a5, s2
#endif
	add	a4, a4, t6
	add	a4, a4, a5
	lbu	a4, 0(a4)
	srli	a5, t0, 8
	andi	a5, a5, 4
	srl	a4, a4, a5
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	\reg, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	beqz	\reg, 9f
.endm

/* Pixels 2j and 2j + 1 to 32-bit lane j of q0 */
.macro pair j
	texel	a3
#ifdef UNAI_PIE_AP
	mv	a4, a3
#else
	texel	a4
#endif
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, \j
.endm

/* One component into q3: field of q0 (shift row first if shift), light
   from memory at a5 (stepped and stored back), times, dither, clamp at 0,
   >> 7 and the left shift row if shift. Independent work sits between
   dependent instructions. Rows: [shift], step +, step -, dither, -7,
   [left shift]. */
.macro component shift
	esp.vld.128.ip	q4, a5, 0
.if \shift
	esp.vld.128.ip	q2, a3, 16
	esp.vsld.16	q3, q0, q2
	esp.vsld.16	q2, q4, q7
	esp.andq	q3, q3, q5
.else
	esp.vsld.16	q2, q4, q7
	esp.andq	q3, q0, q5
.endif
	esp.andq	q2, q2, q6
	esp.vmul.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vadd.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vsub.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vst.128.ip	q4, a5, 16
	esp.vadd.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vsat.s16	q3, q3, s0, s1
	esp.vsld.16	q3, q3, q2
.if \shift
	esp.vld.128.ip	q2, a3, 16
	esp.vsld.16	q3, q3, q2
.endif
.endm

/* Texel of lane n of the partial pass to reg, or 1 (any opaque value; not
   stored) when n >= k. */
.macro texel_k reg, n
#ifdef UNAI_PIE_AP
.if \n & 1
	mv	\reg, a3
	.exitm
.endif
#endif
	lw	a5, 16(sp)
	li	a4, \n
	bltu	a4, a5, 1f
	li	\reg, 1
	j	2f
1:	texel	\reg
2:
.endm

#ifdef UNAI_PIE_A2
/* The 8 lanes of q1 to 16 pixels from base, each lane twice (a4, a5) */
.macro store16 base
	esp.orq	q2, q1, q1
	esp.vzip.16	q1, q2
	esp.movi.32.a	q1, a4, 0
	esp.movi.32.a	q1, a5, 1
	sw	a4, 0(\base)
	esp.movi.32.a	q1, a4, 2
	sw	a5, 4(\base)
	esp.movi.32.a	q1, a5, 3
	sw	a4, 8(\base)
	esp.movi.32.a	q2, a4, 0
	sw	a5, 12(\base)
	esp.movi.32.a	q2, a5, 1
	sw	a4, 16(\base)
	esp.movi.32.a	q2, a4, 2
	sw	a5, 20(\base)
	esp.movi.32.a	q2, a5, 3
	sw	a4, 24(\base)
	sw	a5, 28(\base)
.endm

/* Texel of pixel px of the partial pass to reg, or 1 (opaque, not stored)
   when px >= 16(sp) */
.macro texel_px reg, px
	lw	a5, 16(sp)
	li	a4, \px
	bltu	a4, a5, 1f
	li	\reg, 1
	j	2f
1:	texel	\reg
2:
.endm

/* Rows and lights of pixel pairs from those of each pixel: steps of 16
   pixels, the dither values of even pixels (the three dither rows are the
   same), the mask row, lights of pixels 0, 2, .. 14. Uses a3-a5, q0-q3. */
.macro a2_setup
	mv	a4, a2
	addi	a5, a2, ST_ROWS
	esp.vld.128.ip	q0, a4, 16	/* red up */
	esp.vld.128.ip	q1, a4, 16	/* red down */
	esp.vld.128.ip	q2, a4, 48	/* dither */
	esp.vadd.u16	q0, q0, q0
	esp.vadd.u16	q1, q1, q1
	esp.orq	q3, q2, q2
	esp.vunzip.16	q2, q3
	esp.vst.128.ip	q0, a5, 16
	esp.vst.128.ip	q1, a5, 16
	esp.vst.128.ip	q2, a5, 48
	esp.vld.128.ip	q0, a4, 16	/* green up */
	esp.vld.128.ip	q1, a4, 80	/* green down */
	esp.vadd.u16	q0, q0, q0
	esp.vadd.u16	q1, q1, q1
	esp.vst.128.ip	q0, a5, 16
	esp.vst.128.ip	q1, a5, 16
	esp.vst.128.ip	q2, a5, 64
	esp.vld.128.ip	q0, a4, 16	/* blue up */
	esp.vld.128.ip	q1, a4, 80	/* blue down */
	esp.vadd.u16	q0, q0, q0
	esp.vadd.u16	q1, q1, q1
	esp.vst.128.ip	q0, a5, 16
	esp.vst.128.ip	q1, a5, 16
	esp.vst.128.ip	q2, a5, 64
	esp.vld.128.ip	q0, a4, 64	/* mask */
	esp.vst.128.ip	q0, a5, 64
	/* a4, a5 at the lights: evens of light and light + 8 steps */
	a2_light 0
	a2_light 80
	a2_light 176
.endm

/* One light of a2_setup; up: the byte offset of its up row */
.macro a2_light up
	addi	a3, a2, \up
	esp.vld.128.ip	q0, a4, 16
	esp.vld.128.ip	q1, a3, 16
	esp.vld.128.ip	q2, a3, 0
	esp.vadd.u16	q3, q0, q1
	esp.vsub.u16	q3, q3, q2
	esp.vunzip.16	q0, q3
	esp.vst.128.ip	q0, a5, 16
.endm
#endif

#ifdef UNAI_PIE_BLEND
/* The eight pixels of q1 blended over the eight at a0 where bit 15 of q1
   is set, as gpuBlending<0, false>() | 0x8000 without
   GPU_UNAI_USE_ACCURATE_BLENDING: ((d & 0x7bde) + (s & 0x7bde)) >> 1 (bit
   15 of the sum may come back from the shift; the OR sets it anyway); the
   others stay. Uses a4, a5, q2-q4. */
.macro blend8
	lw	a4, 0(a0)
	esp.movi.32.q	q2, a4, 0
	lw	a4, 4(a0)
	esp.movi.32.q	q2, a4, 1
	lw	a4, 8(a0)
	esp.movi.32.q	q2, a4, 2
	lw	a4, 12(a0)
	esp.movi.32.q	q2, a4, 3
	la	a5, blend_k
	esp.vld.128.ip	q4, a5, 16	/* 0x7bde */
	esp.andq	q3, q1, q4
	esp.andq	q2, q2, q4
	esp.vadd.u16	q3, q3, q2
	esp.vld.128.ip	q4, a5, 16	/* -1 */
	esp.vsld.16	q3, q3, q4
	esp.vld.128.ip	q4, a5, 0	/* 0x8000 */
	esp.orq	q3, q3, q4
	/* lanes with bit 15 of q1: q4 all ones */
	esp.andq	q2, q1, q4
	esp.vcmp.eq.s16	q2, q2, q4
	esp.xorq	q3, q3, q1
	esp.andq	q3, q3, q2
	esp.xorq	q1, q1, q3
.endm
#endif

/* a3: the rows of the lighting */
.macro rows_at
#ifdef UNAI_PIE_A2
	addi	a3, a2, ST_ROWS
#else
	mv	a3, a2
#endif
.endm

/* The lighting of the eight pixels in q0 to q1 (st at a2) */
.macro light8
	rows_at
	addi	a5, a2, ST_ROWS + ST_LIGHTS
	component 0
	esp.orq	q1, q3, q3		/* red */
	component 5
	esp.orq	q1, q1, q3		/* green */
	component 10
	esp.vld.128.ip	q2, a3, 16	/* 0x8000 */
	esp.orq	q1, q1, q3		/* blue */
	esp.andq	q3, q0, q2
	esp.vld.128.ip	q2, a3, 16	/* mask bit */
	esp.orq	q1, q1, q3
	esp.orq	q1, q1, q2
.endm

	UNAI_HOT_TEXT
	.balign 4
	.global unai_poly_4bpp_gd_esp_pie
	.type unai_poly_4bpp_gd_esp_pie, @function
unai_poly_4bpp_gd_esp_pie:
	li	a3, 0
	.global unai_poly_4bpp_gd_esp_pie_k
unai_poly_4bpp_gd_esp_pie_k:
#ifdef UNAI_PIE_PAIRS
	/* pairs where |u step| and |v step| / 2 are at most pcsx_gpu_approx
	   (1/1024 texel per pixel; all ones: everywhere), else the pass of
	   each pixel */
	lui	a4, %hi(pcsx_gpu_approx)
	lw	a4, %lo(pcsx_gpu_approx)(a4)
	addi	a5, a4, 1
	beqz	a5, 1f
	lw	a5, ST_UINC(a2)
	neg	a6, a5
	max	a5, a5, a6
	bltu	a4, a5, 2f
	lw	a5, ST_VINC(a2)
	neg	a6, a5
	max	a5, a5, a6
	srli	a5, a5, 1
	bgeu	a4, a5, 1f
	/* the exact entry, not the pair name defined above */
#undef unai_poly_4bpp_gd_esp_pie_k
2:	tail	unai_poly_4bpp_gd_esp_pie_k
#ifdef UNAI_PIE_AP
#define unai_poly_4bpp_gd_esp_pie_k	unai_poly_4bpp_gd_esp_pie_k_ap
#else
#define unai_poly_4bpp_gd_esp_pie_k	unai_poly_4bpp_gd_esp_pie_k_a2
#endif
1:
#endif
	li	a7, 0
	beqz	a1, 7f
	addi	sp, sp, -48
	sw	s0, 0(sp)
	sw	s1, 4(sp)
	sw	a3, 16(sp)
	sw	s3, 20(sp)
	sw	s4, 24(sp)
	sw	s8, 28(sp)
	sw	s9, 32(sp)
	sw	s10, 36(sp)
	sw	s11, 40(sp)
#ifdef PCSX_VRAM_STRIDE
	sw	s2, 12(sp)
#endif
	esp.movx.r.cfg	a4
	sw	a4, 8(sp)
	andi	a4, a4, ~CFG_VXRM
	esp.movx.w.cfg	a4
	li	s0, 0
	li	s1, 4095
	li	a4, 0
	esp.movx.w.sar	a4
#ifdef UNAI_PIE_A2
	a2_setup
#endif
	addi	a3, a2, ST_CONST
	esp.vld.128.ip	q5, a3, 16	/* 0x1f */
	esp.vld.128.ip	q6, a3, 16	/* 0xff */
	esp.vld.128.ip	q7, a3, 16	/* -8 */
	lw	t6, ST_TBA(a2)
	lw	a6, ST_CBA(a2)
	lw	t0, ST_U(a2)
	lw	t1, ST_V(a2)
	lw	t2, ST_UINC(a2)
	lw	t3, ST_VINC(a2)
#ifdef UNAI_PIE_PAIRS
	slli	t2, t2, 1
	slli	t3, t3, 1
#endif
	lw	t4, ST_UMASK(a2)
	lw	t5, ST_VMASK(a2)
#ifdef UNAI_PIE_A2
	/* passes of 16 pixels: a1 full ones, then one of 16(sp) = 0..15
	   pixels; 44(sp) keeps k */
	lw	a4, 16(sp)
	sw	a4, 44(sp)
	slli	a1, a1, 3
	addi	a5, a4, -3
	li	a3, 5
	bgeu	a5, a3, 3f
	addi	a1, a1, -8
	add	a1, a1, a4
3:	andi	a4, a1, 15
	sw	a4, 16(sp)
	srli	a1, a1, 4
#else
	/* a partial last pass (3 <= k <= 7) is not one of the full passes */
	lw	a4, 16(sp)
	addi	a4, a4, -3
	li	a5, 5
	bgeu	a4, a5, 3f
	addi	a1, a1, -1
#endif
3:	beqz	a1, 4f
	pair	0
	pair	1
	pair	2
	pair	3
	addi	a1, a1, -1
	beqz	a1, 2f
1:	/* this pass's lighting with the next pass's texels (s8-s11; a
	   transparent one leaves s3 zero), then this pass's stores */
	rows_at
	addi	a5, a2, ST_ROWS + ST_LIGHTS
	esp.vld.128.ip	q4, a5, 0
	srli	a4, t0, 11
	esp.vsld.16	q2, q4, q7
	esp.andq	q3, q0, q5
	esp.andq	q2, q2, q6
	esp.vmul.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	and	a4, a4, t4
	esp.vadd.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	and	s4, t1, t5
	esp.vsub.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vst.128.ip	q4, a5, 16
	esp.vadd.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vsat.s16	q3, q3, s0, s1
	esp.vsld.16	q3, q3, q2
	esp.orq	q1, q3, q3
	esp.vld.128.ip	q4, a5, 0
	esp.vld.128.ip	q2, a3, 16
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
	esp.vsld.16	q3, q0, q2
	esp.vsld.16	q2, q4, q7
	esp.andq	q3, q3, q5
	esp.andq	q2, q2, q6
	esp.vmul.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	esp.vadd.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	add	a4, a4, t6
	esp.vsub.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vst.128.ip	q4, a5, 16
	esp.vadd.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vsat.s16	q3, q3, s0, s1
	esp.vsld.16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	add	a4, a4, s4
	esp.vsld.16	q3, q3, q2
	esp.orq	q1, q1, q3
	esp.vld.128.ip	q4, a5, 0
	esp.vld.128.ip	q2, a3, 16
	lbu	a4, 0(a4)
	esp.vsld.16	q3, q0, q2
	esp.vsld.16	q2, q4, q7
	esp.andq	q3, q3, q5
	esp.andq	q2, q2, q6
	esp.vmul.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	srli	s4, t0, 8
	esp.vadd.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	andi	s4, s4, 4
	esp.vsub.u16	q4, q4, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vst.128.ip	q4, a5, 16
	esp.vadd.s16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.vsat.s16	q3, q3, s0, s1
	esp.vsld.16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	srl	a4, a4, s4
	esp.vsld.16	q3, q3, q2
	esp.vld.128.ip	q2, a3, 16
	esp.orq	q1, q1, q3
	esp.andq	q3, q0, q2
	esp.vld.128.ip	q2, a3, 16
	esp.orq	q1, q1, q3
	esp.orq	q1, q1, q2
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	s8, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	mv	s3, s8
#ifdef UNAI_PIE_AP
	slli	a4, s8, 16
	or	s8, s8, a4
#else
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	a4, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, a4
	slli	a4, a4, 16
	or	s8, s8, a4
#endif
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	s9, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, s9
#ifdef UNAI_PIE_AP
	slli	a4, s9, 16
	or	s9, s9, a4
#else
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	a4, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, a4
	slli	a4, a4, 16
	or	s9, s9, a4
#endif
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	s10, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, s10
#ifdef UNAI_PIE_AP
	slli	a4, s10, 16
	or	s10, s10, a4
#else
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	a4, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, a4
	slli	a4, a4, 16
	or	s10, s10, a4
#endif
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	s11, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, s11
#ifdef UNAI_PIE_AP
	slli	a4, s11, 16
	or	s11, s11, a4
#else
	srli	a4, t0, 11
	and	a4, a4, t4
	and	s4, t1, t5
#ifdef PCSX_VRAM_STRIDE
	srli	s2, s4, 5
#endif
#ifdef PCSX_VRAM_STRIDE
	add	s4, s4, s2
#endif
	add	a4, a4, t6
	add	a4, a4, s4
	lbu	a4, 0(a4)
	srli	s4, t0, 8
	andi	s4, s4, 4
	srl	a4, a4, s4
	andi	a4, a4, 15
	sh1add	a4, a4, a6
	lhu	a4, 0(a4)
	add	t0, t0, t2
	add	t1, t1, t3
	minu	s3, s3, a4
	slli	a4, a4, 16
	or	s11, s11, a4
#endif
#ifdef UNAI_PIE_A2
	store16 a0
	esp.movi.32.q	q0, s8, 0
	esp.movi.32.q	q0, s9, 1
	esp.movi.32.q	q0, s10, 2
	esp.movi.32.q	q0, s11, 3
	addi	a0, a0, 32
#else
#ifdef UNAI_PIE_BLEND
	blend8
#endif
	esp.movi.32.a	q1, a4, 0
	esp.movi.32.a	q1, a5, 1
	sw	a4, 0(a0)
	esp.movi.32.a	q1, a4, 2
	sw	a5, 4(a0)
	esp.movi.32.a	q1, a5, 3
	sw	a4, 8(a0)
	esp.movi.32.q	q0, s8, 0
	sw	a5, 12(a0)
	esp.movi.32.q	q0, s9, 1
	esp.movi.32.q	q0, s10, 2
	esp.movi.32.q	q0, s11, 3
	addi	a0, a0, 16
#endif
	addi	a7, a7, 1
	beqz	s3, 9f			/* the next pass is not drawn */
	bne	a7, a1, 1b
2:	/* the last full pass */
	light8
#ifdef UNAI_PIE_A2
	store16 a0
	addi	a7, a7, 1
	addi	a0, a0, 32
4:	/* the partial pass: 16(sp) = 0..15 pixels, texels of those only */
	lw	a4, 16(sp)
	beqz	a4, 10f
	texel	a3
	texel_px	a4, 2
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 0
	texel_px	a3, 4
	texel_px	a4, 6
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 1
	texel_px	a3, 8
	texel_px	a4, 10
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 2
	texel_px	a3, 12
	texel_px	a4, 14
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 3
	light8
	/* the pixels through the spare rows, words then a last halfword */
	addi	a3, a2, ST_ROWS + ST_CONST
	esp.orq	q2, q1, q1
	esp.vzip.16	q1, q2
	esp.vst.128.ip	q1, a3, 16
	esp.vst.128.ip	q2, a3, -16
	lw	a5, 16(sp)
	srli	a4, a5, 1
	beqz	a4, 6f
5:	lw	s4, 0(a3)
	addi	a3, a3, 4
	sw	s4, 0(a0)
	addi	a0, a0, 4
	addi	a4, a4, -1
	bnez	a4, 5b
6:	andi	a4, a5, 1
	beqz	a4, 10f
	lhu	s4, 0(a3)
	sh	s4, 0(a0)
10:	/* pixels drawn: 16 per full pass and the partial ones */
	slli	a7, a7, 4
	lw	a4, 16(sp)
	add	a7, a7, a4
	j	12f
9:	/* transparent texel: this pass stays to the C loop */
	slli	a7, a7, 4
12:	lw	a4, 44(sp)
	bnez	a4, 11f
	srli	a7, a7, 3		/* unai_poly_4bpp_gd_esp_pie(): passes */
#else
#ifdef UNAI_PIE_BLEND
	blend8
#endif
	/* two registers in turn: no store waits for its move */
	esp.movi.32.a	q1, a4, 0
	esp.movi.32.a	q1, a5, 1
	sw	a4, 0(a0)
	esp.movi.32.a	q1, a4, 2
	sw	a5, 4(a0)
	esp.movi.32.a	q1, a5, 3
	sw	a4, 8(a0)
	addi	a7, a7, 1
	sw	a5, 12(a0)
	addi	a0, a0, 16
4:	/* the partial pass: k pixels, stores of those only */
	lw	a4, 16(sp)
	addi	a4, a4, -3
	li	a5, 5
	bgeu	a4, a5, 8f
	texel	a3
#ifdef UNAI_PIE_AP
	mv	a4, a3
#else
	texel	a4
#endif
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 0
	texel	a3
	texel_k	a4, 3
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 1
	texel_k	a3, 4
	texel_k	a4, 5
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 2
	texel_k	a3, 6
	li	a4, 1
	slli	a4, a4, 16
	or	a3, a3, a4
	esp.movi.32.q	q0, a3, 3
	light8
	lw	a5, 16(sp)
	esp.movi.32.a	q1, a4, 0
	sw	a4, 0(a0)
	esp.movi.32.a	q1, a4, 1
	li	a3, 4
	bltu	a5, a3, 5f		/* k = 3: pixel 2 alone */
	sw	a4, 4(a0)
	esp.movi.32.a	q1, a4, 2
	li	a3, 6
	bltu	a5, a3, 6f		/* k = 4, 5 */
	sw	a4, 8(a0)
	beq	a5, a3, 10f		/* k = 6 */
	esp.movi.32.a	q1, a4, 3	/* k = 7: pixel 6 alone */
	sh	a4, 12(a0)
	j	10f
5:	sh	a4, 4(a0)
	j	10f
6:	li	a3, 5
	bne	a5, a3, 10f		/* k = 4 */
	sh	a4, 8(a0)		/* k = 5: pixel 4 alone */
10:	/* pixels drawn: 8 per full pass and k */
	slli	a7, a7, 3
	add	a7, a7, a5
	j	11f
8:
9:	/* transparent texel: this pass stays to the C loop */
	lw	a4, 16(sp)
	beqz	a4, 11f			/* unai_poly_4bpp_gd_esp_pie(): passes */
	slli	a7, a7, 3
#endif
11:	lw	a4, 8(sp)
	esp.movx.w.cfg	a4
	lw	s0, 0(sp)
	lw	s1, 4(sp)
#ifdef PCSX_VRAM_STRIDE
	lw	s2, 12(sp)
#endif
	lw	s3, 20(sp)
	lw	s4, 24(sp)
	lw	s8, 28(sp)
	lw	s9, 32(sp)
	lw	s10, 36(sp)
	lw	s11, 40(sp)
	addi	sp, sp, 48
7:
	mv	a0, a7
	ret
	.size unai_poly_4bpp_gd_esp_pie, . - unai_poly_4bpp_gd_esp_pie

#if !defined(UNAI_PIE_PAIRS) && !defined(UNAI_PIE_BLEND)
/* Eight pixels of the pass into q4 from q0-q3 and q7, with the rows at a4
   (a4 advances past the shift and mask rows) */
.macro gpass
	esp.vld.128.ip	q6, a4, 16	/* -11 */
	esp.vadd.s16	q4, q0, q3
	esp.vadd.s16	q5, q1, q3
	esp.vsld.16	q4, q4, q6
	esp.vld.128.ip	q6, a4, 16	/* 0x1f */
	esp.andq	q4, q4, q6
	esp.vld.128.ip	q6, a4, 16	/* -6 */
	esp.vsld.16	q5, q5, q6
	esp.vld.128.ip	q6, a4, 16	/* 0x3e0 */
	esp.andq	q5, q5, q6
	esp.orq	q4, q4, q5
	esp.vadd.s16	q5, q2, q3
	esp.vld.128.ip	q6, a4, 16	/* -1 */
	esp.vsld.16	q5, q5, q6
	esp.vld.128.ip	q6, a4, 16	/* 0x7c00 */
	esp.andq	q5, q5, q6
	esp.orq	q4, q4, q5
	esp.xorq	q4, q4, q7
.endm

/* void unai_poly_gouraud_d_esp_pie(uint16_t *dst, unsigned groups,
                                    const struct gouraud_pie *st, unsigned rest)
   Untextured Gouraud spans with dithering as unai_poly_gouraud_d() draws
   them: groups passes of eight pixels, then rest (0..7) pixels. dst:
   4-byte aligned; groups > 0. st: 16-byte aligned; see unai_poly.c for
   the rows. Lanes hold r, g and b minus 0x8000, so the saturating adds
   never saturate; each component is shifted to its field and masked, which
   leaves the top bit of the field flipped whether the shift is arithmetic
   or logical, and one XOR undoes the flips and sets the mask bit. Clobbers
   q0-q7; CFG as unai_poly_4bpp_gd_esp_pie(). Calls nothing. */
	.balign 4
	.global unai_poly_gouraud_d_esp_pie
	.type unai_poly_gouraud_d_esp_pie, @function
unai_poly_gouraud_d_esp_pie:
	mv	t0, a3
	esp.movx.r.cfg	a5
	andi	a4, a5, ~CFG_VXRM
	esp.movx.w.cfg	a4
	mv	a3, a2
	mv	a2, a5
	esp.vld.128.ip	q0, a3, 16	/* r */
	esp.vld.128.ip	q1, a3, 16	/* g */
	esp.vld.128.ip	q2, a3, 16	/* b */
	esp.vld.128.ip	q3, a3, 16	/* dither */
	esp.vld.128.ip	q7, a3, 16	/* 0x4210 | mask */
1:
	mv	a4, a3
	gpass
	esp.vld.128.ip	q6, a4, 16	/* r step */
	esp.movi.32.a	q4, a5, 0
	sw	a5, 0(a0)
	esp.vadd.s16	q0, q0, q6
	esp.vld.128.ip	q6, a4, 16	/* g step */
	esp.movi.32.a	q4, a5, 1
	sw	a5, 4(a0)
	esp.vadd.s16	q1, q1, q6
	esp.vld.128.ip	q6, a4, 16	/* b step */
	esp.movi.32.a	q4, a5, 2
	sw	a5, 8(a0)
	esp.vadd.s16	q2, q2, q6
	esp.movi.32.a	q4, a5, 3
	sw	a5, 12(a0)
	addi	a0, a0, 16
	addi	a1, a1, -1
	bnez	a1, 1b
	beqz	t0, 9f
	/* the rest: one more pass, stored up to its last pixel */
	mv	a4, a3
	gpass
	li	t1, 1
	esp.movi.32.a	q4, a5, 0
	beq	t0, t1, 8f
	sw	a5, 0(a0)
	addi	a0, a0, 4
	li	t1, 3
	esp.movi.32.a	q4, a5, 1
	bltu	t0, t1, 9f
	beq	t0, t1, 8f
	sw	a5, 0(a0)
	addi	a0, a0, 4
	li	t1, 5
	esp.movi.32.a	q4, a5, 2
	bltu	t0, t1, 9f
	beq	t0, t1, 8f
	sw	a5, 0(a0)
	addi	a0, a0, 4
	li	t1, 7
	esp.movi.32.a	q4, a5, 3
	bltu	t0, t1, 9f
8:	sh	a5, 0(a0)
9:	esp.movx.w.cfg	a2
	ret
	.size unai_poly_gouraud_d_esp_pie, . - unai_poly_gouraud_d_esp_pie
#endif

#ifdef UNAI_PIE_BLEND
	.section .rodata.unai_poly_blend_k, "a", @progbits
	.balign 16
/* blend8 rows: 0x7bde, -1, 0x8000 */
blend_k:
	.rept 8
	.half	0x7bde
	.endr
	.rept 8
	.half	-1
	.endr
	.rept 8
	.half	0x8000
	.endr
#endif
