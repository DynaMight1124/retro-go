/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef RV32REC_H
#define RV32REC_H

#include <stddef.h>
#include <stdint.h>

struct psxRegisters;

/* Enters the block with private cursor x9 = regs - RV32REC_SLOTS,
   s3 = count and s4 = budget. s3 >= s4 marks an event due.
   At tg (tm), the GTE (multiply/divide) busy cycle has passed.
   Returns reason << 1 | branch in the low word
   and s3 in the high word. The caller adds the count to the clock and
   checks for due events after a guest branch. */
typedef uint64_t (*rv32rec_enter)(struct psxRegisters *regs, void *body,
	int32_t budget, uint32_t tg, uint32_t tm, uint32_t s3);

/* With on set, s3 starts at subCycle >> q and counts ticks (st per
   instruction, subCycleStep = st << q). The guest cycle is
   cycle + (s3 >> sh), with sh = 16 - q. The low q bits of subCycle stay
   in psxRegs. Stalls add cycles << sh to s3. Budget and busy thresholds
   are in ticks. A stall can reach the budget cap before the next event.
   Other steps count instructions with st = 1. */
struct rv32rec_tick {
	uint8_t on, q, sh;
#ifdef RV32REC_T1_TEST
	uint8_t add;
#endif
	uint32_t st;
};

/* From RV32REC_X_EXEC on, the caller runs the instruction at pc; the code
   has not run it. */
enum rv32rec_reason {
	RV32REC_X_BRANCH,	/* unlinked branch exit */
	RV32REC_X_DUE,		/* event due at a branch */
	RV32REC_X_CUT,		/* unlinked size cut */
	RV32REC_X_JUMP,		/* translated JR left the block */
	RV32REC_X_JUMPL,	/* translated JALR left the block */
	RV32REC_X_DIRTY,	/* translated code was invalidated */
	/* The instruction at pc overflowed, outside or in a delay slot. code
	   is its word; in a slot, branching is set as doBranch() has it and
	   env->fault holds the rest. The caller raises the exception. */
	RV32REC_X_OV,
	RV32REC_X_OVBD,
	RV32REC_X_EXEC,		/* pc continues the block, such as a load */
	RV32REC_X_HLE,		/* HLE op */
	RV32REC_X_SYSCALL,	/* SYSCALL outside precise mode */
	RV32REC_X_JR,
	RV32REC_X_JALR,
	RV32REC_X_SLOT,		/* branch with a delay slot the interpreter runs */
	RV32REC_X_COP0,
	RV32REC_X_END,		/* other instructions that end a block */
	RV32REC_X_GUARD,	/* a T1 guard failed before the access at pc */
	RV32REC_X_COUNT
};

/* A value an overflow exit in a delay slot passes to the caller,
   outside psxRegs: the pc after the branch */
struct rv32rec_fault {
	uint32_t target;
};

/* Platform services. Allocation returns NULL and publication returns 0
   when generated code cannot run. */
void *rv32rec_exec_alloc(size_t size);
void rv32rec_exec_free(void *code);
int rv32rec_exec_publish(void *code, size_t size);
int64_t rv32rec_now_us(void);

/* Code cache bytes in use and available, 0 without generated code,
   flushes because the cache was full (one region), code regions dropped
   to make room, and blocks and step blocks translated. */
void rv32rec_code_usage(uint32_t *used, uint32_t *size, uint32_t *flushes, uint32_t *drops,
	uint32_t *compiles);

/* The most cycles a budget covers */
#define RV32REC_BUDGET_CYCLES	0x7fff

/* page_code bits */
#define RV32REC_PAGE_CODE	1	/* translated code reads words of the page */
/* An alias of the page is not RAM in the write LUT, such as the first
   2 MiB of KUSEG and KSEG0 while the cache is isolated */
#define RV32REC_PAGE_NOWRITE	2

