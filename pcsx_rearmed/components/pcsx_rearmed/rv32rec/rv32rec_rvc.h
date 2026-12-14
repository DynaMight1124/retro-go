/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef RV32REC_RVC_H
#define RV32REC_RVC_H

#include <stdint.h>

/* The 32-bit instruction a 16-bit RVC (C, Zcb) one stands for, or 0 for a reserved or
   unhandled encoding. */
uint32_t rv32rec_rvc_expand(uint16_t c);

/* The 16-bit form of a 32-bit instruction, or 0. Integer forms only. */
uint16_t rv32rec_rvc_compress(uint32_t w);

/* Zero when rv32rec_rvc_compress(w) is 0 for certain, for w other than a
   branch, jump or JALR: a test on the register fields that folds for
   constant words. */
static inline __attribute__((always_inline)) int rv32rec_rvc_maybe(uint32_t w)
{
	uint32_t rd = w >> 7 & 31, f3 = w >> 12 & 7, rs1 = w >> 15 & 31, rs2 = w >> 20 & 31;

	switch (w & 0x7f) {
	case 0x13:
		if (!f3)
			return !rs1 || rd == rs1 || rs1 == 2;
		return (f3 == 1 || f3 == 4 || f3 == 5 || f3 == 7) && rd == rs1;
	case 0x33:
		return !rs1 || rd == rs1;
	case 0x37:
		return (uint32_t)(((int32_t)w >> 12) + 32) < 64;
	case 0x03:
		return rs1 == 2 || (rd - 8 < 8 && rs1 - 8 < 8);
	case 0x23:
		return rs1 == 2 || (rs2 - 8 < 8 && rs1 - 8 < 8);
	case 0x73:
		return w == 0x00100073;
	}
	return 0;
}

static inline int rv32rec_rvc_prime(uint32_t r)
{
	return r >= 8 && r < 16;
}

/* rv32rec_rvc_compress() for w with opcode op; the switch folds for a
   constant op. Where two forms exist, the one rv32rec_rvc_expand() maps
   back to w is chosen. */
