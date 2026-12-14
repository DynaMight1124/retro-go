/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* R3000A instruction table for the RV32 recompiler. Operands and
   properties follow the interpreter's opcode tables; kind and
   legacy_uses keep the generator's current decisions. */

#include <string.h>

#include "rv32rec_decode.h"

static uint64_t gpr(unsigned r)
{
	return r ? 1ull << r : 0;
}

/* The kind that the generator gives code. */
static unsigned legacy_kind(uint32_t code)
{
	unsigned op = code >> 26, f = code & 0x3f, rs = code >> 21 & 31, rt = code >> 16 & 31;

	switch (op) {
	case 0x00:
		switch (f) {
		case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
		case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
		case 0x26: case 0x27: case 0x2a: case 0x2b:
			return RV32_K_NATIVE;
		case 0x10: case 0x11: case 0x12: case 0x13:	/* MFHI-MTLO */
		case 0x18: case 0x19: case 0x1a: case 0x1b:	/* MULT-DIVU */
			return RV32_K_OTHER;
		}
		return RV32_K_END;
	case 0x08: case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d:
	case 0x0e: case 0x0f:
		return RV32_K_NATIVE;
	case 0x12:	/* COP2 */
		return (rs == 0 || rs == 2) && rt ? RV32_K_LOAD : RV32_K_OTHER;
	case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
	case 0x26:
		return rt ? RV32_K_LOAD : RV32_K_OTHER;
	case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2e: case 0x3a:
		return RV32_K_STORE;
	case 0x32:	/* LWC2 */
		return RV32_K_OTHER;
	}
	return RV32_K_END;
}

/* The registers that the generator treats as used: all three register
   fields, the link register of JAL and of REGIMM codes with bit 20, and
   every register for SYSCALL, BREAK, COP0 and HLE ops. */
static uint32_t legacy_uses(uint32_t code)
{
	unsigned op = code >> 26;
	uint32_t m = 1u << (code >> 21 & 31) | 1u << (code >> 16 & 31)
		| 1u << (code >> 11 & 31);

	switch (op) {
	case 0x00:
		if ((code & 0x3e) == 0x0c)
			m = ~0u;
		break;
	case 0x01:
		if (code >> 20 & 1)
			m |= 1u << 31;
		break;
	case 0x03:
		m |= 1u << 31;
		break;
	case 0x10: case 0x3b:
		m = ~0u;
		break;
	}
	return m;
}

static void special(uint32_t code, struct rv32_op *o)
{
	uint64_t rs = gpr(code >> 21 & 31), rt = gpr(code >> 16 & 31);
	uint64_t rd = gpr(code >> 11 & 31);

	switch (code & 0x3f) {
	case 0x00: case 0x02: case 0x03:	/* SLL, SRL, SRA */
		o->reads = rt;
		o->writes = rd;
		break;
	case 0x04: case 0x06: case 0x07:	/* SLLV, SRLV, SRAV */
		o->reads = rs | rt;
		o->writes = rd;
		break;
	case 0x08:	/* JR; the jump test runs while BIOS calls are hooked */
		o->reads = rs;
		o->effect = RV32_E_BRANCH | RV32_E_JTEST;
		break;
	case 0x09:	/* JALR; flushes even when rd is r0 */
		o->reads = rs;
		o->writes = rd;
		o->effect = RV32_E_BRANCH | RV32_E_DFLUSH;
		if (rd)
			o->effect |= RV32_E_LINK;
		break;
	case 0x0c: case 0x0d:	/* SYSCALL, BREAK */
		o->effect = RV32_E_EXC;
		break;
	case 0x10:	/* MFHI */
		o->reads = RV32_HI;
		o->writes = rd;
		o->effect = RV32_E_MULDIV;
		break;
	case 0x11:	/* MTHI */
		o->reads = rs;
		o->writes = RV32_HI;
		break;
	case 0x12:	/* MFLO */
		o->reads = RV32_LO;
		o->writes = rd;
		o->effect = RV32_E_MULDIV;
		break;
	case 0x13:	/* MTLO */
		o->reads = rs;
		o->writes = RV32_LO;
		break;
	case 0x18: case 0x19: case 0x1a: case 0x1b:	/* MULT-DIVU */
		o->reads = rs | rt;
		o->writes = RV32_HI | RV32_LO;
		o->effect = RV32_E_MULDIV;
		break;
	case 0x20: case 0x22:	/* ADD, SUB */
		o->reads = rs | rt;
		o->writes = rd;
		o->effect = RV32_E_TRAP;
		break;
	case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
	case 0x2a: case 0x2b:
		o->reads = rs | rt;
		o->writes = rd;
		break;
	default:
		o->effect = RV32_E_RESERVED;
		break;
	}
}