/* Values used by generated code. */
struct rv32rec_env {
	uintptr_t dirty;	/* u8, set when translated code is invalidated */
	/* Memory helpers temporarily add n instructions to the cycle count.
	   They recompute *budget if cycle or next_interupt changes.
	   uint32_t (*)(regs, addr, n) for LB, LBU, LH, LHU, LW */
	uintptr_t load[5];
	/* int (*)(regs, addr, value, n) for SB, SH, SW; nonzero to exit */
	uintptr_t store[3];
	/* int (*)(regs, addr, value, n) for SWL, SWR; nonzero to exit */
	uintptr_t store_partial[2];
	/* uint32_t (*)(regs, value, rd, n) for MFC2, CFC2, MTC2, CTC2, with
	   the GTE stall; MFC2 and CFC2 return the register */
	uintptr_t cop2[4];
	/* int (*)(regs, addr, rt, n) for LWC2 and SWC2, with the GTE stall;
	   nonzero to exit after SWC2 */
	uintptr_t cop2_mem[2];
	/* u8[512], RV32REC_PAGE_* bits per 4 KiB RAM page. Stores to a page
	   with a bit set take the helper; with code_bits, the shared store
	   routines write words no block reads on a page with only the code
	   bit. */
	uintptr_t page_code;
	/* u8[512]: page_code[p] | page_code[p + 1] (page 511: its own byte),
	   so one read covers an access range over at most two pages */
	uintptr_t page_pair;
	/* u32[RAM_WORDS / 32]: RAM words read by translated code; with it,
	   the shared store routines write words that no block reads on code
	   pages, or 0 */
	uintptr_t code_bits;
	uintptr_t ram;		/* guest RAM; fixed while code exists */
	uintptr_t budget;	/* int32_t */
	/* The slots below psxRegs (RV32REC_SLOTS bytes): word 0 is the
	   caller's sp while generated code runs */
	uintptr_t slots;
	/* Calls C at x30 with the caller's stack; returns to x31. c_call0 is
	   for code that has not moved sp. */
	uintptr_t c_call, c_call0;
	/* struct rv32rec_cb, for the callback entry of rv32rec_stub() */
	uintptr_t cb;
	/* struct rv32rec_fault, written at an overflow in a delay slot */
	uintptr_t fault;
	/* uint32_t[2], values of loads pending in generated code */
	uintptr_t pend;
	uintptr_t blocks;	/* uint32_t[], RAM word -> block body */
	uintptr_t hw;		/* psxH: I_STAT and I_MASK */
	/* Guest GPRs as a block is entered, read at translation to place
	   scratchpad accesses (a hint only), or 0 */
	uintptr_t gpr;
	/* Guest RAM (2 MiB) and the scratchpad (1 KiB) as the translator
	   reads them: the values of loads in the block, carried with gpr
	   (a hint only), or 0 */
	uintptr_t peek_ram, peek_spad;
	/* rcnts[]: constant timer count and mode reads, or 0 (the helper) */
	uintptr_t rcnts;
	/* The resident SYSCALL routine, or 0: see rv32rec_resident() */
	uintptr_t resident;
	/* uint32_t (*)(regs, pass, s3, s4) for a loop pass found at a back
	   edge (struct rv32rec_ff at code address pass): returns s3 after
	   the passes it skipped. 0: no loop fast-forward. */
	uintptr_t ff;
	/* Shared scratchpad access and COP2 stall routines, or 0. The store
	   routines also write RAM through the write LUT. */
	uintptr_t spad_load[5];
	uintptr_t spad_store[3];
	/* I/O reads after a scratchpad load miss, by spad_load kind (LBU,
	   LHU, LW; 0 for the others): in the first shared routines only, 0
	   while writing them */
	uintptr_t io_read[5];
	/* GTE stall checks of COP2 transfers and of GTE commands, the ones
	   generated code calls: [0] with 32-bit cycle arithmetic, for a
	   subCycleStep up to RV32REC_STEP32, else [1]. A stall adds its
	   cycles as stall_add does. */
	uintptr_t stall, stall_cmd;
	uintptr_t stall_at[2], stall_cmd_at[2];
	/* Adds t1 cycles to the cycle count and sets s4 and *budget to the
	   new budget (MFHI and MFLO stalls) */
	uintptr_t stall_add;
	/* The tail of an unlinked exit_slot(): pc = the word after the call
	   (at ra), a0 = RET(BRANCH, 1) ([0]) or RET(CUT, 0) ([1]), then the
	   exit sequence */
	uintptr_t exit_tail[2];
	/* The block lookup of JR and JALR (RV32_CALL_JLOOK), or 0: sites
	   call it instead of carrying the lookup */
	uintptr_t jlook;
	/* Stores a pending GTE busy cycle (t1 = n | lat << 8) and sets the
	   frame flag; busy_set - 8 first returns when the flag is set */
	uintptr_t busy_set;
	/* A T1 guard's failure exit, entered with t0 = the access pc and
	   t1 = the block pc: writes them to t1_fail, sets pc and leaves with
	   RV32REC_X_GUARD; 0 for none */
	uintptr_t guard_fail;
	/* A predicted RAM image's guard miss: t0 = v + lo, t1 =
	   0x200000 - span; back to ra + 4 with t2 = ram - the start of the
	   RAM image holding the span, else to ra. Uses t1. */
	uintptr_t img_find;
	/* NCLIP (RV32_CALL_NCLIP); used when gte_nclip is set */
	uintptr_t nclip;
	uint8_t gte_nclip;
	/* RTPS with sf = 1, lm = 0 (RV32_CALL_RTPS); built when gte_rtps,
	   gte_divtab are set */
	uintptr_t rtps;
	uint8_t gte_rtps;
	/* DPCS with sf = 1 by lm, only lm = 0 built (RV32_CALL_DPCS): one
	   copy after the shared routines of the first rv32rec_shared() call,
	   not in the region copies; built when gte_handler is set. The pool
	   registers stay. */
	uintptr_t dpcs[2];
	/* GPF with sf = 1 by lm (RV32_CALL_GPF): one
	   copy after DPCS. With the three MACs in [0, 4095] (no limit, FLAG
	   0) it writes the result; otherwise, before writing anything, the
	   handler with the pool saved. */
	uintptr_t gpf[2];
#ifdef RV32REC_T1_TEST
	uint8_t gte_gpf;
#endif
	/* DCPL with sf = 1 by lm (RV32_CALL_DCPL). The routine checks the
	   far colour range before writing the result. */
	uintptr_t dcpl[2];
#ifdef RV32REC_T1_TEST
	uint8_t gte_dcpl;
#endif
	/* MVMVA with mx 0-2 and cv other than 2 (RV32_CALL_MVMVA), by
	   sf << 3 | lm << 2 | (cv == 3) << 1 | (v == 3); built when gte_handler
	   is set. The site passes x28 = the matrix, x29 = the vector (V or
	   IR1), x10 = the translation (cv 0, 1) and x14 = the
	   rv32rec_gte_known bits it needs. Out of range, the routine forms
	   the command from these and its entry and runs gte.c's MVMVA. */
	uintptr_t mvmva[16];
	/* RTPT with sf = 1 by lm (RV32_CALL_RTPT); built with the RTPS
	   routine. It also uses the pool registers. */
	uintptr_t rtpt[2];
	/* gte_divider_table */
	uintptr_t gte_divtab;
	/* The shared routines (rv32rec_shared()) and their copy at the start
	   of the code region being filled, as seen by generated code; copy 0
	   for none. Calls reach the copy with jal when it is in range. */
	uint32_t shared, shared_size, copy;
	/* Code at host address code_host is seen at code_seen. */
	uintptr_t code_host;
	uint32_t code_seen;
	uint32_t bios_check;	/* pc of the HLE vsync check */
	uint8_t precise;	/* loads and stores run in the interpreter */
	uint8_t stalls;		/* !DisableStalls when the code was built */
	uint8_t cu2;		/* SR.CU2 when the code was built */
	uint8_t hle;		/* Config.HLE when the code was built */
	uint8_t rvc;		/* compressed instructions (C, Zcb) */
	/* subCycleStep >= 0x10000 when the code was built: each instruction
	   adds a cycle */
	uint8_t step1;
	uint32_t step;		/* subCycleStep when the code was built */
	/* struct rv32rec_tick as the code was built (blocks) */
	uint8_t tick, tick_q;
#ifdef RV32REC_T1_TEST
	uint8_t tick_add, tick_adds;
#endif
	uint32_t tick_st;
	/* The live struct rv32rec_tick, read by the shared routines, the
	   entry stub and the resident routine; 0: s3 always counts
	   instructions, and they do not read it */
	uintptr_t tick_live;
	/* At translation: the handler of a GTE command, as generated code
	   passes it to gte or calls it */
	uint32_t (*gte_handler)(uint32_t code);
	/* At translation: a handler whose FLAG result is not kept, for a
	   command whose FLAG is dead, or 0 (none: the command keeps
	   gte_handler); NULL turns that off */
	uint32_t (*gte_handler_nf)(uint32_t code);
	/* At translation: the cycles of each GTE command (gte_cycletab) */
	const uint8_t *gte_cycles;
	/* Slow paths built on first use: helper calls in block tails are
	   stubs (RV32REC_STUB_BYTES and a descriptor) that call the shared
	   slow_build routine, which calls slow_build_fn:
	   uint32_t (*)(uint32_t stub + 4, uint32_t *frame), returning the
	   built path, or 0 (see rv32rec_slow_spill()). */
	uint8_t lazy;
	uint32_t slow_build;
	uintptr_t slow_build_fn;
	/* T1 guarded loads; uint32_t[2] written with the block pc and the
	   access pc when a guard fails; the failed guards,
	   struct rv32rec_t1_no[RV32REC_T1_NO] */
	uint8_t t1;
	uintptr_t t1_fail, t1_no;
	/* Accesses through a base whose value at translation (gpr) is in a
	   RAM image other than the first 2 MiB of KSEG0 test that image
	   first */
	uint8_t img;
	/* JR ra code cache ways (0: none); uint32_t written with a site's
	   descriptor at its training exit */
	uint8_t jrc_ways;
	/* The ways for every JR and JALR, not only JR ra */
	uint8_t jrc_any;
	uintptr_t jrc_site;
#ifdef RV32REC_T1_TEST
	uint8_t near;
#endif
};