static inline __attribute__((always_inline)) uint16_t rv32rec_rvc_compress_op(uint32_t w, uint32_t op)
{
	uint32_t rd = w >> 7 & 31, f3 = w >> 12 & 7, rs1 = w >> 15 & 31;
	uint32_t rs2 = w >> 20 & 31, f7 = w >> 25;
	int32_t i = (int32_t)w >> 20;
	uint16_t c = 0;

	switch (op) {
	case 0x13:
		if (f3 == 0) {
			if (rd == 0 && rs1 == 0 && i == 0)
				c = 0x0001;	/* c.nop */
			else if (rd && rs1 == 0 && i >= -32 && i < 32)	/* c.li */
				c = (uint16_t)(2u << 13 | (i >> 5 & 1) << 12 | rd << 7 | (i & 31) << 2 | 1);
			else if (rd && rd == rs1 && i && i >= -32 && i < 32)	/* c.addi */
				c = (uint16_t)((i >> 5 & 1) << 12 | rd << 7 | (i & 31) << 2 | 1);
			else if (rd == 2 && rs1 == 2 && i && !(i & 15) && i >= -512 && i < 512)	/* c.addi16sp */
				c = (uint16_t)(3u << 13 | (i >> 9 & 1) << 12 | 2 << 7 | (i >> 4 & 1) << 6
					| (i >> 6 & 1) << 5 | (i >> 7 & 3) << 3 | (i >> 5 & 1) << 2 | 1);
			else if (rv32rec_rvc_prime(rd) && rs1 == 2 && i > 0 && !(i & 3) && i < 1024)	/* c.addi4spn */
				c = (uint16_t)((i >> 4 & 3) << 11 | (i >> 6 & 15) << 7 | (i >> 2 & 1) << 6
					| (i >> 3 & 1) << 5 | (rd - 8) << 2);
		} else if (f3 == 1 && f7 == 0 && rd && rd == rs1 && rs2)	/* c.slli */
			c = (uint16_t)(rd << 7 | rs2 << 2 | 2);
		else if (f3 == 1 && f7 == 0x30 && rv32rec_rvc_prime(rd) && rd == rs1 && (rs2 == 4 || rs2 == 5))	/* c.sext.b/h */
			c = (uint16_t)(0x9c61 | (rd - 8) << 7 | (rs2 == 4 ? 1 : 3) << 2);
		else if (f3 == 5 && (f7 == 0 || f7 == 0x20) && rv32rec_rvc_prime(rd) && rd == rs1 && rs2)	/* c.srli/srai */
			c = (uint16_t)(4u << 13 | (f7 ? 1 : 0) << 10 | (rd - 8) << 7 | rs2 << 2 | 1);
		else if (f3 == 7 && rv32rec_rvc_prime(rd) && rd == rs1) {
			if (i == 255)	/* c.zext.b */
				c = (uint16_t)(0x9c61 | (rd - 8) << 7);
			else if (i >= -32 && i < 32)	/* c.andi */
				c = (uint16_t)(4u << 13 | (i >> 5 & 1) << 12 | 2 << 10 | (rd - 8) << 7 | (i & 31) << 2 | 1);
		} else if (f3 == 4 && i == -1 && rv32rec_rvc_prime(rd) && rd == rs1)	/* c.not */
			c = (uint16_t)(0x9c61 | (rd - 8) << 7 | 5 << 2);
		break;
	case 0x33:
		if (f3 == 0 && f7 == 0 && rd && rs2) {
			if (rs1 == 0)	/* c.mv */
				c = (uint16_t)(4u << 13 | rd << 7 | rs2 << 2 | 2);
			else if (rd == rs1)	/* c.add */
				c = (uint16_t)(4u << 13 | 1 << 12 | rd << 7 | rs2 << 2 | 2);
			else if (rd == rs2 && rs1)	/* c.add with the operands swapped */
				c = 0;
		}
		if (!c && rv32rec_rvc_prime(rd) && rd == rs1 && rv32rec_rvc_prime(rs2)) {
			uint32_t f = 0, ok = 1;

			if (f7 == 0x20 && f3 == 0) f = 0;
			else if (f7 == 0 && f3 == 4) f = 1;
			else if (f7 == 0 && f3 == 6) f = 2;
			else if (f7 == 0 && f3 == 7) f = 3;
			else if (f7 == 1 && f3 == 0) f = 6;	/* c.mul */
			else ok = 0;
			if (ok)
				c = (uint16_t)(0x8c01 | (f >= 4 ? 1 : 0) << 12 | (rd - 8) << 7 | (f & 3) << 5 | (rs2 - 8) << 2);
		}
		if (!c && f7 == 4 && f3 == 4 && rs2 == 0 && rv32rec_rvc_prime(rd) && rd == rs1)	/* c.zext.h */
			c = (uint16_t)(0x9c61 | (rd - 8) << 7 | 2 << 2);
		break;
	case 0x37:
		if (rd && rd != 2) {
			int32_t u = (int32_t)w >> 12;

			if (u && u >= -32 && u < 32)
				c = (uint16_t)(3u << 13 | (u >> 5 & 1) << 12 | rd << 7 | (u & 31) << 2 | 1);
		}
		break;
	case 0x03:
		if (f3 == 2 && rs1 == 2 && rd && i >= 0 && i < 256 && !(i & 3))	/* c.lwsp */
			c = (uint16_t)(2u << 13 | (i >> 5 & 1) << 12 | rd << 7 | (i >> 2 & 7) << 4 | (i >> 6 & 3) << 2 | 2);
		else if (f3 == 2 && rv32rec_rvc_prime(rd) && rv32rec_rvc_prime(rs1) && i >= 0 && i < 128 && !(i & 3))	/* c.lw */
			c = (uint16_t)(2u << 13 | (i >> 3 & 7) << 10 | (rs1 - 8) << 7 | (i >> 2 & 1) << 6
				| (i >> 6 & 1) << 5 | (rd - 8) << 2);
		else if (f3 == 4 && rv32rec_rvc_prime(rd) && rv32rec_rvc_prime(rs1) && i >= 0 && i < 4)	/* c.lbu */
			c = (uint16_t)(4u << 13 | (rs1 - 8) << 7 | (i & 1) << 6 | (i >> 1 & 1) << 5 | (rd - 8) << 2);
		else if ((f3 == 5 || f3 == 1) && rv32rec_rvc_prime(rd) && rv32rec_rvc_prime(rs1) && (i == 0 || i == 2))	/* c.lhu/c.lh */
			c = (uint16_t)(4u << 13 | 1 << 10 | (rs1 - 8) << 7 | (f3 == 1) << 6 | (i >> 1) << 5 | (rd - 8) << 2);
		break;
	case 0x23: {
		int32_t s = (int32_t)(w >> 25 << 5 | (w >> 7 & 31));

		s = (int32_t)((uint32_t)s << 20) >> 20;
		if (f3 == 2 && rs1 == 2 && s >= 0 && s < 256 && !(s & 3))	/* c.swsp */
			c = (uint16_t)(6u << 13 | (s >> 2 & 15) << 9 | (s >> 6 & 3) << 7 | rs2 << 2 | 2);
		else if (f3 == 2 && rv32rec_rvc_prime(rs2) && rv32rec_rvc_prime(rs1) && s >= 0 && s < 128 && !(s & 3))	/* c.sw */
			c = (uint16_t)(6u << 13 | (s >> 3 & 7) << 10 | (rs1 - 8) << 7 | (s >> 2 & 1) << 6
				| (s >> 6 & 1) << 5 | (rs2 - 8) << 2);
		else if (f3 == 0 && rv32rec_rvc_prime(rs2) && rv32rec_rvc_prime(rs1) && s >= 0 && s < 4)	/* c.sb */
			c = (uint16_t)(4u << 13 | 2 << 10 | (rs1 - 8) << 7 | (s & 1) << 6 | (s >> 1 & 1) << 5 | (rs2 - 8) << 2);
		else if (f3 == 1 && rv32rec_rvc_prime(rs2) && rv32rec_rvc_prime(rs1) && (s == 0 || s == 2))	/* c.sh */
			c = (uint16_t)(4u << 13 | 3 << 10 | (rs1 - 8) << 7 | (s >> 1) << 5 | (rs2 - 8) << 2);
		break;
	}
	case 0x63:
		if ((f3 == 0 || f3 == 1) && rs2 == 0 && rv32rec_rvc_prime(rs1)) {
			int32_t o = (int32_t)((w >> 31 << 12) | (w >> 7 & 1) << 11 | (w >> 25 & 63) << 5 | (w >> 8 & 15) << 1);

			o = (int32_t)((uint32_t)o << 19) >> 19;
			if (o >= -256 && o < 256)
				c = (uint16_t)((f3 ? 7u : 6u) << 13 | (o >> 8 & 1) << 12 | (o >> 3 & 3) << 10 | (rs1 - 8) << 7
					| (o >> 6 & 3) << 5 | (o >> 1 & 3) << 3 | (o >> 5 & 1) << 2 | 1);
		}
		break;
	case 0x6f:
		if (rd == 0 || rd == 1) {
			int32_t o = (int32_t)((w >> 31 << 20) | (w >> 12 & 0xff) << 12 | (w >> 20 & 1) << 11 | (w >> 21 & 0x3ff) << 1);

			o = (int32_t)((uint32_t)o << 11) >> 11;
			if (o >= -2048 && o < 2048)
				c = (uint16_t)((rd ? 1u : 5u) << 13 | (o >> 11 & 1) << 12 | (o >> 4 & 1) << 11 | (o >> 8 & 3) << 9
					| (o >> 10 & 1) << 8 | (o >> 6 & 1) << 7 | (o >> 7 & 1) << 6 | (o >> 1 & 7) << 3
					| (o >> 5 & 1) << 2 | 1);
		}
		break;
	case 0x67:
		if (f3 == 0 && i == 0 && rs1 && (rd == 0 || rd == 1))	/* c.jr / c.jalr */
			c = (uint16_t)(4u << 13 | rd << 12 | rs1 << 7 | 2);
		break;
	case 0x73:
		if (w == 0x00100073)
			c = 0x9002;	/* c.ebreak */
		break;
	}
	/* Keep the original RV32C encodings only. */
	if ((c & 0xe003) == 0x8000 || (c & 0xfc03) == 0x9c01)
		return 0;
	return c;
}

#endif
