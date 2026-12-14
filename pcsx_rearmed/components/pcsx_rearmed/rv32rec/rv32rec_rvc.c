/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* RV32C + Zcb: rv32rec_rvc_compress() for the generator, rv32rec_rvc_expand() for it and the
   host simulators. */

#include <stdint.h>

#include "rv32rec_rvc.h"

static uint32_t bits(uint32_t v, unsigned hi, unsigned lo)
{
	return v >> lo & ((1u << (hi - lo + 1)) - 1);
}

static uint32_t r_type(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op)
{
	return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}

static uint32_t i_type(int32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op)
{
	return (uint32_t)(imm & 0xfff) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}

static uint32_t s_type(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t op)
{
	uint32_t i = (uint32_t)imm & 0xfff;

	return (i >> 5) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | (i & 31) << 7 | op;
}

static uint32_t b_type(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3)
{
	uint32_t i = (uint32_t)imm & 0x1fff;

	return (i >> 12 & 1) << 31 | (i >> 5 & 63) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12
		| (i >> 1 & 15) << 8 | (i >> 11 & 1) << 7 | 0x63;
}

static uint32_t j_type(int32_t imm, uint32_t rd)
{
	uint32_t i = (uint32_t)imm & 0x1fffff;

	return (i >> 20 & 1) << 31 | (i >> 1 & 0x3ff) << 21 | (i >> 11 & 1) << 20
		| (i >> 12 & 0xff) << 12 | rd << 7 | 0x6f;
}

static int32_t sext(uint32_t v, unsigned n)
{
	uint32_t m = 1u << (n - 1);

	return (int32_t)((v ^ m) - m);
}