/* A failed T1 guard: block pc and access pc, or RV32REC_T1_ALL for every
   guard of the block. Kept by hash; a collision replaces the entry. Odd
   pcs mark empty entries and the whole block: no instruction is there. */
struct rv32rec_t1_no {
	uint32_t block, at;
};
#define RV32REC_T1_NO	256
#define RV32REC_T1_EMPTY	1u
#define RV32REC_T1_ALL	1u
/* The block after a failed access through base register r: its first fact
   of r has no guard (2 mod 4: never an instruction pc) */
#define RV32REC_T1_BASE(r)	(2u | (uint32_t)(r) << 2)
#define RV32REC_T1_SLOT(block, at) \
	((((block) >> 2) * 0x9e3779b1u >> 24 ^ (at) >> 2) & (RV32REC_T1_NO - 1))

/* A JR or JALR site's code cache (env->jrc_ways ways), after its training
   exit: per way, li t0 = guest pc (lui, addi), bne s2, t0, a link slot
   and a jump to the lookup; the lookup hit goes through the gate word,
   a jump to the training exit until every way is filled. Offsets are
   bytes before the descriptor. */
struct rv32rec_jrc {
	uint32_t pc;		/* the source block's pc */
	uint16_t way[2], gate;
	uint8_t ways, filled;
};
/* The link slot of a way, after its li and bne */
#define RV32REC_JRC_SLOT	12
void rv32rec_jrc_way(void *way, uint32_t pc);
void rv32rec_jrc_open(void *gate);