/* LWCx and SWCx check the word address in every mode */
static void check(uint32_t code, struct rv32_op *o)
{
	o->reads = gpr(code >> 21 & 31);
	o->effect = RV32_E_CHECK | RV32_E_MAYEXC;
	o->width = 4;
}

static void cop0(uint32_t code, struct rv32_op *o)
{
	unsigned rs = code >> 21 & 31, rd = code >> 11 & 31;
	uint64_t rt = gpr(code >> 16 & 31);

	if (rs & 0x10) {
		switch (code & 0x1f) {
		case 0x10:	/* RFE */
			o->effect = RV32_E_COP0 | RV32_E_MAYEXC;
			break;
		case 0x01: case 0x02: case 0x06: case 0x08:
			o->effect = RV32_E_RESERVED;
			break;
		default:
			o->effect = RV32_E_UNHANDLED;
			break;
		}
		return;
	}
	switch (rs) {
	case 0x00:	/* MFC0; reserved registers raise, then the load runs */
		o->writes = rt;
		o->effect = RV32_E_COP0 | RV32_E_DELAY;
		if (0x00000417u >> rd & 1)
			o->effect |= RV32_E_RESERVED;
		break;
	case 0x04:	/* MTC0 */
		o->reads = rt;
		o->effect = RV32_E_COP0;
		if (rd == 12)	/* SR */
			o->effect |= RV32_E_MAYEXC | RV32_E_STEP | RV32_E_MAP
				| RV32_E_SETCU;
		else if (rd == 13)	/* Cause */
			o->effect |= RV32_E_MAYEXC;
		else if (0x00000aa8u >> rd & 1)	/* BPC, BDA, DCIC, BDAM, BPCM */
			o->effect |= RV32_E_DEBUG;
		break;
	case 0x02: case 0x06:	/* CFC0, CTC0 */
		o->effect = RV32_E_RESERVED;
		break;
	default:
		o->effect = RV32_E_UNHANDLED;
		break;
	}
}

static void cop2(uint32_t code, struct rv32_op *o)
{
	unsigned rs = code >> 21 & 31;
	uint64_t rt = gpr(code >> 16 & 31);

	/* the stall check runs for every COP2 code */
	o->effect = RV32_E_CU | RV32_E_COP2;
	if (rs & 0x10)	/* GTE command */
		return;
	switch (rs) {
	case 0x00: case 0x02:	/* MFC2, CFC2 */
		o->writes = rt;
		o->effect |= RV32_E_DELAY;
		break;
	case 0x04: case 0x06:	/* MTC2, CTC2 */
		o->reads = rt;
		break;
	default:
		o->effect |= RV32_E_UNHANDLED;
		break;
	}
}

