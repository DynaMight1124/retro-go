/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* BGR555 to RGB565 with ESP PIE (RISC-V XespV), eight pixels per 128-bit
   register.
   ESP.VSLD.16 saturates left shifts, so red is masked and shifted in
   32-bit lanes by SAR instead. CFG is per core and not saved per task: the
   rounding mode is cleared (FLOOR) for the right shift, and the
   configuration read at entry is written back from a4. */

/* CFG bits 7:4: vxrm, the rounding mode of instructions with rm = DYNAMIC */
#define CFG_VXRM	0xf0

	.section .rodata.bgr555_to_rgb565_esp_pie, "a"
	.balign 16
consts:
	.rept 8
	.hword -10		/* ESP.VSLD.16 shift right 10 */
	.endr
	.rept 8
	.hword 0x001f
	.endr
	.rept 8
	.hword 0x03e0
	.endr
	.rept 8
	.hword -4
	.endr
	.rept 8
	.hword 0x0020
	.endr

/* void bgr555_to_rgb565_esp_pie(void *dst, const void *src, int pixels)
   dst and src are 16-byte aligned; pixels is a positive multiple of 8. */
	.text
	.balign 4
	.global bgr555_to_rgb565_esp_pie
	.type bgr555_to_rgb565_esp_pie, @function
bgr555_to_rgb565_esp_pie:
	esp.movx.r.cfg	a4
	andi	a5, a4, ~CFG_VXRM
	esp.movx.w.cfg	a5
	la	a3, consts
	esp.vld.128.ip	q5, a3, 16
	esp.vld.128.ip	q6, a3, 16
	esp.vld.128.ip	q7, a3, 16
	esp.vld.128.ip	q4, a3, 16
	esp.vld.128.ip	q3, a3, 16
	li	a3, 11
	esp.movx.w.sar	a3
1:
	esp.vld.128.ip	q0, a1, 16
	esp.andq	q1, q0, q6
	esp.vsld.16	q2, q0, q5
	esp.vsl.32	q1, q1
	esp.andq	q0, q0, q7
	esp.andq	q2, q2, q6
	esp.orq	q1, q1, q2
	/* Replicate green bit 9 into bit 5, matching Retro-Go's scalar path. */
	esp.vsld.16	q2, q0, q4
	esp.vadd.u16	q0, q0, q0
	esp.andq	q2, q2, q3
	esp.orq	q1, q1, q2
	esp.orq	q0, q0, q1
	addi	a2, a2, -8
	esp.vst.128.ip	q0, a0, 16
	bnez	a2, 1b
	esp.movx.w.cfg	a4
	ret
	.size bgr555_to_rgb565_esp_pie, . - bgr555_to_rgb565_esp_pie