/* The emitter uses x9 as its private cursor. Interrupts and C calls
   stay on the task stack (x2). frame.S reserves pushes and resume slots. */
#define RV32REC_SLOTS 64
#define RV32REC_LOW 512
#define RV32REC_KNOWN_BOARD	880
#ifdef PCSX_CPU0_STACK_REGS
#define RV32REC_KNOWN_AT	RV32REC_KNOWN_BOARD
#else
#define RV32REC_KNOWN_AT	((sizeof(struct psxRegisters) + 3) & ~(size_t)3)
#endif

/* rv32rec_gte_unr: the divide's constant */
#define RV32REC_GTE_UNR	0x2000080u

/* rv32rec_gte_known bits, one byte per group of CP2C registers that a
   CTC2 clears (rv32rec_gte_group()). Byte 0, registers 0-7, 24, 25, 27
   and 28: the rotation matrix (matrix 0), TR (vector 0), OFX and OFY in
   [-2^30, 2^30) (OF), DQA in [-2^14, 2^14) and DQB in [-2^30, 2^30) (DQ).
   Byte 1, registers 8-23: the light and colour matrices (1, 2), BK and
   FC (vectors 1, 2). A matrix bit: all entries in [-2^14, 2^14); a vector
   bit: all in [-2^30, 2^30). Bits 16-31 are not used. */
