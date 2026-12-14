/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef RV32REC_DECODE_H
#define RV32REC_DECODE_H

#include <stdint.h>

/* Register bits in reads and writes: GPR n is bit n (1-31), LO is bit 32
   and HI is bit 33. r0 never appears. */

/* Contract:
   - reads and writes are the direct operands; writes may not happen.
   - HLE ops use a conservative all-register mask.
   - effect lists properties of the opcode only. The full effect also
     includes fetch, cycles, pending load steps, exceptions, IRQs and the
     runtime flavor (HLE, SR.CU, stalls, precise, debug). effect == 0 does
     not mean "no guest effect". */
#define RV32_LO		(1ull << 32)
#define RV32_HI		(1ull << 33)
#define RV32_GPRS	0xfffffffeull

/* How the generator translates an instruction. */
enum rv32_kind {
	RV32_K_NATIVE,
	RV32_K_OTHER,	/* continues at the next instruction */
	RV32_K_LOAD,	/* execI drains pending loads */
	RV32_K_STORE,	/* may invalidate translated code */
	RV32_K_END,	/* may change control flow or stop the frame */
};

/* Opcode properties, as the interpreter runs the instruction */
enum {
	RV32_E_LOAD = 1 << 0,	/* reads guest memory */
	RV32_E_STORE = 1 << 1,	/* writes guest memory */
	RV32_E_DELAY = 1 << 2,	/* writes its GPR through the load delay */
	RV32_E_BRANCH = 1 << 3,	/* changes control flow after a delay slot */
	RV32_E_LINK = 1 << 4,	/* writes a return address */
	RV32_E_TRAP = 1 << 5,	/* may raise overflow; writes only without it */
	RV32_E_EXC = 1 << 6,	/* always raises an exception */
	RV32_E_COP0 = 1 << 7,	/* reads or writes CP0 state */
	RV32_E_COP2 = 1 << 8,	/* GTE state or GTE stall check */
	RV32_E_HLE = 1 << 9,	/* HLE BIOS op: all guest state */
	RV32_E_PARTIAL = 1 << 10,	/* LWL, LWR, SWL or SWR */
	RV32_E_CHECK = 1 << 11,	/* LWCx or SWCx: address check only */
	RV32_E_RESERVED = 1 << 12,	/* reserved instruction */
	RV32_E_UNHANDLED = 1 << 13,	/* logged; no result */
	RV32_E_DFLUSH = 1 << 14,	/* commits both pending load slots */
	RV32_E_CU = 1 << 15,	/* raises CpU instead while SR.CU is clear */
	RV32_E_MAYEXC = 1 << 16,	/* may raise an exception, not overflow */
	RV32_E_PRECISE = 1 << 17,	/* may fault in precise mode */
	RV32_E_STEP = 1 << 18,	/* may run the next instruction, then raise */
	RV32_E_MAP = 1 << 19,	/* may change the memory map */
	RV32_E_SETCU = 1 << 20,	/* may change the coprocessor enables */
	RV32_E_DEBUG = 1 << 21,	/* writes break settings */
	RV32_E_MULDIV = 1 << 22,	/* uses the multiply/divide busy time */
	RV32_E_JTEST = 1 << 23,	/* may run the BIOS jump test */
};

/* HLE op count; index codes at or above it are SWCx */
#define RV32_HLE_COUNT	27

struct rv32_op {
	uint64_t reads, writes;	/* direct operands, see above */
	uint32_t legacy_uses;	/* GPRs the generator treats as used (0-31) */
	uint32_t effect;
	uint8_t kind;		/* enum rv32_kind */
	uint8_t width;		/* memory access bytes, or 0 */
};

/* Decodes code. */
void rv32rec_decode(uint32_t code, struct rv32_op *op);

#endif
