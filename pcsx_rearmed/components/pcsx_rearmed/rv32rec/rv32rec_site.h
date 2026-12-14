/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef RV32REC_SITE_H
#define RV32REC_SITE_H

#include <stddef.h>
#include <stdint.h>

/* Pool registers that cache guest registers within a block */
#define RV32REC_POOL	8

/* When a site is reached relative to its instruction */
enum {
	RV32_PH_BEFORE,	/* before pc runs; pc adds its own cycles */
	RV32_PH_DURING,	/* while pc runs; its cycles are due too */
};

/* Where the fixed guest registers are current. Generated code makes no
   C call that uses them, so it is always RV32_FX_HOST. */
enum {
	RV32_FX_HOST,	/* host registers; psxRegs copies may be stale */
};

/* Guest state at a helper or overflow site.
   - pc: the guest instruction at the site.
   - pending: instructions before pc not yet added to s3.
   - bd: in a delay slot, after any link write.
   - fixed: RV32_FX_*.
   - cached: the guest register in each pool register, or -1.
   - dirty: pool registers (bit k for pool register k) whose guest
     register is newer than in psxRegs; the fixed ones are not included.
   - dload: during pc (RV32_PH_DURING), a load from the instruction
     before pc, not yet in its register; its value is in JIT word dword.
     0 at RV32_PH_BEFORE sites: the loads pending there are the dready
     and dload of the exit that follows. */
struct rv32_site {
	uint32_t pc;
	uint32_t pending;
	uint8_t phase, bd, fixed;
	/* The load pending during pc (from the instruction before), or 0,
	   and the JIT word that holds its value */
	uint8_t dload, dword;
	/* A step block's runtime load in slot dloadSel is pending. */
	uint8_t ddyn;
	int8_t cached[RV32REC_POOL];
	uint32_t dirty;
	/* A GTE command's gteBusyCycle not stored yet and maybe still ahead:
	   the cycle at busy_n instructions pending plus busy_lat. With
	   busy_chk, a slow path before may have stored it (frame flag). */
	uint8_t busy, busy_lat, busy_chk;
	uint32_t busy_n;
};

#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
/* A slow path descriptor's fields (tests); sk is the
   scratchpad routine + 1 */
struct rv32rec_desc {
	uint8_t call, fk, sk, value, exit, addr_known;
	int16_t back;
	uint32_t next, addr;
	struct rv32_site st;
};

size_t rv32rec_desc_try(void *stub, size_t room, const struct rv32rec_desc *f,
	struct rv32rec_desc *out);
/* Reads the descriptor after stub; returns its length */
size_t rv32rec_desc_read(const void *stub, struct rv32rec_desc *out);
#endif

/* How an exit sets psxRegs.pc */
enum {
	RV32_PC_CONST,	/* target */
	RV32_PC_BRANCH,	/* target or next as the branch goes */
	RV32_PC_S2,	/* s2 */
	RV32_PC_SET,	/* already set */
};

/* How an exit or linked edge leaves the guest state. Each has added its
   instructions to s3, and psxRegs holds the pool registers. With
   RV32_FX_HOST, the shared exit stores the fixed ones on return to C. */
struct rv32_leave {
	uint32_t target, next;
	uint8_t pc;	/* RV32_PC_* */
	uint8_t fixed;	/* RV32_FX_* */
	/* Register of a load in dloadSel ^ 1, applied at the second next
	   instruction, or 0 when no load is pending */
	uint8_t dload;
	/* Register of a load in dloadSel, applied at the next instruction */
	uint8_t dready;
	/* The slots hold a step block's runtime loads, beside dready/dload */
	uint8_t ddyn;
	uint8_t ret;	/* dispatcher reason for this exit or edge miss */
	uint8_t link;	/* link slot or JR lookup hit */
};

/* Site kinds: slow helper, overflow exit, and the exit that asks the
   dispatcher to run pc in the interpreter */
enum { RV32_SITE_SLOW, RV32_SITE_TRAP, RV32_SITE_EXEC };

#ifdef RV32REC_TEST
/* Plan facts of the last translation, per guest word: the register written
   and its version, the access class (0 none, 1 constant address, 2 sp
   offset from the block entry, 3 other), width, store flag, and the
   address or sp offset. */
struct rv32_fact {
	uint8_t def, ver, mem, width, store;
	uint32_t addr;
};
unsigned rv32rec_plan_facts(struct rv32_fact *out, unsigned max);
/* Loads pending at the boundary before word b of the last translation:
   ready (applied by word b) and delay (by the word after), 0 for none.
   With branch, by the interpreter's rules alone (the state at a branch's
   exits); else after the emitter's choices (early writes), 255 where only
   a path that left the block leads. */
void rv32rec_plan_pending(unsigned b, int branch, int *ready, int *delay);
/* Nonzero when the branch at word i wrote its delay slot load at once on
   the taken path (an exit through a later link then has no pending load). */
int rv32rec_plan_taken_early(unsigned i);

/* Sites and exits of the last translation */
struct rv32_meta {
	unsigned nsite, nleave;
	struct {
		uint8_t kind;
		struct rv32_site st;	/* the fault of a trap */
	} site[256];
	struct rv32_leave leave[256];
};

extern struct rv32_meta *rv32rec_meta;
#endif

#endif