#define RV32REC_GTE_MATRIX(s)	(1u << ((s) ? 6 + 2 * (s) : 0))
#define RV32REC_GTE_VECTOR(s)	(RV32REC_GTE_MATRIX(s) << 1)
#define RV32REC_GTE_OF	0x04u
#define RV32REC_GTE_DQ	0x08u
/* q4-q6 hold the rotation matrix rows (the RTPS routines' PIE); byte 0,
   so a CTC2 to the rotation matrix clears it */
#define RV32REC_GTE_Q	0x10u

/* The bits a CTC2 to control register reg clears */
static inline uint32_t rv32rec_gte_group(int reg)
{
	if (reg < 8 || reg == 24 || reg == 25 || reg == 27 || reg == 28)
		return 0xffu;
	return reg < 24 ? 0xff00u : 0;
}
/* Bytes under sp that generated code leaves for an interrupt frame */
#define RV32REC_IRQ_ROOM	160
/* Where that area is for C, when not just under psxRegs (host tests) */
extern uint8_t *rv32rec_low;

/* A stub's entry: a link slot (rv32rec_link()) that calls slow_build
   until its path is built */
#define RV32REC_STUB_BYTES	8
/* The largest built path */
#ifndef RV32REC_SLOW_MAX
#define RV32REC_SLOW_MAX	256
#endif
/* Translations dropped at the output end, then made again with fewer
   words */
extern unsigned rv32rec_emit_drops;
/* Set when a room test of the last translation took its short choice,
   in any emission: more room could give other code. */
extern unsigned char rv32rec_room_short;

#ifdef RV32REC_T1_TEST
/* Test hooks: every T1 guard fails; guards and covered loads emitted */
extern int rv32rec_t1_force;
extern unsigned rv32rec_t1_guards, rv32rec_t1_covered, rv32rec_t1_saved;
/* LWL and LWR pairs emitted as one load */
extern unsigned rv32rec_pairs;
/* Covered loads planned in the last translation of the block at
   rv32rec_t1_watch */
extern uint32_t rv32rec_t1_watch;
extern unsigned rv32rec_t1_watch_covered;
/* F3: branch-word guards emitted, T1 pointers kept at joins, joins with
   wanted pointers that keep none */
extern unsigned rv32rec_t1_pre, rv32rec_t1_join_kept, rv32rec_t1_join_lost;
/* Accesses and guards that test the scratchpad first */
extern unsigned rv32rec_spad_first;
/* Sites that test a predicted RAM image: T1 guards, loads, stores */
extern unsigned rv32rec_img_guards, rv32rec_img_loads, rv32rec_img_stores;
/* 4b-join: pool registers kept over a forward label */
extern unsigned rv32rec_join_kept;
/* Code room of a translation, at most this when set */
extern size_t rv32rec_room_cap;
#endif

/* The largest subCycleStep for the 32-bit stall routines. With the
   budget capped at 0x7fff cycles, (s3 + n) * step + subCycle stays below
   2^31 + 259 * step < 2^32. */
#define RV32REC_STEP32	(1u << 22)

/* Ticks (struct rv32rec_tick) are used for a subCycleStep up to
   RV32REC_STEP32 with q >= RV32REC_TICK_QMIN and st <= RV32REC_TICK_STMAX:
   s4 <= 0x7fff << 8 keeps s3 far inside the signed range, s3 << q stays
   below 2^32 as (s3 + n) * step does, and st times a block's instruction
   count fits 16 bits (busy_set). Other steps count instructions. */
#define RV32REC_TICK_QMIN	8
#define RV32REC_TICK_STMAX	255

/* The HLE BIOS exception vector at 0x80, its handler up to the HLE op, and
   the HLE op of the standard SYSCALL callback, as the resident routine
   requires them */