void rv32rec_decode(uint32_t code, struct rv32_op *o)
{
	unsigned op = code >> 26, rtn = code >> 16 & 31;
	uint64_t rs = gpr(code >> 21 & 31), rt = gpr(rtn);

	memset(o, 0, sizeof(*o));
	o->kind = legacy_kind(code);
	o->legacy_uses = legacy_uses(code);
	switch (op) {
	case 0x00:
		special(code, o);
		break;
	case 0x01:	/* BLTZ, BGEZ; only rt 0x10 and 0x11 link */
		o->reads = rs;
		o->effect = RV32_E_BRANCH;
		if (rtn == 0x10 || rtn == 0x11) {
			o->writes = gpr(31);
			o->effect |= RV32_E_LINK | RV32_E_DFLUSH;
		}
		break;
	case 0x02:	/* J */
		o->effect = RV32_E_BRANCH;
		break;
	case 0x03:	/* JAL */
		o->writes = gpr(31);
		o->effect = RV32_E_BRANCH | RV32_E_LINK | RV32_E_DFLUSH;
		break;
	case 0x04: case 0x05:	/* BEQ, BNE */
		o->reads = rs | rt;
		o->effect = RV32_E_BRANCH;
		break;
	case 0x06: case 0x07:	/* BLEZ, BGTZ */
		o->reads = rs;
		o->effect = RV32_E_BRANCH;
		break;
	case 0x08:	/* ADDI */
		o->reads = rs;
		o->writes = rt;
		o->effect = RV32_E_TRAP;
		break;
	case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e:
		o->reads = rs;
		o->writes = rt;
		break;
	case 0x0f:	/* LUI */
		o->writes = rt;
		break;
	case 0x10:
		cop0(code, o);
		break;
	case 0x11: case 0x13:	/* COP1, COP3 */
		o->effect = RV32_E_CU | RV32_E_UNHANDLED;
		break;
	case 0x12:
		cop2(code, o);
		break;
	case 0x20: case 0x24:	/* LB, LBU */
	case 0x21: case 0x25:	/* LH, LHU */
	case 0x23:	/* LW */
		o->reads = rs;
		o->writes = rt;
		o->effect = RV32_E_LOAD | RV32_E_DELAY | RV32_E_PRECISE;
		o->width = op == 0x23 ? 4 : (op & 1) ? 2 : 1;
		break;
	case 0x22: case 0x26:	/* LWL, LWR merge into rt */
		o->reads = rs | rt;
		o->writes = rt;
		o->effect = RV32_E_LOAD | RV32_E_DELAY | RV32_E_PARTIAL
			| RV32_E_PRECISE;
		o->width = 4;
		break;
	case 0x28: case 0x29: case 0x2b:	/* SB, SH, SW */
		o->reads = rs | rt;
		o->effect = RV32_E_STORE | RV32_E_PRECISE;
		o->width = op == 0x2b ? 4 : op == 0x29 ? 2 : 1;
		break;
	case 0x2a: case 0x2e:	/* SWL, SWR */
		o->reads = rs | rt;
		o->effect = RV32_E_STORE | RV32_E_PARTIAL | RV32_E_PRECISE;
		o->width = 4;
		break;
	case 0x30: case 0x31: case 0x33:	/* LWC0, LWC1, LWC3 */
	case 0x38: case 0x39:	/* SWC0, SWC1 */
		check(code, o);
		break;
	case 0x32:	/* LWC2 */
		o->reads = rs;
		o->effect = RV32_E_LOAD | RV32_E_COP2 | RV32_E_PRECISE;
		o->width = 4;
		break;
	case 0x3a:	/* SWC2 */
		o->reads = rs;
		o->effect = RV32_E_STORE | RV32_E_COP2 | RV32_E_PRECISE;
		o->width = 4;
		break;
	case 0x3b:	/* HLE op; SWC3 when HLE is off */
		if ((code & 0x03ffffff) >= RV32_HLE_COUNT) {
			check(code, o);
			break;
		}
		o->reads = o->writes = RV32_GPRS | RV32_HI | RV32_LO;
		o->effect = RV32_E_HLE | RV32_E_DFLUSH;
		break;
	default:
		o->effect = RV32_E_RESERVED;
		break;
	}
}