uint32_t rv32rec_rvc_expand(uint16_t c)
{
	uint32_t q = c & 3, f3 = bits(c, 15, 13);
	uint32_t rdp = 8 + bits(c, 4, 2), rs1p = 8 + bits(c, 9, 7);	/* x8-x15 */
	uint32_t rd = bits(c, 11, 7), rs2 = bits(c, 6, 2);
	int32_t imm;

	switch (q << 3 | f3) {
	case 0 << 3 | 0:	/* c.addi4spn */
		imm = bits(c, 10, 7) << 6 | bits(c, 12, 11) << 4 | bits(c, 5, 5) << 3 | bits(c, 6, 6) << 2;
		return imm ? i_type(imm, 2, 0, rdp, 0x13) : 0;
	case 0 << 3 | 2:	/* c.lw */
		imm = bits(c, 5, 5) << 6 | bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2;
		return i_type(imm, rs1p, 2, rdp, 0x03);
	case 0 << 3 | 3:	/* c.flw */
		imm = bits(c, 5, 5) << 6 | bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2;
		return i_type(imm, rs1p, 2, rdp, 0x07);
	case 0 << 3 | 4:	/* Zcb loads and stores */
		switch (bits(c, 12, 10)) {
		case 0:	/* c.lbu */
			return i_type(bits(c, 5, 5) << 1 | bits(c, 6, 6), rs1p, 4, rdp, 0x03);
		case 1:	/* c.lhu, c.lh */
			return i_type(bits(c, 5, 5) << 1, rs1p, bits(c, 6, 6) ? 1 : 5, rdp, 0x03);
		case 2:	/* c.sb */
			return s_type(bits(c, 5, 5) << 1 | bits(c, 6, 6), rdp, rs1p, 0, 0x23);
		case 3:	/* c.sh */
			return bits(c, 6, 6) ? 0 : s_type(bits(c, 5, 5) << 1, rdp, rs1p, 1, 0x23);
		}
		return 0;
	case 0 << 3 | 6:	/* c.sw */
		imm = bits(c, 5, 5) << 6 | bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2;
		return s_type(imm, rdp, rs1p, 2, 0x23);
	case 0 << 3 | 7:	/* c.fsw */
		imm = bits(c, 5, 5) << 6 | bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2;
		return s_type(imm, rdp, rs1p, 2, 0x27);
	case 1 << 3 | 0:	/* c.addi, c.nop */
		return i_type(sext(bits(c, 12, 12) << 5 | rs2, 6), rd, 0, rd, 0x13);
	case 1 << 3 | 1:	/* c.jal (RV32) */
	case 1 << 3 | 5:	/* c.j */
		imm = bits(c, 12, 12) << 11 | bits(c, 8, 8) << 10 | bits(c, 10, 9) << 8 | bits(c, 6, 6) << 7
			| bits(c, 7, 7) << 6 | bits(c, 2, 2) << 5 | bits(c, 11, 11) << 4 | bits(c, 5, 3) << 1;
		return j_type(sext(imm, 12), f3 == 1 ? 1 : 0);
	case 1 << 3 | 2:	/* c.li */
		return i_type(sext(bits(c, 12, 12) << 5 | rs2, 6), 0, 0, rd, 0x13);
	case 1 << 3 | 3:
		if (rd == 2) {	/* c.addi16sp */
			imm = bits(c, 12, 12) << 9 | bits(c, 4, 3) << 7 | bits(c, 5, 5) << 6 | bits(c, 2, 2) << 5
				| bits(c, 6, 6) << 4;
			return imm ? i_type(sext(imm, 10), 2, 0, 2, 0x13) : 0;
		}
		/* c.lui */
		imm = sext(bits(c, 12, 12) << 5 | rs2, 6);
		return imm ? (uint32_t)imm << 12 | rd << 7 | 0x37 : 0;
	case 1 << 3 | 4:
		switch (bits(c, 11, 10)) {
		case 0:	/* c.srli */
			return bits(c, 12, 12) ? 0 : i_type(rs2, rs1p, 5, rs1p, 0x13);
		case 1:	/* c.srai */
			return bits(c, 12, 12) ? 0 : i_type(0x400 | rs2, rs1p, 5, rs1p, 0x13);
		case 2:	/* c.andi */
			return i_type(sext(bits(c, 12, 12) << 5 | rs2, 6), rs1p, 7, rs1p, 0x13);
		}
		if (!bits(c, 12, 12)) {
			switch (bits(c, 6, 5)) {
			case 0: return r_type(0x20, rdp, rs1p, 0, rs1p, 0x33);	/* c.sub */
			case 1: return r_type(0, rdp, rs1p, 4, rs1p, 0x33);	/* c.xor */
			case 2: return r_type(0, rdp, rs1p, 6, rs1p, 0x33);	/* c.or */
			case 3: return r_type(0, rdp, rs1p, 7, rs1p, 0x33);	/* c.and */
			}
		}
		switch (bits(c, 6, 5)) {
		case 2:	/* c.mul (Zcb) */
			return r_type(1, rdp, rs1p, 0, rs1p, 0x33);
		case 3:	/* Zcb unary forms */
			switch (bits(c, 4, 2)) {
			case 0: return i_type(255, rs1p, 7, rs1p, 0x13);	/* c.zext.b */
			case 1: return r_type(0x30, 4, rs1p, 1, rs1p, 0x13);	/* c.sext.b */
			case 2: return r_type(0x04, 0, rs1p, 4, rs1p, 0x33);	/* c.zext.h (pack, RV32) */
			case 3: return r_type(0x30, 5, rs1p, 1, rs1p, 0x13);	/* c.sext.h */
			case 5: return i_type(-1, rs1p, 4, rs1p, 0x13);	/* c.not */
			}
		}
		return 0;
	case 1 << 3 | 6:	/* c.beqz */
	case 1 << 3 | 7:	/* c.bnez */
		imm = bits(c, 12, 12) << 8 | bits(c, 6, 5) << 6 | bits(c, 2, 2) << 5 | bits(c, 11, 10) << 3
			| bits(c, 4, 3) << 1;
		return b_type(sext(imm, 9), 0, rs1p, f3 == 6 ? 0 : 1);
	case 2 << 3 | 0:	/* c.slli */
		return bits(c, 12, 12) ? 0 : i_type(rs2, rd, 1, rd, 0x13);
	case 2 << 3 | 2:	/* c.lwsp */
		imm = bits(c, 3, 2) << 6 | bits(c, 12, 12) << 5 | bits(c, 6, 4) << 2;
		return rd ? i_type(imm, 2, 2, rd, 0x03) : 0;
	case 2 << 3 | 3:	/* c.flwsp */
		imm = bits(c, 3, 2) << 6 | bits(c, 12, 12) << 5 | bits(c, 6, 4) << 2;
		return i_type(imm, 2, 2, rd, 0x07);
	case 2 << 3 | 4:
		if (!bits(c, 12, 12)) {
			if (!rs2)	/* c.jr */
				return rd ? i_type(0, rd, 0, 0, 0x67) : 0;
			return r_type(0, rs2, 0, 0, rd, 0x33);	/* c.mv */
		}
		if (!rs2 && !rd)	/* c.ebreak */
			return 0x00100073;
		if (!rs2)	/* c.jalr */
			return i_type(0, rd, 0, 1, 0x67);
		return r_type(0, rs2, rd, 0, rd, 0x33);	/* c.add */
	case 2 << 3 | 6:	/* c.swsp */
		imm = bits(c, 8, 7) << 6 | bits(c, 12, 9) << 2;
		return s_type(imm, rs2, 2, 2, 0x23);
	case 2 << 3 | 7:	/* c.fswsp */
		imm = bits(c, 8, 7) << 6 | bits(c, 12, 9) << 2;
		return s_type(imm, rs2, 2, 2, 0x27);
	}
	return 0;
}

uint16_t rv32rec_rvc_compress(uint32_t w)
{
	return rv32rec_rvc_compress_op(w, w & 127);
}