struct rv32rec_resident {
	uint32_t vector[4];
	uint32_t handler_pc;
	uint32_t handler[45];
	uint32_t callback_op;
	uint32_t events;	/* event bits in psxRegs.interrupt */
};

/* Guest words in one block, at most. */
#define RV32REC_BLOCK_INSNS	128

/* Host bytes kept for one guest instruction and the block exit: a
   translation that needs more is made again with fewer words. */
#ifndef RV32REC_INSN_ROOM
#define RV32REC_INSN_ROOM	384
#endif

/* Block layout: guest pc word, due exit, event check, then the body.
   Linked branches enter at the check, other entries at the body. */
#define RV32REC_CHECK	12
#define RV32REC_BODY	16

/* Link slots are 2-byte aligned and keep their length. */
#define RV32REC_SLOT	8

/* A block exit with a constant guest target. */
struct rv32rec_exit {
	uint32_t slot;		/* offset of the link slot from out */
	uint32_t target;	/* guest pc */
	uint8_t check;		/* enter the target at its event check */
	uint16_t prepare;	/* bytes before slot of the pending-load gate */
	/* Bytes from a 4-byte body branch that jumps straight to the slot,
	   or 0. Linking may point the branch at the target block. */
	uint16_t branch;
};

#define RV32REC_MAX_EXITS	(RV32REC_BLOCK_INSNS + 1)

/* A callback (softCall) run from the callback entry: at a unit boundary
   (a due exit through a block head), generated code goes on into the next
   unit while pc does not end the callback (0x80001000, k0, 0x80000080),
   s3 < budget and left > 0, and decrements left. A branch out of a block
   meets a second check at the target's head with the same s3: it goes on
   without counting. */
struct rv32rec_cb {
	int32_t budget;		/* the event budget; 0 makes every boundary exit */
	int32_t left;		/* units that may still start */
	int32_t last;		/* s3 at the last boundary passed; s3 at entry */
};

/* Writes the shared entry and exit at out, which is 4-byte aligned. The
   entry is at out, the callback entry at *cb_entry. Returns the size. */
size_t rv32rec_stub(void *out, const struct rv32rec_env *env, size_t *cb_entry);
/* Resume after a due island exit: pool, s2 and the token in
   RV32REC_RESUME_WORDS words at
   sp + RV32REC_RESUME_AT, the bottom of the area under sp; the resume
   body's offset in the stub */
#define RV32REC_RESUME_AT	(-RV32REC_LOW)
#define RV32REC_RESUME_WORDS	10
extern size_t rv32rec_resume_body, rv32rec_resume_save;

/* Writes the resident routine for SYSCALL a0 = 1 or 2 (EnterCritical,
   ExitCritical) at out, which is 4-byte aligned, with at most room bytes.
   It is called from translated code with a1 = the SYSCALL pc and s3 the
   pending count. When the guest state matches the HLE BIOS
   standard path with no event, IRQ or alias on the way, it applies the
   final state of that path, sets s3 = s4 = 0 (ticks: s3 = subCycle >> q)
   and returns 1 in a0;
   otherwise it returns 0 and changes no guest state. Returns the size,
   or 0 when room is too small. */
size_t rv32rec_resident(void *out, size_t room, const struct rv32rec_env *env,
	const struct rv32rec_resident *r);

/* A loop pass that generated code may skip: n guest words in execution
   order, a conditional branch followed by its delay slot, ending with the
   back edge. Values other than the counter are loop invariant or
   recomputed before use in each pass; load and store addresses are the
   same in every pass. The counter changes by delta per pass; an exit
   compares the counter at the pass start plus add with the unchanged
   register reg and leaves when they are equal. */
#define RV32REC_FF_MAX	32
#define RV32REC_FF_EXITS	4

enum { RV32REC_FF_NONE, RV32REC_FF_REG, RV32REC_FF_WORD };

struct rv32rec_ff {
	uint8_t n;
	uint8_t counter;	/* RV32REC_FF_* */
	uint8_t reg;		/* counter register, or the word's base register */
	uint8_t nexit;
	int16_t off;		/* offset of the counter word */
	uint16_t site;		/* bytes from the call's budget check to this */
	int32_t delta;
	uint32_t taken;		/* bit i: the branch at word i continues when taken */
	struct {
		int32_t add;
		uint32_t reg;
	} exit[RV32REC_FF_EXITS];
	uint32_t code[];	/* n words */
};

/* Turns the budget check before d's call into a jump past the call and
   returns the changed word, to be published. */
void *rv32rec_ff_off(struct rv32rec_ff *d);

/* The guest words of the 4 KiB page being translated, for loop analysis,
   with the page's first pc; NULL when unknown. Loop analysis reads words
   outside the block only from this page. rv32rec_translate() sets
   rv32rec_ff_lo and rv32rec_ff_hi to the pc span of the loop passes it
   uses, or both to 0. */
extern const uint32_t *rv32rec_ff_page;
extern uint32_t rv32rec_ff_page_pc, rv32rec_ff_lo, rv32rec_ff_hi;

/* Writes shared routines to out, seen at addr, and sets their env entries.
   Needs env->hw. Returns the size, or 0 without room. */
size_t rv32rec_shared(void *out, uint32_t addr, size_t room, struct rv32rec_env *env);

/* Writes at out the slow path of the stub whose entry is at stub: the
   helper call that the stub stands for, then a jump back. Its size does
   not depend on out. Returns the size, or 0 when the path does not fit in
   room or RV32REC_SLOW_MAX bytes. */
size_t rv32rec_slow_build(void *out, size_t room, const struct rv32rec_env *env,
	const void *stub);

/* The guest access of the stub whose entry is at stub: its pc, the
   instructions pending before it, and the load pending during it
   (register 0 for none) with its JIT word */
void rv32rec_slow_site(const void *stub, uint32_t *pc, unsigned *pending,
	unsigned *dload, unsigned *dword);

/* When slow_build_fn returns 0, generated code leaves before the access:
   writes the dirty pool registers of the stub's site to gpr (psxRegs
   GPRs) from frame, the registers slow_build saved. */
void rv32rec_slow_spill(const void *stub, const uint32_t *frame, uint32_t *gpr);

/* Translates up to count guest words starting at pc into out, which is
   4-byte aligned. Writes at most room bytes and returns how many were
   written, a multiple of 2. Sets *words to the block's guest word count
   and *covered to its dependency span, including lookahead. Fills exits
   with up to RV32REC_MAX_EXITS slots. If first is not NULL, sets *first
   to the exit of a request at pc that the block makes before running any
   instruction, or 0. Returns 0 if a branch is out of range. */
size_t rv32rec_translate(void *out, size_t room,
	const struct rv32rec_env *env, uint32_t pc,
	const uint32_t *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits, int *first);

/* As rv32rec_translate() for the instruction at pc entered with loads
   pending in the interpreter slots: runs its step, the instruction (a
   branch with its slot) and leaves without link slots. Needs room for 4
   * RV32REC_INSN_ROOM bytes. Returns 0 when the instruction is not
   supported there, and also, writing nothing, when the room is smaller or
   count is 0. */
size_t rv32rec_translate_step(void *out, size_t room,
	const struct rv32rec_env *env, uint32_t pc,
	const uint32_t *src, unsigned count, unsigned *words, unsigned *covered);

/* Also links exits whose pending loads have been applied. */
size_t rv32rec_translate_step_links(void *out, size_t room,
	const struct rv32rec_env *env, uint32_t pc,
	const uint32_t *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits);

/* Points a link slot at code; addresses are as seen by generated code. */
void rv32rec_link(void *slot, uint32_t slot_addr, uint32_t target_addr);
/* rv32rec_link() with c.j where it reaches */
void rv32rec_link_rvc(void *slot, uint32_t slot_addr, uint32_t target_addr);

/* Returns a link slot to the shared exit. */
void rv32rec_unlink(void *slot);

/* Points the 4-byte conditional branch at br (seen at br_addr) to
   target_addr; 0, changing nothing, when out of its +-4 KiB reach.
   Writes w instead of br when w is not NULL. */
int rv32rec_branch_to(void *br, uint32_t br_addr, uint32_t target_addr, uint32_t *w);

void rv32rec_step_gate(void *gate, unsigned prepare, int open);

/* Returns nonzero if the instruction is translated to native code. */
int rv32rec_is_native(uint32_t code);

#endif
