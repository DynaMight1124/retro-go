/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* MIPS to RV32 translation. Guest GPRs use host registers and psxRegisters.
   ALU instructions, branches and jumps are translated. Memory accesses
   use LUTs or helpers. For other instructions, the code exits and the
   dispatcher runs them in the interpreter. */

#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "../include/compiler_features.h"
#include "../libpcsxcore/r3000a.h"
#include "../libpcsxcore/psxcounters.h"
#include "../libpcsxcore/psxmem.h"
#include "rv32rec.h"
#include "rv32rec_contract.h"
#include "rv32rec_decode.h"
#include "rv32rec_rvc.h"
#include "rv32rec_site.h"

/* Generators run once at setup (shared routines, stub, resident) */
#define cold_gen __attribute__((cold))

/* x9 is a compressed-register base for state loads and stores. x2
   remains the ABI stack. x21 holds guest t0 across linked blocks. */
enum {
	X0 = 0, RA = 1, CSP = 2, SP = 9, T0 = 14, T1 = 15, T2 = 8, S0 = SP, S1 = 21,
	A0 = 10, A1 = 11, A2 = 28, A3 = 29, A4 = 5, A5 = 6, A6 = 16, A7 = 17,
	C2 = 12, C3 = 13,
	S2 = 18, S3 = 19, S4 = 20, S5 = 27, S6 = 22, S7 = 23, S8 = 24, S9 = 25,
	S10 = 26, T3 = 12, T4 = 13, T5 = 30, T6 = 31,
	RAM_LIMIT = S8, RAM_BASE = S10, P1 = RV32_P1,
};

#define SPAD_TAG	RV32_SPAD_TAG

/* Guest registers held in callee-saved host registers while generated
   code runs, also across linked blocks; psxRegs has them only outside
   generated code and around exec_one(). The pool never holds them.
   Guest, host: v0 v1 a0 a1 t0. x9 is the private state pointer. s8 and s10 keep RAM address constants. */
#define FIXED_MAP(X) \
	X(2, S5) X(3, S6) X(4, S7) X(5, S9) X(8, S1)
#define FIXED_GUEST(r, h)	r,
#define FIXED_HOST(r, h)	h,
#define FIXED_REG(r, h)		[r] = h,
static const u8 fixed_guest[] = { FIXED_MAP(FIXED_GUEST) };
static const u8 fixed_host[] = { FIXED_MAP(FIXED_HOST) };
static const u8 fixed_reg[32] = { FIXED_MAP(FIXED_REG) };
#define FIXED	(sizeof(fixed_guest) / sizeof(fixed_guest[0]))

/* Host registers that cache guest registers within a block. Calls do
   not keep them. */
static const u8 pool[] = { T3, T4, T5, T6, A4, A5, A6, A7 };
_Static_assert(sizeof(pool) == RV32REC_POOL, "pool size");
#define POOL	(sizeof(pool) / sizeof(pool[0]))
#define POOL_REGS	(RV32_X(T3) | RV32_X(T4) | RV32_X(T5) | RV32_X(T6) \
	| RV32_X(A4) | RV32_X(A5) | RV32_X(A6) | RV32_X(A7))

/* Retro-Go: SP names x9, a private frame cursor below psxRegs. The real
   ABI stack x2 (CSP) remains valid for interrupts, C helpers and nested
   pushes of generated code; sp_push is the depth pushed at the point being
   emitted. The STATE_K bytes are the slots (FRAME_*). */
#define STATE_K	RV32REC_SLOTS
static int sp_push;
#define OFF(field) ((int)offsetof(psxRegisters, field) + STATE_K + sp_push)
/* psxRegs, as an offset from sp */
#define REGS_SP	(STATE_K + sp_push)
/* rv32rec_gte_known and rv32rec_gte_unr, as offsets from sp */
#define KNOWN_SP	((int)RV32REC_KNOWN_AT + STATE_K + sp_push)
#define UNR_SP	(KNOWN_SP + 4)
#define GPR(n) (OFF(GPR.r) + 4 * (n))

_Static_assert(offsetof(psxRegisters, ptrs.memWLUT) < 2048
	&& offsetof(psxRegisters, biosBranchCheck) < 2048
	&& offsetof(psxRegisters, subCycleStep) < 2048
	&& offsetof(psxRegisters, muldivBusyCycle) < 2048
	&& offsetof(psxRegisters, gteBusyCycle) < 2048
	&& offsetof(psxRegisters, CP2D.r[31]) < 2048
	&& offsetof(psxRegisters, CP2C.r[31]) < 2048
	&& offsetof(psxRegisters, code) < 2048
	&& offsetof(psxRegisters, branching) < 2048,
	"registers must be reachable with a 12-bit offset");

/* The branch of a delay slot, for an exception there. The condition
   operands are in x and y; with reg, the target is in s2. */
struct slot_branch {
	u32 code, pc, target;
	s8 x, y;
	u8 reg;
};

/* An overflow exit at the instruction word in fault, with its branch for
   a delay slot */
struct trap {
	u8 *site;
	struct rv32_site fault;
	u32 word;
	struct slot_branch br;
	u8 dyn;	/* the runtime load in slot dloadSel is pending */
};

#define SLOW_SITES 6

/* A memory access that the LUT or the page check sends to its helper.
   The helper adds st.pending + 1 instructions to the cycle count first;
   the registers in st.cached, set at the branch to the slow path (regs),
   are reloaded after the call. */
struct slow {
	u8 *site[SLOW_SITES];
	/* Branch to the memory access path in the block tail, or NULL */
	u8 *lut;
	u8 lut_k;
	/* A T1 guard that tests the scratchpad first: KSEG0 RAM in the tail */
	u8 sp_first;
	/* A T1 guard that tests a predicted RAM image first: t0 is rebuilt
	   and KSEG0 RAM tested in the tail */
	u8 img;
	/* A load's register for its value on every path, or 0 for a0 */
	u8 ld;
	u8 *cont;
	struct rv32_site st;
	int regs;
	uintptr_t fn;
	u8 call;	/* RV32_CALL_* */
	/* Store not in a delay slot: exits with pc = next when asked */
	int exit;
	u32 next;
	/* Shared memory routine called first (rv32rec_shared()), or 0 */
	uintptr_t spad;
	/* A store's value, moved to a2 in the tail when in another register;
	   for LWC2 and SWC2 the CP2 register (rt) */
	u8 value;
	/* A constant address, set in a1 in the tail */
	u8 addr_known;
	/* The register the inline path read the address from, moved to a1
	   (t0 for a guard) where the tail is entered, or 0 */
	u8 ar;
	u32 addr;
	/* A T1 guard: the KUSEG RAM and scratchpad checks of v (t1_v) for
	   hp (t1_hp), then the exit before the access. pair: the guard of an
	   LWL and LWR pair (pair_at()), which only exits. */
	u8 guard, pair, t1_v, t1_hp;
	s16 t1_lo;
	u16 t1_span;
	/* After the page tag test: the scratchpad continues here */
	u8 *t1_cont;
};

/* An exit when an event is due, with its code in the block tail */
struct due {
	u8 *site;
	u32 target;
	u8 *back;
	/* A fused branch (sel): the due check before the branch picks target
	   or next by the condition of code on x and y; fix is its entry in
	   the block's fixes. */
	u32 code, next;
	int fix;
	u8 sel, x, y;
	u8 *nt;	/* the code after the branch */
};

/* A load pending in generated code: its register, or 0, and the JIT word
   (env->pend) that holds its value */
struct pend {
	u8 reg, word;
};

struct gen {
	u8 *p, *base;
	/* rv32rec_shared()'s C call routine, while it is emitted */
	u8 *c_call;
	const struct rv32rec_env *env;
	struct rv32rec_exit *exits;
	unsigned nexits;
	struct trap *trap;
	unsigned ntrap;
	struct slow *slow;
	unsigned nslow;
	struct due *due;
	unsigned ndue, nsel;
	/* The last word that a flagless GTE command needs emitted (its
	   FLAG's next writer), or 0 */
	unsigned nf_need;
	/* The instruction being translated */
	struct {
		u32 pc;
		u8 bd;
	} at;
	/* Bytes of rv32rec_gte_known (bit 0: byte 0) a CTC2 cleared since
	   the last GTE command, join or branch (translate()) */
	u8 gte_clr;
	/* Loads pending as the interpreter slots have them. At the boundary
	   before an instruction: ready (its step applies it) and delayed
	   (the step after). During an instruction: cur, the former delayed
	   one, applied by the next step. */
	struct pend ready, delayed, cur;
	/* step: a pending step block (one instruction, unlinked exits).
	   dyn: cur is the runtime load in slot dloadSel, after the step. */
	u8 step, dyn;
	/* Compressed forms where they exist (env->rvc); not for the fixed-size
	   code of emit32() */
	u8 rvc;
	/* Branch relaxation; without it, branches and jumps keep 32 bits */
	u8 relax;
	/* A slow path built on first use (rv32rec_slow_build()) */
	u8 build;
	/* Guest words read so far, including ones looked at past the end */
	unsigned seen;
	/* The guest register in each pool register, or -1. Pinned ones hold
	   operands of the instruction being translated. A dirty one (a bit
	   per pool register) holds a guest register newer than psxRegs. */
	s8 cached[POOL];
	unsigned victim, pinned;
	u8 dirty;
	/* A load's guest register when its value may go straight to its pool
	   register (ld_in, then; 0 when it is in a0) */
	u8 ld_to, ld_in;
	/* In a slow path's tail code: the load's register (sl->ld), or 0 */
	u8 ld_host;
	u32 bpc;	/* the block's pc */
	u8 hp_mask;	/* pool slots holding T1 pointers (hp) */
	u8 t1;		/* env->t1 */
	/* The end of the output, for optional code; NULL for none */
	u8 *end;
	/* GTE timing known on the straight path to this point: GS_* */
	u8 gte;
	u8 gte_lat;	/* GS_CMD: the command's cycles */
	u32 gte_pc;	/* GS_CMD: the command's pc */
	/* The same for the multiply/divide unit: md_lat is the most cycles */
	u8 md, md_lat;
	u32 md_pc;
	/* GTE busy not stored yet (bz): the command at bz_pc set it to the
	   cycle at bz_n instructions pending plus bz_lat. bz_slow: a slow
	   path since then may store it first and set the frame flag. */
	u8 bz, bz_lat, bz_slow;
	u32 bz_n, bz_pc;
};

/* GS_IDLE: a COP2 transfer ran; gteBusyCycle is at most the cycle.
   GS_CMD: a GTE command at gte_pc set it to that cycle plus gte_lat.
   For the multiply/divide unit, MFHI or MFLO and MULT or DIV. */
enum { GS_UNKNOWN, GS_IDLE, GS_CMD };

/* Branch relaxation (S1c step 3). With g->relax, a branch or jump emitted
   with offset 0 is patched later and takes the form of its mark: 0 the
   shortest (16-bit when one exists), 1 32-bit, 2 for a branch the opposite
   branch over a jump. A patch out of range raises the mark, and the block
   is emitted again. A branch is known by its emission order, checked
   against the block word it belongs to. At most two emissions use marks;
   the final one puts every branch in its longest form. Branches past
   BR_MAX have no mark. */
#define BR_MAX 1024
static EXT_RAM_BSS_ATTR struct {
	u16 at[BR_MAX];	/* halfword offset from base, in emission order */
	u8 word[BR_MAX];	/* the block word of each branch */
	u8 mark[BR_MAX];
	unsigned n;
	unsigned marked;	/* mark[] is 0 from here on */
	const u8 *base;
	u32 pc;	/* the block's pc */
	/* The target of the jump being emitted when it is already emitted */
	const u8 *back;
	u8 again;	/* a mark was raised */
	u8 lost;	/* a branch without a mark is out of range */
	u8 moved;	/* a branch is not the one of the last emission */
	u8 final;	/* the final emission */
	/* The branch being emitted is likely beyond a compressed branch's
	   reach */
	u8 far;
} rel;
/* The room-dependent choices of an emission: early loads, ff, block end */
static u32 br_choice;
/* Set when a room test took the short choice in any emission of the
   last translation */
unsigned char rv32rec_room_short;
#ifdef RV32REC_TEST
/* Test hooks: every branch in its longest form; extra emissions and final
   emissions; relaxed branches of translated blocks by form (16-bit,
   32-bit, long) */
int rv32rec_relax_long;
unsigned rv32rec_relax_passes, rv32rec_relax_final;
/* Test hook: marked emissions whose branches or room choices changed */
unsigned rv32rec_relax_changed;
/* Test hooks: branches past this many have no mark; marks rise one form
   at a time */
unsigned rv32rec_relax_marks = BR_MAX;
int rv32rec_relax_slow;
unsigned long rv32rec_relax_forms[3];
/* Each branch's form and the label it was patched to */
static u8 br_form[BR_MAX];
static const u8 *br_to[BR_MAX];
#define BR_LIMIT	rv32rec_relax_marks
#else
#define BR_LIMIT	BR_MAX
#ifdef RV32REC_T1_TEST
/* Test hook: every branch in its longest form (as with RV32REC_TEST) */
int rv32rec_relax_long;
#endif
#endif

/* Set when an emission would write past g->end: nothing is written
   there, and translate_both() drops the emission. emit_over_at is the
   first block word of the unit being emitted then (emit_unit). */
static u8 emit_over;
/* Flagless GTE commands: off for this block after a cut before a
   command's FLAG writer; the cut (translate() leaves) */
static u8 nf_off, nf_cut;
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
/* Test hooks: cut each block right before a flagless command's FLAG
   writer; translations made again for that */
int rv32rec_nf_force_cut;
unsigned rv32rec_nf_retries;
#endif
static unsigned emit_unit, emit_over_at;
unsigned rv32rec_emit_drops;

/* emit_room() past the end: output without an end takes everything */
static __attribute__((__noinline__, __cold__)) int emit_past(const struct gen *g)
{
	if (!g->end)
		return 1;
	rv32rec_room_short = 1;
	if (!emit_over)
		emit_over_at = emit_unit;
	emit_over = 1;
	return 0;
}

/* Whether n bytes at g->p are inside the output; marks the emission
   otherwise */
static inline __attribute__((always_inline)) int emit_room(struct gen *g, size_t n)
{
	if (__builtin_expect(g->end - g->p >= (ptrdiff_t)n, 1))
		return 1;
	return emit_past(g);
}

/* Instructions are stored as halfwords, so 32-bit ones may be 2-byte
   aligned. */
static inline __attribute__((always_inline)) void emit16(struct gen *g, u16 h)
{
	if (emit_room(g, 2))
		*(u16 *)g->p = h;
	g->p += 2;
}

/* A 32-bit instruction or data word */
static inline __attribute__((always_inline)) void emit32(struct gen *g, u32 w)
{
	if (emit_room(g, 4)) {
		((u16 *)g->p)[0] = w;
		((u16 *)g->p)[1] = w >> 16;
	}
	g->p += 4;
}

static u32 b_type(s32 off, int rs2, int rs1, u32 f3);

#ifdef RV32REC_TEST
#define BR_FORM(k, f)	do { if ((k) < BR_MAX) br_form[k] = (f); } while (0)
#else
#define BR_FORM(k, f)	((void)0)
#endif

/* A branch or jump to be patched, in the form of its mark */
static void emit_relaxed(struct gen *g, u32 w)
{
	unsigned k = rel.n;
	int mark = 1;
	u16 c;

	if (k < BR_LIMIT) {
		u8 word = (u8)((g->at.pc - rel.pc) / 4);

		if (word != rel.word[k])
			rel.moved = 1;
		rel.word[k] = word;
		rel.at[k] = (u16)((g->p - rel.base) / 2);
		/* A jump back takes a form that reaches its target now. */
		if (!rel.mark[k] && ((rel.back && rel.back - g->p < -2048) || rel.far)) {
			rel.mark[k] = 1;
			if (rel.marked <= k)
				rel.marked = k + 1;
		}
		mark = rel.mark[k];
#ifdef RV32REC_TEST
		br_to[k] = NULL;
#endif
	}
	rel.n++;
	if (rel.final)
		mark = 2;
	/* Only c.beqz, c.bnez and c.j exist. */
	if (!mark && g->rvc && ((w & 0x7f) == 0x6f
	    ? (c = rv32rec_rvc_compress_op(w, 0x6f))
	    : !(w & 0x01f06000) && (w >> 15 & 31) - 8 < 8
	    && (c = rv32rec_rvc_compress_op(w, 0x63)))) {
		emit16(g, c);
		BR_FORM(k, 0);
		return;
	}
	if (mark == 2 && (w & 0x7f) == 0x63) {
		/* patch() writes the jump. */
		emit32(g, (w ^ 1u << 12) | b_type(8, 0, 0, 0));
		emit32(g, 0x6f);	/* jal zero, 0 */
		BR_FORM(k, 2);
		return;
	}
	emit32(g, w);
	BR_FORM(k, 1);
}

/* A register move (ADDI, ORI or XORI with 0; ADD, SUB, OR or XOR with
   zero) as add rd, zero, rs, which has the 2-byte c.mv form; w itself
   when it is not one */
static u32 move_form(u32 w)
{
	u32 op = w & 0x7f, rd = w >> 7 & 31, f3 = w >> 12 & 7;
	u32 rs1 = w >> 15 & 31, rs2 = w >> 20 & 31, f7 = w >> 25, rs = 0;

	if (!rd || (f3 != 0 && f3 != 4 && f3 != 6))
		return w;
	if (op == 0x13 && !(w >> 20))
		rs = rs1;
	else if (op == 0x33 && (!f7 || (f7 == 0x20 && !f3)))
		rs = !rs2 ? rs1 : !rs1 && !f7 ? rs2 : 0;
	return rs ? rs << 20 | rd << 7 | 0x33 : w;
}

/* With g->rvc, a move without a 2-byte form of its own takes c.mv. */
static int emit_move(struct gen *g, u32 w)
{
	u32 m;

	if (!g->rvc || (m = move_form(w)) == w)
		return 0;
	emit16(g, rv32rec_rvc_compress_op(m, 0x33));
	return 1;
}

/* An instruction stored as is, or a move */
static noinline void emit_word(struct gen *g, u32 w)
{
	/* Only ALU forms can be moves. */
	if (((w & 0x7f) != 0x13 && (w & 0x7f) != 0x33) || !emit_move(g, w))
		emit32(g, w);
}

/* An instruction with opcode op, other than a branch, jump or JALR:
   compressed when g->rvc allows. One per opcode, so the compressor
   holds only that opcode's forms; not inlined: called from every
   emitter. */
#define EMIT_OP(name, op) \
static noinline void name(struct gen *g, u32 w) \
{ \
	u16 c; \
 \
	if (g->rvc && (c = rv32rec_rvc_compress_op(w, op))) { \
		emit16(g, c); \
		return; \
	} \
	if ((op == 0x13 || op == 0x33) && emit_move(g, w)) \
		return; \
	emit32(g, w); \
}
EMIT_OP(emit_op13, 0x13)
EMIT_OP(emit_op33, 0x33)
EMIT_OP(emit_op03, 0x03)
EMIT_OP(emit_op23, 0x23)
EMIT_OP(emit_op37, 0x37)

/* Any other instruction, through the general compressor */
static noinline void emit_plain(struct gen *g, u32 w)
{
	u16 c;

	if (g->rvc && (c = rv32rec_rvc_compress(w))) {
		emit16(g, c);
		return;
	}
	emit32(g, w);
}

/* A branch, jump or JALR; see emit(). */
static noinline void emit_jump(struct gen *g, u32 w)
{
	u32 op = w & 0x7f;
	u16 c;

	if (g->relax && ((op == 0x63 && !(w & 0xfe000f80)) || (op == 0x6f && !(w >> 12)))) {
		emit_relaxed(g, w);
		return;
	}
	if (g->rvc && op == 0x67 && (c = rv32rec_rvc_compress_op(w, 0x67))) {
		emit16(g, c);
		return;
	}
	emit32(g, w);
}

/* An instruction, compressed when g->rvc allows. Without g->relax,
   branches and direct jumps keep 4 bytes: patch() rewrites them, and branches
   with fixed offsets skip one jump. The test folds for constant words. */
static int emit_base_alu(struct gen *g, u32 w);

static inline __attribute__((always_inline)) void emit(struct gen *g, u32 w)
{
	u32 op = w & 0x7f;

	if (emit_base_alu(g, w))
		return;
	if (op == 0x63 || op == 0x6f || op == 0x67)
		emit_jump(g, w);
	else if (!rv32rec_rvc_maybe(w))
		emit_word(g, w);
	else if (op == 0x13)
		emit_op13(g, w);
	else if (op == 0x33)
		emit_op33(g, w);
	else if (op == 0x03)
		emit_op03(g, w);
	else if (op == 0x23)
		emit_op23(g, w);
	else if (op == 0x37)
		emit_op37(g, w);
	else
		emit_plain(g, w);
}

static u32 read32(const u8 *p)
{
	return ((const u16 *)p)[0] | (u32)((const u16 *)p)[1] << 16;
}

static void write32(u8 *p, u32 w)
{
	((u16 *)p)[0] = w;
	((u16 *)p)[1] = w >> 16;
}

static u32 r_type(u32 f7, int rs2, int rs1, u32 f3, int rd, u32 op)
{
	if (!f7 && !f3 && op == 0x33 && rd == rs2 && rs1) {
		rs2 = rs1;
		rs1 = rd;
	}
	return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}

/* Host tests check that each immediate fits its field; the encoders
   keep only its low bits. */
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
#define IMM_TEST
#define IMM_CHECK(c)	assert(c)
#else
#define IMM_CHECK(c)	((void)0)
#endif

static u32 i_type(s32 imm, int rs1, u32 f3, int rd, u32 op)
{
	IMM_CHECK(imm >= -2048 && imm < 2048);
	return (u32)imm << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}

static u32 s_type(s32 imm, int rs2, int rs1, u32 f3)
{
	IMM_CHECK(imm >= -2048 && imm < 2048);
	return ((u32)imm >> 5 & 0x7f) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12
		| ((u32)imm & 0x1f) << 7 | 0x23;
}

static u32 b_type(s32 off, int rs2, int rs1, u32 f3)
{
	u32 o = off;

	IMM_CHECK(off >= -4096 && off < 4096 && !(off & 1));
	return (o >> 12 & 1) << 31 | (o >> 5 & 0x3f) << 25 | rs2 << 20 | rs1 << 15
		| f3 << 12 | (o >> 1 & 0xf) << 8 | (o >> 11 & 1) << 7 | 0x63;
}

static u32 j_type(s32 off, int rd)
{
	u32 o = off;

	IMM_CHECK(off >= -(1 << 20) && off < 1 << 20 && !(off & 1));
	return (o >> 20 & 1) << 31 | (o >> 1 & 0x3ff) << 21 | (o >> 11 & 1) << 20
		| (o >> 12 & 0xff) << 12 | rd << 7 | 0x6f;
}

#ifdef IMM_TEST
static u32 u_type(u32 v, int rd, u32 op)
{
	IMM_CHECK(!(v & 0xfff));
	return (v & 0xfffff000u) | rd << 7 | op;
}

static int shamt(int i)
{
	IMM_CHECK(i >= 0 && i < 32);
	return i;
}
#else
#define u_type(v, rd, op)	(((u32)(v) & 0xfffff000u) | (rd) << 7 | (op))
#define shamt(i)	(i)
#endif

#define ADD(rd, a, b)	r_type(0x00, b, a, 0, rd, 0x33)
#define SUB(rd, a, b)	r_type(0x20, b, a, 0, rd, 0x33)
#define SLL(rd, a, b)	r_type(0x00, b, a, 1, rd, 0x33)
#define SLT(rd, a, b)	r_type(0x00, b, a, 2, rd, 0x33)
#define SLTU(rd, a, b)	r_type(0x00, b, a, 3, rd, 0x33)
#define XOR(rd, a, b)	r_type(0x00, b, a, 4, rd, 0x33)
#define SRL(rd, a, b)	r_type(0x00, b, a, 5, rd, 0x33)
#define SRA(rd, a, b)	r_type(0x20, b, a, 5, rd, 0x33)
#define OR(rd, a, b)	r_type(0x00, b, a, 6, rd, 0x33)
#define AND(rd, a, b)	r_type(0x00, b, a, 7, rd, 0x33)
#define MUL(rd, a, b)	r_type(0x01, b, a, 0, rd, 0x33)
#define MULH(rd, a, b)	r_type(0x01, b, a, 1, rd, 0x33)
#define MULHU(rd, a, b)	r_type(0x01, b, a, 3, rd, 0x33)
#define DIV(rd, a, b)	r_type(0x01, b, a, 4, rd, 0x33)
#define DIVU(rd, a, b)	r_type(0x01, b, a, 5, rd, 0x33)
#define REM(rd, a, b)	r_type(0x01, b, a, 6, rd, 0x33)
#define REMU(rd, a, b)	r_type(0x01, b, a, 7, rd, 0x33)
#define CLZ(rd, a)	i_type(0x600, a, 1, rd, 0x13)
#define MIN(rd, a, b)	r_type(0x05, b, a, 4, rd, 0x33)
#define MAX(rd, a, b)	r_type(0x05, b, a, 6, rd, 0x33)
/* Zba and Zbb */
#define SH2ADD(rd, a, b)	r_type(0x10, b, a, 4, rd, 0x33)
#define ANDN(rd, a, b)	r_type(0x20, b, a, 7, rd, 0x33)
#define SEXT_H(rd, a)	i_type(0x605, a, 1, rd, 0x13)
#define ZEXT_H(rd, a)	r_type(0x04, 0, a, 4, rd, 0x33)
#define ADDI(rd, a, i)	i_type(i, a, 0, rd, 0x13)
#define SLTI(rd, a, i)	i_type(i, a, 2, rd, 0x13)
#define SLTIU(rd, a, i)	i_type(i, a, 3, rd, 0x13)
#define XORI(rd, a, i)	i_type(i, a, 4, rd, 0x13)
#define ORI(rd, a, i)	i_type(i, a, 6, rd, 0x13)
#define ANDI(rd, a, i)	i_type(i, a, 7, rd, 0x13)
#define SLLI(rd, a, i)	i_type(shamt(i), a, 1, rd, 0x13)
#define SRLI(rd, a, i)	i_type(shamt(i), a, 5, rd, 0x13)
#define SRAI(rd, a, i)	i_type(0x400 | shamt(i), a, 5, rd, 0x13)
#define LB(rd, a, i)	i_type(i, a, 0, rd, 0x03)
#define LH(rd, a, i)	i_type(i, a, 1, rd, 0x03)
#define LW(rd, a, i)	i_type(i, a, 2, rd, 0x03)
#define LBU(rd, a, i)	i_type(i, a, 4, rd, 0x03)
#define LHU(rd, a, i)	i_type(i, a, 5, rd, 0x03)
#define SW(rs, a, i)	s_type(i, rs, a, 2)
#define SH(rs, a, i)	s_type(i, rs, a, 1)
#define SB(rs, a, i)	s_type(i, rs, a, 0)
#define BEQ(a, b, off)	b_type(off, b, a, 0)
#define BNE(a, b, off)	b_type(off, b, a, 1)
#define BLT(a, b, off)	b_type(off, b, a, 4)
#define BGE(a, b, off)	b_type(off, b, a, 5)
#define BLTU(a, b, off)	b_type(off, b, a, 6)
#define BGEU(a, b, off)	b_type(off, b, a, 7)
#define JAL(rd, off)	j_type(off, rd)
#define JALR(rd, a, i)	i_type(i, a, 0, rd, 0x67)
#define LUI(rd, v)	u_type(v, rd, 0x37)
#define AUIPC(rd, v)	u_type(v, rd, 0x17)
#define NOP		ADDI(X0, X0, 0)
#define C_NOP		0x0001

/* Lower donor bit-manipulation ops for the original P4 instruction set.
   Use the real ABI stack only to preserve a temporary across a sequence. */
static int emit_base_alu(struct gen *g, u32 w)
{
	unsigned op = w & 127, f3 = w >> 12 & 7, f7 = w >> 25;
	int d = w >> 7 & 31, a = w >> 15 & 31, b = w >> 20 & 31;
	int t = T6;
	if (op == 0x33 && f7 == 5 && (f3 == 4 || f3 == 6)) {
		/* Put the first candidate in d, then skip the replacement
		   when it wins. Keep the second operand intact if d aliases it. */
		if (d == b) {
			b = a;
			a = d;
		}
		if (d != a)
			emit_op13(g, ADDI(d, a, 0));
		emit32(g, f3 == 4 ? BLT(a, b, 8) : BGE(a, b, 8));
		emit32(g, ADDI(d, b, 0));
		return 1;
	}
	if ((op == 0x33 && f7 == 4 && f3 == 4 && !b)
	    || (op == 0x13 && f7 == 0x30 && f3 == 1 && b == 5)) {
		emit32(g, SLLI(d, a, 16));
		emit32(g, op == 0x33 ? SRLI(d, d, 16) : SRAI(d, d, 16));
		return 1;
	}
	int shadd = op == 0x33 && f7 == 0x10 && f3 == 4;
	int andn = op == 0x33 && f7 == 0x20 && f3 == 7;
	int clz = op == 0x13 && f7 == 0x30 && f3 == 1 && b == 0;
	if (!shadd && !andn && !clz)
		return 0;
	/* Reuse the output when the second instruction still has its input. */
	if (shadd && d && d != b) {
		emit32(g, SLLI(d, a, 2));
		emit32(g, ADD(d, d, b));
		return 1;
	}
	if (andn && d && d != a) {
		emit32(g, XORI(d, b, -1));
		emit32(g, AND(d, a, d));
		return 1;
	}
	while (t == d || t == a || t == b)
		t--;
	emit32(g, ADDI(CSP, CSP, -16));
	emit32(g, SW(t, CSP, 0));
	if (shadd) {
		emit32(g, SLLI(t, a, 2));
		emit32(g, ADD(d, t, b));
	} else if (andn) {
		emit32(g, XORI(t, b, -1));
		emit32(g, AND(d, a, t));
	} else {
		emit32(g, ADDI(t, a, 0));
		emit32(g, ADDI(d, X0, 32));
		emit32(g, BEQ(t, X0, 24));
		emit32(g, ADDI(d, X0, 0));
		emit32(g, BLT(t, X0, 16));
		emit32(g, ADDI(d, d, 1));
		emit32(g, SLLI(t, t, 1));
		emit32(g, JAL(X0, -12));
	}
	emit32(g, LW(t, CSP, 0));
	emit32(g, ADDI(CSP, CSP, 16));
	return 1;
}

/* Moves sp by n bytes in generated code; state offsets follow. */
static void sp_move(struct gen *g, int n)
{
	emit(g, ADDI(SP, SP, n));
	sp_push -= n;
}

static int fits12(s32 v)
{
	return v >= -2048 && v < 2048;
}

static void li(struct gen *g, int rd, u32 v)
{
	s32 lo = (s32)(v << 20) >> 20;
	u32 hi = v - (u32)lo;

	if (hi) {
		emit(g, LUI(rd, hi));
		if (lo)
			emit(g, ADDI(rd, rd, lo));
	} else
		emit(g, ADDI(rd, X0, lo));
}

/* rd = a without its low part lo, when lo + size stays in a 12-bit
   offset; returns lo. Otherwise rd = a and returns 0. */
static s32 li_base(struct gen *g, int rd, u32 a, u32 size)
{
	s32 lo = (s32)(a << 20) >> 20;

	if (a - (u32)lo && lo + (s32)size <= 2048) {
		emit(g, LUI(rd, a - (u32)lo));
		return lo;
	}
	li(g, rd, a);
	return 0;
}

#define RET(reason, branch)	((RV32REC_X_##reason) << 1 | (branch))

#ifdef RV32REC_TEST
struct rv32_meta *rv32rec_meta;
#endif
/* Whether the exit being written leaves a step block's runtime load in
   the slots, for leave_note() */
static u8 rv32rec_dyn;

/* Records an exit for tests. */
static void leave_note(int pc, u32 target, u32 next, int fixed, int dload,
	int ret, int link)
{
#ifdef RV32REC_TEST
	struct rv32_meta *m = rv32rec_meta;
	struct rv32_leave *l;

	if (!m || m->nleave >= sizeof(m->leave) / sizeof(m->leave[0]))
		return;
	l = &m->leave[m->nleave++];
	l->target = target;
	l->next = next;
	l->pc = pc;
	l->fixed = fixed;
	l->dload = dload;
	l->ret = ret;
	l->link = link;
	l->ddyn = rv32rec_dyn;
#else
	(void)pc; (void)target; (void)next; (void)fixed; (void)dload;
	(void)ret; (void)link;
#endif
}

/* Records the ready load of the last exit for tests. */
static void leave_ready(int reg)
{
#ifdef RV32REC_TEST
	if (rv32rec_meta && rv32rec_meta->nleave)
		rv32rec_meta->leave[rv32rec_meta->nleave - 1].dready = reg;
#else
	(void)reg;
#endif
}

/* Records a site for tests. */
static void site_note(int kind, const struct rv32_site *st)
{
#ifdef RV32REC_TEST
	struct rv32_meta *m = rv32rec_meta;

	if (!m || m->nsite >= sizeof(m->site) / sizeof(m->site[0]))
		return;
	m->site[m->nsite].kind = kind;
	m->site[m->nsite].st = *st;
	m->nsite++;
#else
	(void)kind; (void)st;
#endif
}

/* Leaves through the shared exit with ret in a0. */
static void flush_side(struct gen *g);

/* Each entry (including nested HLE callbacks) owns its exit address.
   Only dispatcher exits pay for the load. Linked blocks keep guest t0. */
#define FRAME_EXIT 56
static void dispatcher_exit(struct gen *g)
{
	emit(g, LW(T0, CSP, FRAME_EXIT));
	emit(g, JALR(X0, T0, 0));
}

static void exit_now(struct gen *g, int ret)
{
	flush_side(g);
	emit(g, ADDI(A0, X0, ret));
	dispatcher_exit(g);
}

static void fixed_store(struct gen *g);
static void fixed_load(struct gen *g);
static void patch(u8 *site, const u8 *target);

#define HEAD_EXIT_BYTES 12
/* The head exit that always leaves, before the island exit: the due
   exit of blocks at the pcs that end a callback (stop_pc()) */
#define LEAVE_EXIT_BYTES 12
/* The exit of a due check inside a block (due_island()), before it */
#define ISLAND_EXIT_BYTES 12

/* s2 keeps a branch decision or target across helper calls. s3 counts
   instructions not yet added to the cycle count (or ticks: struct
   rv32rec_tick); s4 is the count at which an event is due. */
static const u8 stub_saved[] = { RA, T2, S1, S2, S3, S4, S5, S6, S7, S8, S9, S10, SP };

/* The entry frame on the caller's stack: the registers above. The slots
   below psxRegs (offsets from sp): the caller's sp, the counts from which
   the GTE and the multiply/divide unit cannot stall (rv32rec_enter's tg
   and tm; higher values only send checks to the full test) and two T1
   words. */
#define FRAME_SIZE	64
/* x31 over a C call from code with sp unmoved, in the entry frame */
#define FRAME_RET	60
#define FRAME_CSP	(0 + sp_push)
#define FRAME_TG	(4 + sp_push)
#define FRAME_TM	(8 + sp_push)
#define FRAME_HP0	(12 + sp_push)
#define FRAME_HP1	(16 + sp_push)
/* Set by a slow path that stored a pending GTE busy cycle */
#define FRAME_BZ	(20 + sp_push)
/* T1 pointers kept over a call (hp_save(), slow_call()), HP_MAX words each.
   Calls to shared routines need sp unmoved. */
#define FRAME_HPA	(24 + sp_push)
#define FRAME_SLA	(44 + sp_push)

_Static_assert(4 * sizeof(stub_saved) <= FRAME_EXIT && FRAME_EXIT + 4 <= FRAME_RET, "entry frame overlap");


/* The entry up to the jump to the body: FRAME_EXIT points to the exit after the
   jump, with the head exit HEAD_EXIT_BYTES, the island exit
   ISLAND_EXIT_BYTES and the leave exit LEAVE_EXIT_BYTES more before it. */
static cold_gen void stub_entry(struct gen *g, const struct rv32rec_env *env)
{
	emit(g, ADDI(CSP, CSP, -FRAME_SIZE));
	for (unsigned k = 0; k < sizeof(stub_saved); k++)
		emit(g, SW(stub_saved[k], CSP, 4 * k));
	/* With ticks, the entry's s3 is a5 (rv32rec_enter) */
	if (env && env->tick_live)
		emit(g, ADDI(S3, T1, 0));
	emit(g, ADDI(T1, CSP, 0));
	emit(g, ADDI(SP, A0, -STATE_K));
	emit(g, SW(T1, SP, FRAME_CSP));
	emit(g, SW(C3, SP, FRAME_TG));
	emit(g, SW(T0, SP, FRAME_TM));	/* a4 */
	fixed_load(g);
	if (env)
		li(g, RAM_BASE, (u32)env->ram - 0x80000000u);
	else {
		emit(g, LW(RAM_BASE, S0, OFF(ptrs.psxM)));
		emit(g, LUI(RAM_LIMIT, 0x80000000u));
		emit(g, ADD(RAM_BASE, RAM_BASE, RAM_LIMIT));
	}
	emit(g, LUI(RAM_LIMIT, 0x80200000u));
	emit(g, LUI(P1, SPAD_TAG));
	if (!env || !env->tick_live)
		emit(g, ADDI(S3, X0, 0));
	emit(g, ADDI(S4, C2, 0));
	emit32(g, AUIPC(T1, 0));
	emit32(g, ADDI(T1, T1, 16 + LEAVE_EXIT_BYTES + ISLAND_EXIT_BYTES + HEAD_EXIT_BYTES));
	emit32(g, SW(T1, CSP, FRAME_EXIT));
	emit32(g, JALR(X0, A1, 0));
}

/* Callback boundary checks; fixed stop PCs use the leave exit. */
static cold_gen void cb_checks(struct gen *g, const struct rv32rec_env *env,
	u8 **stop, unsigned *n)
{
	s32 lo = li_base(g, A0, env->cb, sizeof(struct rv32rec_cb));
	u8 *go;

	emit(g, LW(T2, A0, lo + offsetof(struct rv32rec_cb, last)));
	go = g->p;
	emit(g, BEQ(S3, T2, 0));
	/* psxBiosSoftcallEnded() */
	emit(g, LW(T2, S0, GPR(26)));
	stop[(*n)++] = g->p;
	emit(g, BEQ(T1, T2, 0));
	emit(g, LW(T2, A0, lo + offsetof(struct rv32rec_cb, budget)));
	stop[(*n)++] = g->p;
	emit(g, BGE(S3, T2, 0));
	emit(g, LW(T2, A0, lo + offsetof(struct rv32rec_cb, left)));
	stop[(*n)++] = g->p;
	emit(g, BGE(X0, T2, 0));
	emit(g, ADDI(T2, T2, -1));
	emit(g, SW(T2, A0, lo + offsetof(struct rv32rec_cb, left)));
	emit(g, SW(S3, A0, lo + offsetof(struct rv32rec_cb, last)));
	patch(go, g->p);
	emit(g, JALR(X0, T0, RV32REC_BODY - RV32REC_CHECK));
}

size_t rv32rec_resume_body, rv32rec_resume_save;

cold_gen size_t rv32rec_stub(void *out, const struct rv32rec_env *env, size_t *cb_entry)
{
	struct gen g = { .p = out, .base = out, .rvc = env ? env->rvc : 0 };
	u8 *island_exit, *head_exit, *leave_to, *exit, *site, *head, *leave, *stop[10], *isave;
	unsigned k, n = 0;

	sp_push = 0;
	stub_entry(&g, env);
	/* The leave exit: the head exit's code */
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	leave = g.p;
	emit32(&g, JAL(X0, 0));
	emit32(&g, NOP);
	/* An island leaves t0 pointing just after its jump, 12 bytes after its
	   pc word. */
	island_exit = g.p;
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	isave = g.p;
	emit32(&g, JAL(X0, 0));
	emit32(&g, NOP);
	/* A head check leaves t0 pointing just after its due jump. */
	head_exit = g.p;
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	patch(leave, g.p);
	leave_to = g.p;
	emit32(&g, SW(T1, S0, OFF(pc)));
	emit32(&g, ADDI(A0, X0, RET(DUE, 1)));
	exit = g.p;
	/* Guest values first, then the caller's registers */
	fixed_store(&g);
	emit(&g, ADDI(A1, S3, 0));
	for (k = 0; k < sizeof(stub_saved); k++)
		emit(&g, LW(stub_saved[k], CSP, 4 * k));
	emit(&g, ADDI(CSP, CSP, FRAME_SIZE));
	emit(&g, JALR(X0, RA, 0));
	/* An island exit keeps the pool, s2 and t0 (the island's jump, the
	   resume token) at the bottom of the area under sp */
	patch(isave, g.p);
	rv32rec_resume_save = g.p - (u8 *)out;
	for (k = 0; k < POOL; k++)
		emit(&g, SW(pool[k], SP, (int)RV32REC_RESUME_AT + 4 * (int)k));
	emit(&g, SW(S2, SP, (int)RV32REC_RESUME_AT + 4 * (int)POOL));
	emit(&g, SW(T0, SP, (int)RV32REC_RESUME_AT + 4 * (int)POOL + 4));
	emit32(&g, JAL(X0, 0));
	patch(g.p - 4, leave_to);
	/* The resume body: the registers back, then the island's jump */
	rv32rec_resume_body = g.p - (u8 *)out;
	for (k = 0; k < POOL; k++)
		emit(&g, LW(pool[k], SP, (int)RV32REC_RESUME_AT + 4 * (int)k));
	emit(&g, LW(S2, SP, (int)RV32REC_RESUME_AT + 4 * (int)POOL));
	emit(&g, LW(T0, SP, (int)RV32REC_RESUME_AT + 4 * (int)POOL + 4));
	emit(&g, SW(X0, SP, (int)RV32REC_RESUME_AT + 4 * (int)POOL + 4));
	emit32(&g, JALR(X0, T0, 0));
	*cb_entry = 0;
	if (!env || !env->cb)
		return g.p - (u8 *)out;

	/* The callback entry: its island and head exits go on into the next
	   unit (see struct rv32rec_cb); other exits are the ones above. */
	*cb_entry = g.p - (u8 *)out;
	stub_entry(&g, env);
	/* The leave exit leaves as in the main entry. */
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	emit32(&g, JAL(X0, 0));
	patch(g.p - 4, leave_to);
	emit32(&g, NOP);
	/* From an island: t0 - 3 is odd, and jalr to t0 + 4 lands on the
	   island's jump. */
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	emit32(&g, ADDI(T0, T0, -3));
	site = g.p;
	emit32(&g, JAL(X0, 0));
	emit32(&g, LW(T1, T0, -RV32REC_CHECK));
	head = g.p;
	emit32(&g, JAL(X0, 0));
	emit32(&g, NOP);
	emit(&g, JAL(X0, 0));
	patch(g.p - 4, exit);
	/* Fixed stop PCs enter the leave exit directly. */
	patch(site, g.p);
	patch(head, g.p);
	cb_checks(&g, env, stop, &n);
	while (n)
		patch(stop[--n], g.p);
	emit(&g, ANDI(T2, T0, 1));
	site = g.p;
	emit(&g, BEQ(T2, X0, 0));
	emit(&g, ADDI(T0, T0, 3));
	emit(&g, JAL(X0, 0));
	patch(g.p - 4, island_exit);
	patch(site, g.p);
	emit(&g, JAL(X0, 0));
	patch(g.p - 4, head_exit);
	return g.p - (u8 *)out;
}

/* Set when a branch target is out of range; the block is dropped. */
static int patch_failed;

/* The layout of the inline alternate paths, with long forms to the block
   tail (an opposite branch over a jump) and no relaxation */
static u8 tail_far;
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
/* Test hook: that layout */
int rv32rec_tail_far;
#endif

/* The index of the relaxed branch at site, or -1 */
static int br_find(const u8 *site)
{
	unsigned lo = 0, n = rel.n < BR_LIMIT ? rel.n : BR_LIMIT, hi = n, h;

	if (site < rel.base)
		return -1;
	h = (unsigned)((site - rel.base) / 2);
	while (lo < hi) {
		unsigned mid = (lo + hi) / 2;

		if (rel.at[mid] < h)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < n && rel.at[lo] == h ? (int)lo : -1;
}

/* The relaxed branch at site needs at least form mark; the block fails. */
static void relax_raise(const u8 *site, int mark)
{
	int k = br_find(site);

	patch_failed = 1;
	if (k >= 0 && rel.mark[k] < mark) {
#ifdef RV32REC_TEST
		if (rv32rec_relax_slow)
			mark = rel.mark[k] + 1;
#endif
		rel.mark[k] = mark;
		if (rel.marked <= (unsigned)k)
			rel.marked = k + 1;
		rel.again = 1;
	} else
		rel.lost = 1;
}

#ifdef RV32REC_TEST
static s32 sext32(u32 v, unsigned bits)
{
	return (s32)(v << (32 - bits)) >> (32 - bits);
}

/* The target of the relaxed branch at p in form f (BR_FORM) */
static const u8 *br_target(const u8 *p, int f)
{
	u32 w;

	if (f == 0)
		w = rv32rec_rvc_expand(*(const u16 *)p);
	else {
		if (f == 2)
			p += 4;
		w = read32(p);
	}
	if ((w & 0x7f) == 0x6f)
		return p + sext32((w >> 31) << 20 | (w >> 21 & 0x3ff) << 1
			| (w >> 20 & 1) << 11 | (w >> 12 & 0xff) << 12, 21);
	return p + sext32((w >> 31) << 12 | (w >> 25 & 0x3f) << 5 | (w >> 8 & 15) << 1
		| (w >> 7 & 1) << 11, 13);
}
#endif

/* Sets the target of a compressed or full-width branch or jump. */
static void patch(u8 *site, const u8 *target)
{
	u16 c;
	u32 w;
	ptrdiff_t off;

	if (emit_over)
		return;
	c = *(const u16 *)site;
#ifdef RV32REC_TEST
	int k = br_find(site);

	if (k >= 0)
		br_to[k] = target;
#endif

	if ((c & 3) != 3) {
		/* c.beqz, c.bnez or c.j of a relaxed branch. The distance is
		   checked before it is encoded: the encoders keep only its low
		   bits. */
		off = target - site;
		if (c >> 13 == 5 || c >> 13 == 1) {
			/* c.j, or c.jal: as before, the patched form is c.j */
			if (off >= -2048 && off < 2048)
				*(u16 *)site = (u16)(5u << 13 | (off >> 11 & 1) << 12
					| (off >> 4 & 1) << 11 | (off >> 8 & 3) << 9
					| (off >> 10 & 1) << 8 | (off >> 6 & 1) << 7
					| (off >> 7 & 1) << 6 | (off >> 1 & 7) << 3
					| (off >> 5 & 1) << 2 | 1);
			else
				relax_raise(site, 1);
		} else {
			/* c.beqz or c.bnez: f3 and rs1' kept */
			if (off >= -256 && off < 256)
				*(u16 *)site = (u16)((c & 0xe380) | (off >> 8 & 1) << 12
					| (off >> 3 & 3) << 10 | (off >> 6 & 3) << 5
					| (off >> 1 & 3) << 3 | (off >> 5 & 1) << 2 | 1);
			else
				relax_raise(site, off >= -4096 && off < 4096 ? 1 : 2);
		}
		return;
	}
	w = read32(site);
	if (w == ((w & 0x01fff07f) | b_type(8, 0, 0, 0)) && read32(site + 4) == 0x6f) {
		/* The long form: the jump after the opposite branch */
		site += 4;
		w = 0x6f;
	}
	off = target - site;
	if ((w & 0x7f) == 0x6f) {
		if (off < -(1 << 20) || off >= 1 << 20) {
			patch_failed = 1;
#ifdef IMM_TEST
			/* The block fails: no encoding */
			return;
#endif
		}
		w = j_type(off, w >> 7 & 31);
	} else {
		if (off < -4096 || off >= 4096) {
			relax_raise(site, 2);
#ifdef IMM_TEST
			return;
#endif
		}
		w = b_type(off, 0, 0, 0) | (w & 0x01fff07f);
	}
	write32(site, w);
}

/* A jump to target, which is already emitted */
static void emit_back(struct gen *g, const u8 *target)
{
	u8 *site = g->p;

	rel.back = target;
	emit(g, JAL(X0, 0));
	rel.back = NULL;
	patch(site, target);
}

void rv32rec_link(void *slot, u32 slot_addr, u32 target_addr)
{
	s32 off = target_addr - slot_addr;
	s32 lo = (s32)(target_addr << 20) >> 20;

	if (off >= -(1 << 20) && off < (1 << 20)) {
		write32(slot, JAL(X0, off));
		write32((u8 *)slot + 4, NOP);
	} else {
		write32(slot, LUI(T0, target_addr - (u32)lo));
		write32((u8 *)slot + 4, JALR(X0, T0, lo));
	}
}

void rv32rec_link_rvc(void *slot, u32 slot_addr, u32 target_addr)
{
	s32 off = target_addr - slot_addr;

	if (off >= -2048 && off < 2048) {
		write32(slot, rv32rec_rvc_compress_op(JAL(X0, off), 0x6f) | (u32)C_NOP << 16);
		write32((u8 *)slot + 4, NOP);
	} else
		rv32rec_link(slot, slot_addr, target_addr);
}

void rv32rec_jrc_way(void *way, u32 pc)
{
	s32 lo = (s32)(pc << 20) >> 20;

	write32(way, LUI(T0, pc - (u32)lo));
	write32((u8 *)way + 4, ADDI(T0, T0, lo));
}

void rv32rec_jrc_open(void *gate)
{
	write32(gate, NOP);
}

/* The target of a 4-byte conditional branch at p, else NULL */
static const u8 *b_dest(const u8 *p)
{
	u32 v = read32(p);
	s32 off;

	if ((v & 3) != 3 || (v & 0x7f) != 0x63)
		return NULL;
	off = (s32)(((v >> 31 << 12) | (v >> 25 & 0x3f) << 5 | (v >> 8 & 15) << 1
		| (v >> 7 & 1) << 11) << 19) >> 19;
	return p + off;
}

int rv32rec_branch_to(void *br, u32 br_addr, u32 target_addr, u32 *w)
{
	s32 off = target_addr - br_addr;
	u32 v = read32(br);

	assert((v & 0x7f) == 0x63);
	if (off < -4096 || off >= 4096 || (off & 1))
		return 0;
	v = b_type(off, v >> 20 & 31, v >> 15 & 31, v >> 12 & 7);
	if (w)
		*w = v;
	else
		write32(br, v);
	return 1;
}

void rv32rec_unlink(void *slot)
{
	write32(slot, NOP);
	write32((u8 *)slot + 4, NOP);
}

void rv32rec_step_gate(void *gate, unsigned prepare, int open)
{
	write32(gate, open ? NOP : JAL(X0, prepare + RV32REC_SLOT));
}

/* Upper bounds for exit_slot(), an overflow exit and a slow access in
   blocks. An overflow exit is up to 21 instructions (in a slot; one
   outside a slot with a pending load commit is 13), a slow store exit up
   to 27 plus the pool reloads with a pending load publish. A step block,
   with its runtime load commits (33 instructions each), is emitted in
   STEP_BYTES; one that needs more is not made. */
#define EXIT_BYTES 40
#define TRAP_BYTES (120 + 4 * POOL)
#define SLOW_BYTES (192 + 8 * POOL + 8 + 16 * HP_MAX + 4)
#define DUE_BYTES 28
/* The selection of a fused branch: two due exits, the branch and jump to
   them */
#define SEL_BYTES (2 * DUE_BYTES + 16)
#define STEP_BYTES (4 * RV32REC_INSN_ROOM)
/* A JR or JALR code cache of w ways: per way 24 (li, bne, link slot,
   jump), the gate 6, the training exit 30 and the descriptor 14 */
#define JRC_BYTES(w) (24 * (w) + 50)

/* Set while the exit_slot() being written follows a passed due check
   with the same s3 and s4 */
static int exit_checked;

/* Exits with pc = target through a link slot. After a guest branch, the
   link enters the target at its event check, or at its body when
   exit_checked: the check would test the same values again. */
static void exit_slot(struct gen *g, u32 target, int branch)
{
	struct rv32rec_exit *e;

	flush_side(g);
	leave_note(RV32_PC_CONST, target, 0, RV32_FX_HOST, 0,
		branch ? RET(BRANCH, 1) : RET(CUT, 0),
		target != g->env->bios_check && g->exits != NULL);
	/* The dispatcher runs the HLE vsync check. */
	if (target != g->env->bios_check && g->exits) {
		e = &g->exits[g->nexits++];
		e->slot = g->p - g->base;
		e->target = target;
		e->check = branch && !exit_checked;
		e->prepare = 0;
		e->branch = 0;
		emit32(g, NOP);
		emit32(g, NOP);
	}
	/* The shared tail reads the target from the word after the call
	   (aligned for lw) */
	const struct rv32rec_env *env = g->env;
	uintptr_t fn = env->exit_tail[!branch];

	if (fn) {
		u32 at, to;

		if ((uintptr_t)g->p & 2)
			emit16(g, C_NOP);
		at = env->code_seen + (u32)((uintptr_t)g->p - env->code_host);
		to = env->copy + (u32)(fn - env->shared);
		if (!g->build && env->copy && fn - env->shared < env->shared_size
		    && (s32)(to - at) >= -(1 << 20) && (s32)(to - at) < (1 << 20))
			emit32(g, JAL(RA, to - at));
		else {
			s32 lo = (s32)((u32)fn << 20) >> 20;

			emit32(g, LUI(RA, (u32)fn - (u32)lo));
			emit32(g, ADDI(RA, RA, lo));
			emit32(g, JALR(RA, RA, 0));
		}
		if (emit_room(g, 4))
			write32(g->p, target);
		g->p += 4;
		return;
	}
	li(g, T0, target);
	emit(g, SW(T0, S0, OFF(pc)));
	emit(g, ADDI(A0, X0, branch ? RET(BRANCH, 1) : RET(CUT, 0)));
	dispatcher_exit(g);
}

/* The due exit of site as an island: pc word, then the island exit,
   which leaves with pc = target, or in a callback may go on to back, the
   jump that continues the code (rv32rec_stub). */
static void due_island(struct gen *g, u8 *site, u32 target, u8 *back)
{
	if ((uintptr_t)g->p & 2)
		emit16(g, C_NOP);
	if (emit_room(g, 4))
		write32(g->p, target);
	g->p += 4;
	patch(site, g->p);
	emit32(g, LW(T0, CSP, FRAME_EXIT));
	emit32(g, JALR(T0, T0, -(ISLAND_EXIT_BYTES + HEAD_EXIT_BYTES
		+ (g->env->cb && (target == 0x80001000 || target == 0x80000080)
			? LEAVE_EXIT_BYTES : 0))));
	emit_back(g, back);
}

static u8 *cond_branch(struct gen *g, u32 code, int x, int y, int taken);

/* The due exits of a fused branch: the due check goes on to the exit of
   target or next as the condition goes; each continues at its side.
   dest is where the branch goes: its label or deferred exit. */
static void sel_island(struct gen *g, struct due *d, u8 *dest)
{
	u8 *t, *n;

	patch(d->site, g->p);
	t = cond_branch(g, d->code, d->x, d->y, 1);
	n = g->p;
	emit(g, JAL(X0, 0));
	due_island(g, t, d->target, dest);
	due_island(g, n, d->next, d->nt);
}

/* Slow paths, traps and due exits of one block. A word adds at most two
   slow paths (a T1 guard and its access), one trap and, for a branch, two
   due exits; translate() stops before a step (at most two words) that
   could overflow them. */
#define SLOWS_MAX	(2 * RV32REC_BLOCK_INSNS)
#define TRAPS_MAX	RV32REC_BLOCK_INSNS
#define DUES_MAX	(2 * RV32REC_BLOCK_INSNS + 2)
#ifdef RV32REC_T1_TEST
unsigned rv32rec_slows_cap = SLOWS_MAX;
#define SLOWS_CAP	rv32rec_slows_cap
#else
#define SLOWS_CAP	SLOWS_MAX
#endif

/* Exits to the dispatcher with pc = target when an event is due or target
   is the HLE vsync check. Otherwise jumps over the exit; returns that
   jump for patching, or NULL when the exit is unconditional. With fall,
   the code after the check is target's: no jump, NULL. */
static u8 *exit_if_due(struct gen *g, u32 target, int fall)
{
	u8 *due, *j;

	if (target != g->env->bios_check && !tail_far) {
		/* The due exit is in the tail. */
		struct due *d;

		assert(g->ndue < DUES_MAX);
		d = &g->due[g->ndue++];

		d->site = g->p;
		d->target = target;
		d->sel = 0;
		emit(g, BGE(S3, S4, 0));
		j = g->p;
		d->back = j;
		if (!fall)
			emit(g, JAL(X0, 0));
		leave_note(RV32_PC_CONST, target, 0, RV32_FX_HOST, 0, RET(DUE, 1), 0);
		return fall ? NULL : j;
	}
	leave_note(RV32_PC_CONST, target, 0, RV32_FX_HOST, 0, RET(DUE, 1), 0);
	if (target != g->env->bios_check) {
		due = g->p;
		emit(g, BGE(S3, S4, 0));
		j = g->p;
		emit(g, JAL(X0, 0));
		due_island(g, due, target, j);
		return j;
	}
	li(g, T0, target);
	emit(g, SW(T0, S0, OFF(pc)));
	exit_now(g, RET(DUE, 1));
	return NULL;
}

/* Exits to the dispatcher with pc = target and a delay slot load to
   register dload pending, or none. */
static inline __attribute__((always_inline)) void exit_pc(struct gen *g, u32 target, int ret,
	int dload)
{
	leave_note(RV32_PC_CONST, target, 0, RV32_FX_HOST, dload, ret, 0);
	li(g, T0, target);
	emit(g, SW(T0, S0, OFF(pc)));
	exit_now(g, ret);
}

/* Whether pc ends a callback at a unit boundary, other than k0
   (psxBiosSoftcallEnded()): its block leaves from the head check. */
static int stop_pc(const struct rv32rec_env *env, u32 pc)
{
	return env->cb && (pc == 0x80001000 || pc == 0x80000080);
}

/* Writes the fixed block head; see RV32REC_CHECK and RV32REC_BODY. */
static void head(struct gen *g, u32 pc)
{
	int stop = stop_pc(g->env, pc);

	if (emit_room(g, 4))
		write32(g->p, pc);
	g->p += 4;
	leave_note(RV32_PC_CONST, pc, 0, RV32_FX_HOST, 0, RET(DUE, 1), 0);
	/* Reuse the old padding word: the check and body offsets stay fixed. */
	emit32(g, LW(T0, CSP, FRAME_EXIT));
	emit32(g, JALR(T0, T0, stop
		? -(LEAVE_EXIT_BYTES + ISLAND_EXIT_BYTES + HEAD_EXIT_BYTES) : -HEAD_EXIT_BYTES));
	emit32(g, BGE(S3, S4, 4 - RV32REC_CHECK));
}

/* n instructions as s3 counts them: ticks with env->tick */
static inline u32 tk(const struct gen *g, u32 n)
{
	return g->env->tick ? n * g->env->tick_st : n;
}

/* Adds n instructions to s3. */
static void flush_cycles(struct gen *g, unsigned n)
{
	if (!n)
		return;
	/* A pending busy cycle is stored first (busy_store()). */
	assert(!g->bz);
	n = tk(g, n);
	if (fits12(n))
		emit(g, ADDI(S3, S3, n));
	else {
		li(g, T1, n);
		emit(g, ADD(S3, S3, T1));
	}
}

static int busy_live(const struct gen *g);
static void busy_store(struct gen *g);
static void busy_store_site(struct gen *g, const struct rv32_site *st, int call);

/* Sets st to the current instruction, reached in phase with pending
   instructions before it. */
static void site_here(const struct gen *g, struct rv32_site *st,
	unsigned pending, int phase)
{
	st->pc = g->at.pc;
	st->pending = pending;
	st->phase = phase;
	st->bd = g->at.bd;
	st->fixed = RV32_FX_HOST;
	st->dload = g->cur.reg;
	st->dword = g->cur.word;
	st->ddyn = g->dyn;
	memcpy(st->cached, g->cached, sizeof(st->cached));
	st->dirty = g->dirty;
	st->busy = g->bz && busy_live(g);
	st->busy_lat = g->bz_lat;
	st->busy_chk = g->bz_slow;
	st->busy_n = g->bz_n;
}

/* Records the cached registers at st. */
static void site_regs(const struct gen *g, struct rv32_site *st)
{
	memcpy(st->cached, g->cached, sizeof(st->cached));
	st->dirty = g->dirty;
}

/* T1: pool tag of the host pointer of guest register r (1..31) */
#define HP_TAG(r)	(31 + (r))
#ifndef RV32REC_HP_MAX
#define RV32REC_HP_MAX	5
#endif
#define HP_MAX	RV32REC_HP_MAX
_Static_assert(44 + 4 * HP_MAX <= STATE_K, "FRAME_SLA in the slots");
/* T1 facts go on after a branch, on the way that goes on (F1a) */
#ifndef RV32REC_F1A
#define RV32REC_F1A	1
#endif
/* T1 facts go on over GTE handler and COP2 helper calls, which change
   only CP2, the busy cycles and the cycle; the stack keeps the pointers
   that later accesses use (F2) */
#ifndef RV32REC_F2
#define RV32REC_F2	1
#endif
/* A delay slot access whose base has no fact gets a guard at its branch
   word, and facts go on at forward joins that all ways reach with them
   (F3) */
#ifndef RV32REC_F3
#define RV32REC_F3	1
#endif

#ifdef RV32REC_T1_TEST
/* Test hooks: every T1 guard fails; guards and covered loads emitted */
int rv32rec_t1_force;
unsigned rv32rec_t1_guards, rv32rec_t1_covered, rv32rec_pairs;
/* The most T1 pointers a slow path saved */
unsigned rv32rec_t1_saved;
/* F3: branch-word guards emitted, T1 pointers kept at joins, joins with
   wanted pointers that keep none */
unsigned rv32rec_t1_pre, rv32rec_t1_join_kept, rv32rec_t1_join_lost;
/* Accesses and guards that test the scratchpad first */
unsigned rv32rec_spad_first;
/* 4b-join: pool registers kept over a forward label */
unsigned rv32rec_join_kept;
#endif
static int cache_find(const struct gen *g, int r);
static int t1_load(struct gen *g, u32 code, unsigned n, int k);
/* Set when the delay slot store just emitted was covered: no exit test */
static int t1_slot_store;
static int t1_store(struct gen *g, u32 code, unsigned n, u32 next);
static int t1_cop2_mem(struct gen *g, u32 code, unsigned n, u32 next);
static void store_at(struct gen *g, int k, int v, int base, int off);
static void slow_branch(struct gen *g, struct slow *sl, int *site, u32 w);
/* T1 roles of the planned words: 1 guard (first access of a base in a
   fact), 2 covered by the guard t1_of[i]. A guard has the interval
   [t1_lo, t1_hi) of its accesses' displacements and their widest width. */
static u8 t1_role[RV32REC_BLOCK_INSNS], t1_wmax[RV32REC_BLOCK_INSNS];
static s16 t1_lo[RV32REC_BLOCK_INSNS], t1_hi[RV32REC_BLOCK_INSNS];
static u16 t1_of[RV32REC_BLOCK_INSNS], t1_cnt[RV32REC_BLOCK_INSNS];
/* A guard's fact has a covered store: the guard tests its page tags. */
static u8 t1_st[RV32REC_BLOCK_INSNS];
/* F2: at a call word, the bases whose facts later accesses use */
static u32 t1_keep_at[RV32REC_BLOCK_INSNS];
static u32 plan_pc;
static unsigned plan_n;
/* t1_role holds a plan of T1 roles for the block at plan_pc */
static u8 t1_planned;
/* F3: base + 1 of the guard at branch word i, for its delay slot */
static u8 t1_pre[RV32REC_BLOCK_INSNS];
/* The value word i's base register is expected to hold (sp_ok[i]): the
   block's entry values (env->gpr at translation) carried in word order
   through ADDIU, ORI, ANDI, XORI and LUI, loads from RAM and the
   scratchpad (their contents at translation, env->peek_ram and
   peek_spad; sp_ld) and with RAM image prediction (env->img) R-type ALU
   operations (alu_fold()). A hint for the order of address tests. */
static u32 sp_val[RV32REC_BLOCK_INSNS];
static u8 sp_ok[RV32REC_BLOCK_INSNS];
/* sp_val[i] comes from a load's value (sp_peek()): a hint for the
   scratchpad only, not for RAM images */
static u8 sp_ld[RV32REC_BLOCK_INSNS];
#ifdef RV32REC_T1_TEST
/* Test hooks: sites that test a predicted RAM image */
unsigned rv32rec_img_guards, rv32rec_img_loads, rv32rec_img_stores;
#endif
static int spad_hint_at(const struct gen *g, unsigned i, s32 d);
static int spad_hint(const struct gen *g, u32 code);
static int img_hint(const struct gen *g, u32 code, u32 *d);
/* F3: t1_scan() places such guards and keeps facts at joins */
static u8 t1_f3;
/* F3 at join i: bases whose covered accesses come after it; forward
   arrivals needed and seen, a backward one, and the T1 pool tags that
   all seen arrivals hold (-1 none) */
static u32 jk_want[RV32REC_BLOCK_INSNS];
static u8 jk_need[RV32REC_BLOCK_INSNS], jk_n[RV32REC_BLOCK_INSNS];
static u8 jk_back[RV32REC_BLOCK_INSNS];
static EXT_RAM_BSS_ATTR s8 jk_tag[RV32REC_BLOCK_INSNS][RV32REC_POOL];
/* F3: some join of the plan keeps T1 pointers */
static u8 jk_any;


/* hp_kill() past its mask test */
static noinline void hp_kill_slot(struct gen *g, int r)
{
	for (unsigned m = g->hp_mask; m; m &= m - 1) {
		unsigned k = __builtin_ctz(m);

		if (g->cached[k] == HP_TAG(r)) {
			g->cached[k] = -1;
			g->hp_mask &= ~(1u << k);
		}
	}
}

/* Ends the T1 fact of guest register r (its hp slot). */
static inline __attribute__((always_inline)) void hp_kill(struct gen *g, int r)
{
	if (g->hp_mask)
		hp_kill_slot(g, r);
}

/* Slot k is taken for something else: its T1 fact ends. */
static inline __attribute__((always_inline)) void t1_evict(struct gen *g, unsigned k)
{
	if (g->hp_mask >> k & 1)
		hp_kill(g, g->cached[k] - 31);
}

/* Forgets all cached guest registers, at joins and after calls. Dirty
   ones are stored before. */
static void cache_reset(struct gen *g)
{
	for (unsigned k = 0; k < POOL; k++)
		g->cached[k] = -1;
	g->pinned = 0;
	g->hp_mask = 0;
	assert(!g->dirty);
}

/* Stores the pool registers of mask to psxRegs. */
static void wb_store(struct gen *g, unsigned mask)
{
	for (; mask; mask &= mask - 1) {
		unsigned k = __builtin_ctz(mask);

		assert(g->cached[k] > 0 && g->cached[k] < 32);
		emit(g, SW(pool[k], S0, GPR(g->cached[k])));
	}
}

/* On a path that leaves the main one (an exit): stores the dirty
   registers; they stay dirty for the main path. */
static void flush_side(struct gen *g)
{
	wb_store(g, g->dirty);
}

/* On the main path: stores the dirty registers, which are clean after. */
static void flush_main(struct gen *g)
{
	wb_store(g, g->dirty);
	g->dirty = 0;
}

/* Starts out-of-line code reached from site st: its registers, the dirty
   ones as there. */
static void piece_state(struct gen *g, const struct rv32_site *st)
{
	memcpy(g->cached, st->cached, sizeof(g->cached));
	g->dirty = st->dirty;
	g->pinned = 0;
	g->hp_mask = 0;
	g->ld_host = 0;
	for (unsigned k = 0; k < POOL; k++)
		if (g->cached[k] >= 32)
			g->hp_mask |= 1u << k;
}

/* The pool as one path leaves it, for the other path */
struct pool_state {
	s8 cached[POOL];
	u8 dirty, hp_mask;
};

/* The pool after a branch, on the way that goes on */
static struct pool_state fall_ps;

static void pool_save(const struct gen *g, struct pool_state *ps)
{
	memcpy(ps->cached, g->cached, sizeof(ps->cached));
	ps->dirty = g->dirty;
	ps->hp_mask = g->hp_mask;
}

/* Without F1a, T1 facts end at the branch, as the T1 plan has them. */
static void pool_restore(struct gen *g, const struct pool_state *ps)
{
	memcpy(g->cached, ps->cached, sizeof(g->cached));
	g->dirty = ps->dirty;
	g->hp_mask = ps->hp_mask;
	if (!RV32REC_F1A) {
		for (unsigned m = ps->hp_mask; m; m &= m - 1)
			g->cached[__builtin_ctz(m)] = -1;
		g->hp_mask = 0;
	}
	g->pinned = 0;
}

/* Starts out-of-line code reached only after a flush */
static void piece_clean(struct gen *g)
{
	g->dirty = 0;
	cache_reset(g);
}

/* Starts an instruction; operands of earlier ones may be replaced. */
static void cache_begin(struct gen *g)
{
	g->pinned = 0;
}

static int cache_find(const struct gen *g, int r)
{
	for (unsigned k = 0; k < POOL; k++)
		if (g->cached[k] == r)
			return k;
	return -1;
}

/* Returns a pool register for guest register r, which keeps its own one,
   without loading it. Operands of the instruction are not replaced. */
static int cache_slot(struct gen *g, int r)
{
	int k = cache_find(g, r);

	if (k < 0) {
		unsigned n = 0;

		/* A T1 pointer goes last: its covered accesses would take the
		   normal path. */
		do
			k = g->victim++ % POOL;
		while (g->pinned >> k & 1 || (g->hp_mask >> k & 1 && n++ < POOL));
		if (g->dirty >> k & 1) {
			wb_store(g, 1u << k);
			g->dirty &= ~(1u << k);
		}
		t1_evict(g, k);
		g->cached[k] = r;
	}
	g->pinned |= 1u << k;
	return k;
}

/* Returns the host register holding guest register r. */
static int get(struct gen *g, int r, int tmp)
{
	int k;

	(void)tmp;
	if (!r)
		return X0;
	if (fixed_reg[r])
		return fixed_reg[r];
	k = cache_find(g, r);
	if (k >= 0) {
		g->pinned |= 1u << k;
		return pool[k];
	}
	k = cache_slot(g, r);
	emit(g, LW(pool[k], S0, GPR(r)));
	return pool[k];
}

/* Copies guest register r into tmp. */
static int get_copy(struct gen *g, int r, int tmp)
{
	int k;

	if (!r)
		return X0;
	if (fixed_reg[r]) {
		emit(g, ADDI(tmp, fixed_reg[r], 0));
		return tmp;
	}
	k = cache_find(g, r);
	if (k >= 0)
		emit(g, ADDI(tmp, pool[k], 0));
	else
		emit(g, LW(tmp, S0, GPR(r)));
	return tmp;
}

/* Writes guest register r from src. In its own pool register (dest())
   it is dirty. Otherwise a dirty one takes src (on a path the main one
   skips, the state stays right for both), or src goes to psxRegs and a
   clean copy of r is dropped. */
static void put(struct gen *g, int r, int src)
{
	int k;

	hp_kill(g, r);
	if (fixed_reg[r]) {
		if (src != fixed_reg[r])
			emit(g, ADDI(fixed_reg[r], src, 0));
		return;
	}
	k = cache_find(g, r);
	if (k >= 0 && pool[k] == src) {
		g->dirty |= 1u << k;
		return;
	}
	if (k >= 0 && g->dirty >> k & 1) {
		emit(g, ADDI(pool[k], src, 0));
		return;
	}
	emit(g, SW(src, S0, GPR(r)));
	if (k >= 0)
		g->cached[k] = -1;
}

/* Returns the host register that receives guest register r. */
static inline __attribute__((always_inline)) int dest(struct gen *g, int r)
{
	int h = fixed_reg[r] ? fixed_reg[r] : pool[cache_slot(g, r)];

	hp_kill(g, r);
	return h;
}

static void put_const(struct gen *g, int r, u32 value)
{
	int h = dest(g, r);

	li(g, h, value);
	put(g, r, h);
}

/* put() on the main path only: r's pool register takes src. */
static void put_new(struct gen *g, int r, int src)
{
	int d = dest(g, r);

	if (d != src)
		emit(g, ADDI(d, src, 0));
	put(g, r, d);
}

/* Puts the load in a0 to register rt in interpreter slot dloadSel, which
   the next step applies, or with ahead, in the other slot. */
static void slot_write(struct gen *g, u32 rt, int ahead)
{
	emit(g, LBU(T0, S0, OFF(dloadSel)));
	if (ahead)
		emit(g, XORI(T0, T0, 1));
	emit(g, ADD(T1, S0, T0));
	emit(g, ADDI(T2, X0, rt));
	emit(g, SB(T2, T1, OFF(dloadReg)));
	emit(g, SH2ADD(T1, T0, S0));
	emit(g, SW(A0, T1, OFF(dloadVal)));
}

static uintptr_t pend_addr(const struct gen *g, int word)
{
	return g->env->pend + 4 * word;
}

/* Writes the pending load p to its register, as a step or a flush. */
static void pend_commit(struct gen *g, const struct pend *p)
{
	if (!p->reg)
		return;
	li(g, T1, pend_addr(g, p->word));
	emit(g, LW(T0, T1, 0));
	put(g, p->reg, T0);
}

/* Puts the pending load p in its interpreter slot for an exit; see
   slot_write(). */
static void pend_publish(struct gen *g, const struct pend *p, int ahead)
{
	if (!p->reg)
		return;
	li(g, T1, pend_addr(g, p->word));
	emit(g, LW(A0, T1, 0));
	slot_write(g, p->reg, ahead);
}

/* The step of the instruction being translated */
static void pend_step(struct gen *g)
{
	pend_commit(g, &g->ready);
	g->ready.reg = 0;
	g->cur = g->delayed;
	g->delayed.reg = 0;
}

/* Makes the load in a0 to rt the delayed one, in a word that cur does not
   use. */
static void pend_new(struct gen *g, u32 rt)
{
	int w = g->cur.reg && !g->cur.word;

	li(g, T1, pend_addr(g, w));
	emit(g, SW(A0, T1, 0));
	g->delayed.reg = rt;
	g->delayed.word = w;
}

/* The runtime load in slot dloadSel: t1 = &psxRegs + sel, t2 = its
   register. Branches to the returned site when there is none. */
static u8 *dyn_slot(struct gen *g)
{
	u8 *none;

	emit(g, LBU(T0, S0, OFF(dloadSel)));
	emit(g, ADD(T1, S0, T0));
	emit(g, LBU(T2, T1, OFF(dloadReg)));
	none = g->p;
	emit(g, BEQ(T2, X0, 0));
	return none;
}

/* Writes the runtime load in slot dloadSel to its register and clears
   the slot, as dloadStep() or dloadFlush(): to psxRegs, and to the host
   register of a fixed one. Host registers hold no newer fixed values
   here. Uses t0-t2. */
static void dyn_commit(struct gen *g)
{
	u8 *none, *skip;

	/* The load wins over the pool's values */
	flush_main(g);
	none = dyn_slot(g);

	emit(g, SB(X0, T1, OFF(dloadReg)));
	emit(g, SH2ADD(T1, T0, S0));
	emit(g, LW(T0, T1, OFF(dloadVal)));
	emit(g, SW(X0, T1, OFF(dloadVal)));
	emit(g, SH2ADD(T1, T2, S0));
	emit(g, SW(T0, T1, GPR(0)));
	for (unsigned k = 0; k < FIXED; k++) {
		emit(g, ADDI(T1, X0, fixed_guest[k]));
		skip = g->p;
		emit(g, BNE(T2, T1, 0));
		emit(g, ADDI(fixed_host[k], T0, 0));
		patch(skip, g->p);
	}
	patch(none, g->p);
	/* A cached copy of the register is old. */
	cache_reset(g);
}

/* The runtime load before a branch: flushed before a link and applied by
   the slot's step, which also switches the slots, as doBranch() does. */
static void dyn_slot_step(struct gen *g)
{
	dyn_commit(g);
	emit(g, LBU(T0, S0, OFF(dloadSel)));
	emit(g, XORI(T0, T0, 1));
	emit(g, SB(T0, S0, OFF(dloadSel)));
}

/* Clears the runtime load in slot dloadSel when it is for register r, as
   a write of r does. Uses t0-t2. */
static void dyn_cancel(struct gen *g, u32 r)
{
	u8 *none, *other;

	if (!r)
		return;
	none = dyn_slot(g);
	emit(g, ADDI(T0, X0, r));
	other = g->p;
	emit(g, BNE(T2, T0, 0));
	emit(g, SB(X0, T1, OFF(dloadReg)));
	emit(g, LBU(T0, S0, OFF(dloadSel)));
	emit(g, SH2ADD(T1, T0, S0));
	emit(g, SW(X0, T1, OFF(dloadVal)));
	patch(none, g->p);
	patch(other, g->p);
}

/* Ends a load to rt with its value in a0 in a step block: it cancels a
   runtime load to rt and goes to the other slot, as doLoad() does. */
static void dyn_load(struct gen *g, u32 rt)
{
	if (!rt)
		return;
	dyn_cancel(g, rt);
	slot_write(g, rt, 1);
}

/* Only a linked continuation applies the remaining load early. The
   closed gate leaves the interpreter slots unchanged for the exit. */
static void step_link(struct gen *g, u32 target)
{
	struct pool_state ps;
	struct rv32rec_exit *e;
	u8 *gate;

	pool_save(g, &ps);
	gate = g->p;
	emit32(g, JAL(X0, 0));
	dyn_commit(g);
	e = &g->exits[g->nexits++];
	e->slot = g->p - g->base;
	e->target = target;
	e->check = 0;
	e->prepare = g->p - gate;
	emit32(g, NOP);
	emit32(g, NOP);
	patch(gate, g->p);
	pool_restore(g, &ps);
}

/* Ends the instruction, which wrote register wrote (or 0) normally: a
   write or a load to cur's register cancels it, as dloadRt() and doLoad()
   do. Otherwise cur becomes ready. */
static void pend_done(struct gen *g, u32 wrote)
{
	if (g->cur.reg && g->cur.reg != wrote)
		g->ready = g->cur;
	g->cur.reg = 0;
}

int rv32rec_is_native(u32 code)
{
	struct rv32_op op;

	rv32rec_decode(code, &op);
	return op.kind == RV32_K_NATIVE;
}

/* ADD, ADDI and SUB at fault, in the delay slot of br or with br NULL.
   On overflow, the code leaves to raise the exception without writing
   the result. Uses t0-t2 only, so a1, a2 and s2 keep the branch. */
static void emit_trap_alu(struct gen *g, u32 code,
	const struct rv32_site *fault, const struct slot_branch *br)
{
	int rs = code >> 21 & 31, rt = code >> 16 & 31, rd = code >> 11 & 31;
	s32 imm = (s16)code;
	struct trap *tr;
	int a, b, dst;
	u8 *ok = NULL;
	u32 okw;

	a = get(g, rs, T0);
	if (code >> 26 == 0x08) {
		if (!imm) {
			if (rt)
				put(g, rt, a);
			return;
		}
		if (fits12(imm))
			emit(g, ADDI(T2, a, imm));
		else {
			li(g, T1, imm);
			emit(g, ADD(T2, a, T1));
		}
		okw = imm > 0 ? BGE(T2, a, 0) : BGE(a, T2, 0);
		dst = rt;
	} else {
		b = get(g, rt, T1);
		if ((code & 0x3f) == 0x20) {
			emit(g, ADD(T2, a, b));
			emit(g, XOR(T0, a, T2));
			emit(g, XOR(T1, b, T2));
		} else {
			emit(g, SUB(T2, a, b));
			emit(g, XOR(T1, a, b));
			emit(g, XOR(T0, a, T2));
		}
		/* Negative when the sign is wrong. */
		emit(g, AND(T0, T0, T1));
		okw = BGE(T0, X0, 0);
		dst = rd;
	}
	if (tail_far) {
		ok = g->p;
		emit(g, okw);
	}
	assert(g->ntrap < TRAPS_MAX);
	tr = &g->trap[g->ntrap++];
	tr->site = g->p;
	tr->fault = *fault;
	tr->word = code;
	tr->dyn = g->dyn;
	if (br)
		tr->br = *br;
	site_regs(g, &tr->fault);
	if (tail_far) {
		emit(g, JAL(X0, 0));
		patch(ok, g->p);
	} else
		emit(g, okw ^ 1u << 12);	/* the opposite branch to the tail */
	if (dst)
		put(g, dst, T2);
}

/* Translates the native instruction code at fault, in the delay slot
   of br or with br NULL. */
static void emit_native(struct gen *g, u32 code,
	const struct rv32_site *fault, const struct slot_branch *br)
{
	int rs = code >> 21 & 31, rt = code >> 16 & 31, rd = code >> 11 & 31;
	int sa = code >> 6 & 31;
	s32 imm = (s16)code;
	u32 immu = code & 0xffff;
	int a, b, d;

	cache_begin(g);
	if (code >> 26 == 0x08 || (code >> 26 == 0 && (code & 0x3d) == 0x20)) {
		emit_trap_alu(g, code, fault, br);
		return;
	}
	if (code >> 26 == 0) {
		if (!rd)
			return;
		switch (code & 0x3f) {
		case 0x00: case 0x02: case 0x03:
			a = get(g, rt, T0);
			d = dest(g, rd);
			switch (code & 0x3f) {
			case 0x00: emit(g, SLLI(d, a, sa)); break;
			case 0x02: emit(g, SRLI(d, a, sa)); break;
			case 0x03: emit(g, SRAI(d, a, sa)); break;
			}
			break;
		default:
			a = get(g, rs, T0);
			b = get(g, rt, T1);
			d = dest(g, rd);
			switch (code & 0x3f) {
			case 0x04: emit(g, SLL(d, b, a)); break;
			case 0x06: emit(g, SRL(d, b, a)); break;
			case 0x07: emit(g, SRA(d, b, a)); break;
			case 0x21: emit(g, ADD(d, a, b)); break;
			case 0x23: emit(g, SUB(d, a, b)); break;
			case 0x24: emit(g, AND(d, a, b)); break;
			case 0x25: emit(g, OR(d, a, b)); break;
			case 0x26: emit(g, XOR(d, a, b)); break;
			case 0x27: emit(g, OR(d, a, b)); emit(g, XORI(d, d, -1)); break;
			case 0x2a: emit(g, SLT(d, a, b)); break;
			case 0x2b: emit(g, SLTU(d, a, b)); break;
			}
		}
		put(g, rd, d);
		return;
	}

	if (!rt)
		return;
	if (code >> 26 == 0x0f) {
		d = dest(g, rt);
		emit(g, LUI(d, immu << 16));
		put(g, rt, d);
		return;
	}
	a = get(g, rs, T0);
	d = dest(g, rt);
	switch (code >> 26) {
	case 0x09:
		if (fits12(imm)) { emit(g, ADDI(d, a, imm)); break; }
		li(g, T1, imm); emit(g, ADD(d, a, T1)); break;
	case 0x0a:
		if (fits12(imm)) { emit(g, SLTI(d, a, imm)); break; }
		li(g, T1, imm); emit(g, SLT(d, a, T1)); break;
	case 0x0b:
		/* Both compare with the sign-extended immediate as unsigned. */
		if (fits12(imm)) { emit(g, SLTIU(d, a, imm)); break; }
		li(g, T1, imm); emit(g, SLTU(d, a, T1)); break;
	case 0x0c:
		if (immu < 2048) { emit(g, ANDI(d, a, immu)); break; }
		if (immu == 0xffff) { emit(g, ZEXT_H(d, a)); break; }
		if (!(immu & (immu + 1))) {
			/* A mask of the low 12-15 bits */
			emit(g, SLLI(d, a, __builtin_clz(immu)));
			emit(g, SRLI(d, d, __builtin_clz(immu)));
			break;
		}
		li(g, T1, immu); emit(g, AND(d, a, T1)); break;
	case 0x0d:
		if (immu < 2048) { emit(g, ORI(d, a, immu)); break; }
		li(g, T1, immu); emit(g, OR(d, a, T1)); break;
	case 0x0e:
		if (immu < 2048) { emit(g, XORI(d, a, immu)); break; }
		li(g, T1, immu); emit(g, XOR(d, a, T1)); break;
	}
	put(g, rt, d);
}

/* Translation kinds; see enum rv32_kind */
enum kind {
	K_NATIVE = RV32_K_NATIVE,
	K_OTHER = RV32_K_OTHER,
	K_LOAD = RV32_K_LOAD,
	K_STORE = RV32_K_STORE,
	K_END = RV32_K_END,
};

static enum kind classify(u32 code)
{
	struct rv32_op op;

	rv32rec_decode(code, &op);
	return op.kind;
}

/* Returns nonzero for a branch with a constant target, and the target. */
static int branch_target(u32 code, u32 pc, u32 *target)
{
	u32 ds = pc + 4;

	switch (code >> 26) {
	case 0x01: case 0x04: case 0x05: case 0x06: case 0x07:
		*target = ds + ((u32)(s32)(s16)code << 2);
		return 1;
	case 0x02: case 0x03:
		*target = (ds & 0xf0000000) | (code & 0x3ffffff) << 2;
		return 1;
	}
	return 0;
}

/* Returns nonzero if code may read or write guest register r. */
static int uses_reg(u32 code, u32 r)
{
	struct rv32_op op;

	rv32rec_decode(code, &op);
	return op.legacy_uses >> r & 1;
}

/* Returns the index in env->load or env->store, or -1. */
static int load_index(u32 code)
{
	switch (code >> 26) {
	case 0x20: return 0;
	case 0x24: return 1;
	case 0x21: return 2;
	case 0x25: return 3;
	case 0x23: return 4;
	}
	return -1;
}

/* Returns the index in env->cop2 for MFC2, CFC2, MTC2 or CTC2 with the low
   bits clear, or -1. The interpreter passes those bits to the stall check. */
static int cop2_index(u32 code)
{
	u32 rs = code >> 21 & 31;

	if (code >> 26 != 0x12 || (code & 0x7ff) || (rs & 0x19))
		return -1;
	return rs >> 1;
}

/* Returns nonzero for a GTE command. */
static int is_gte(u32 code)
{
	return code >> 26 == 0x12 && (code >> 25 & 1);
}

/* Returns the index in env->store_partial for SWL or SWR, or -1. */
static int store_partial_index(u32 code)
{
	switch (code >> 26) {
	case 0x2a: return 0;
	case 0x2e: return 1;
	}
	return -1;
}

/* Returns the index in env->cop2_mem for LWC2 or SWC2, or -1. */
static int cop2_mem_index(u32 code)
{
	switch (code >> 26) {
	case 0x32: return 0;
	case 0x3a: return 1;
	}
	return -1;
}

static int store_index(u32 code)
{
	switch (code >> 26) {
	case 0x28: return 0;
	case 0x29: return 1;
	case 0x2b: return 2;
	}
	return -1;
}

static void fixed_store(struct gen *g)
{
	for (unsigned k = 0; k < FIXED; k++)
		emit(g, SW(fixed_host[k], S0, GPR(fixed_guest[k])));
}

static void fixed_load(struct gen *g)
{
	for (unsigned k = 0; k < FIXED; k++)
		emit(g, LW(fixed_host[k], S0, GPR(fixed_guest[k])));
}

/* Calls the C function at fn (a register; x30 is taken for it) through
   env->c_call. */
static void c_call(struct gen *g, int fn)
{
	const struct rv32rec_env *e = g->env;
	u32 at, to;

	if (fn != T5)
		emit(g, ADDI(T5, fn, 0));
	if (g->c_call) {
		emit(g, JAL(T6, (s32)(g->c_call - g->p)));
		return;
	}
	/* Block code calls with sp unmoved: the short way */
	assert(!sp_push);
	at = e->code_seen + (u32)((uintptr_t)g->p - e->code_host);
	to = e->copy + (u32)(e->c_call0 - e->shared);
	if (!g->build && e->copy && (s32)(to - at) >= -(1 << 20) && (s32)(to - at) < (1 << 20))
		emit(g, JAL(T6, to - at));
	else {
		li(g, RA, e->c_call0);
		emit(g, JALR(T6, RA, 0));
	}
}

/* Calls follow rv32_contract[]: call_pre(), the arguments, call_count()
   and call_to(). */
static void call_pre(struct gen *g, int kind)
{
	const struct rv32_contract *c = &rv32_contract[kind];

	if ((c->clobber & POOL_REGS) || ((c->reads | c->writes) & RV32_ST_GPR))
		flush_main(g);
	if (rv32_contract[kind].flags & RV32_CF_HOMES)
		fixed_store(g);
}

/* Sets the count register for n instructions pending in the block. */
static void call_count(struct gen *g, int kind, unsigned n)
{
	const struct rv32_contract *c = &rv32_contract[kind];

	switch (c->n) {
	case RV32_N_TOTAL:
		li(g, T0, tk(g, n));
		emit(g, ADD(c->count, S3, T0));
		break;
	case RV32_N_PENDING:
		li(g, c->count, tk(g, n));
		break;
	}
}

static void call_done(struct gen *g, int kind);

#ifdef RV32REC_T1_TEST
/* Test hook: calls go to the shared routines' original, not the copies */
int rv32rec_call_far;
#endif

static void call_to(struct gen *g, int kind, uintptr_t fn)
{
	const struct rv32_contract *c = &rv32_contract[kind];
	const struct rv32rec_env *e = g->env;
	u32 at, to = e->copy + (u32)(fn - e->shared);

	assert(!(c->flags & RV32_CF_EMPTY)
	       || (!g->cur.reg && !g->ready.reg && !g->delayed.reg && !g->dyn));
	/* The stall routines' callers store it on their path */
	if (g->bz && kind != RV32_CALL_GTE_H && kind != RV32_CALL_NCLIP
	    && kind != RV32_CALL_RTPS && kind != RV32_CALL_MVMVA && kind != RV32_CALL_RTPT
	    && kind != RV32_CALL_DPCS && kind != RV32_CALL_DCPL && kind != RV32_CALL_GPF
	    && kind != RV32_CALL_JLOOK && kind != RV32_CALL_SPAD_LOAD && kind != RV32_CALL_SPAD_STORE
	    && kind != RV32_CALL_STALL && kind != RV32_CALL_STALL_CMD
	    && kind != RV32_CALL_STALL_ADD)
		busy_store(g);
	/* A callee that reads guest GPRs or clobbers the pool: psxRegs keeps
	   the dirty values */
	if ((c->clobber & POOL_REGS) || ((c->reads | c->writes) & RV32_ST_GPR))
		flush_main(g);
	if (c->flags & RV32_CF_REGS)
		emit(g, ADDI(A0, S0, REGS_SP));
	at = e->code_seen + (u32)((uintptr_t)g->p - e->code_host);
	/* A shared routine: its copy in this code region, when jal reaches.
	   Otherwise the address goes to ra, so no argument register changes.
	   A built slow path takes the same size anywhere. */
	if (!g->build && e->copy && fn - e->shared < e->shared_size
	    && (s32)(to - at) >= -(1 << 20) && (s32)(to - at) < (1 << 20)
#ifdef RV32REC_T1_TEST
	    && !rv32rec_call_far
#endif
	    )
		emit(g, JAL(RA, to - at));
	else if (kind >= RV32_CALL_RESIDENT && kind != RV32_CALL_GTE_H) {
		/* Generated code: no stack switch */
		li(g, RA, fn);
		emit(g, JALR(RA, RA, 0));
	} else {
		li(g, T5, fn);
		c_call(g, T5);
	}
	call_done(g, kind);
}

/* After a call of kind */
static void call_done(struct gen *g, int kind)
{
	const struct rv32_contract *c = &rv32_contract[kind];

	if (c->result == RV32_RES_COUNT)
		emit(g, ADDI(S3, A0, 0));
	if (c->flags & RV32_CF_HOMES)
		fixed_load(g);
	if (c->clobber & POOL_REGS)
		cache_reset(g);
	if (c->flags & RV32_CF_BUDGET) {
		li(g, T1, g->env->budget);
		emit(g, LW(S4, T1, 0));
	}
}

/* Sets a1 to the address of a load or store. */
static void mem_addr(struct gen *g, u32 code)
{
	s32 imm = (s16)code;
	int a = get(g, code >> 21 & 31, A1);

	if (fits12(imm))
		emit(g, ADDI(A1, a, imm));
	else {
		li(g, T1, imm);
		emit(g, ADD(A1, a, T1));
	}
}

/* The register with the address of the access code: the base register
   itself for offset 0 (then sl->ar), else a1 from mem_addr(). */
static int mem_base(struct gen *g, struct slow *sl, u32 code)
{
	int a;

	if (!tail_far && !(s16)code && (code >> 21 & 31)) {
		a = get(g, code >> 21 & 31, A1);
		sl->ar = a;
		return a;
	}
	mem_addr(g, code);
	return A1;
}

/* Maps a1 to t0. Unmapped accesses and misaligned stores take the slow
   path without changing a1. Loads are aligned by the caller. */
static void lut_addr(struct gen *g, struct slow *sl, int write, unsigned align)
{
	emit(g, SRLI(T0, A1, PSXM_SHIFT));
	emit(g, LW(T1, S0, write ? OFF(ptrs.memWLUT) : OFF(ptrs.memRLUT)));
	emit(g, SH2ADD(T0, T0, T1));
	emit(g, LW(T0, T0, 0));
	emit(g, ADDI(T1, T0, 1));
	if (tail_far) {
		if (align) {
			emit(g, ANDI(T2, A1, align));
			emit(g, BNE(T2, X0, 8));
		}
		emit(g, BNE(T1, X0, 8));
		sl->site[0] = g->p;
		emit(g, JAL(X0, 0));
	} else {
		if (align) {
			emit(g, ANDI(T2, A1, align));
			sl->site[2] = g->p;
			/* To the tail: the 2-byte form seldom reaches it */
			rel.far = 1;
			emit(g, BNE(T2, X0, 0));
			rel.far = 0;
		}
		sl->site[0] = g->p;
		emit(g, BEQ(T1, X0, 0));
	}
	emit(g, ADD(T0, T0, A1));
}

static struct slow *slow_add(struct gen *g, int call, uintptr_t fn, unsigned n)
{
	struct slow *sl;

	assert(g->nslow < SLOWS_CAP);
	sl = &g->slow[g->nslow++];

	memset(sl->site, 0, sizeof(sl->site));
	sl->lut = NULL;
	site_here(g, &sl->st, n - 1, RV32_PH_DURING);
	/* busy_slow_ahead() cleared the flag before the instruction */
	assert(!sl->st.busy || g->bz_slow);
	sl->regs = 0;
	sl->fn = fn;
	sl->call = call;
	sl->exit = 0;
	sl->sp_first = 0;
	sl->img = 0;
	sl->spad = 0;
	sl->value = A2;
	sl->addr_known = 0;
	sl->ar = 0;
	sl->guard = sl->pair = 0;
	sl->ld = 0;
	return sl;
}

/* The load with index k of off(base) into rd */
static u32 load_reg(int k, int rd, int base, int off)
{
	switch (k) {
	case 0: return LB(rd, base, off);
	case 1: return LBU(rd, base, off);
	case 2: return LH(rd, base, off);
	case 3: return LHU(rd, base, off);
	}
	return LW(rd, base, off);
}

/* The load with index k of off(t0) into a0 */
static u32 load_insn(int k, int off)
{
	return load_reg(k, A0, T0, off);
}

static inline __attribute__((always_inline)) int dest(struct gen *g, int r);

/* The register a load with one path writes: the pool register of
   g->ld_to (then g->ld_in), or a0 */
static int load_dest(struct gen *g)
{
	if (g->ld_host)
		return g->ld_host;
	if (!g->ld_to)
		return A0;
	g->ld_in = dest(g, g->ld_to);
	return g->ld_in;
}

/* The load with index k of off(t0) into load_dest() */
static void load_at(struct gen *g, int k, int off)
{
	emit(g, load_reg(k, load_dest(g), T0, off));
}

static int const_addr(const struct gen *g, u32 *addr);
static unsigned base_low(const struct gen *g);
static unsigned addr_low(const struct gen *g, u32 code);

/* The host address of a constant guest address in RAM (the read LUT's
   8 MiB of mirrors in KUSEG, KSEG0 and KSEG1) or the scratchpad (its 1 KiB
   in the same segments), or 0 */
static u32 const_host(const struct gen *g, u32 a)
{
	u32 seg = a >> 29, phys = a & 0x1fffffff;

	if (seg != 0 && seg != 4 && seg != 5)
		return 0;
	if (phys < 0x800000)
		return (u32)g->env->ram + (phys & 0x1fffff);
	if (phys >> 10 == 0x1f800000 >> 10)
		return (u32)g->env->hw + (phys & 0x3ff);
	return 0;
}

static u32 const_read_host(const struct gen *g, u32 a)
{
	u32 seg = a >> 29, phys = a & 0x1fffffff;

	if ((seg == 0 || seg == 4 || seg == 5) && phys - 0x1f801070 < 8)
		return (u32)g->env->hw + (phys & 0xffff);
	return const_host(g, a);
}

/* A constant read of a timer count (timers 1 and 2) or mode, as
   psxRcntRcount1/2() and psxRcntRmode() do: the count at the cycle of the
   access (n instructions still to add); a mode read clears bits 11 and 12.
   Timer 0's count stays with the helper (its sync modes move cycleStart).
   Neither read changes the IRQ state or the cycle. Returns 0 for other
   addresses. Uses t0-t2. */
static void cycle_now(struct gen *g, unsigned n);

static int emit_timer_read(struct gen *g, u32 a, int k, unsigned n)
{
	u32 seg = a >> 29, off = (a & 0x1fffffff) - 0x1f801100;
	u32 t = (u32)g->env->rcnts + (off >> 4) * sizeof(Rcnt);
	int d;
	u8 *one;

	if ((seg != 0 && seg != 4 && seg != 5) || off >= 0x30
	    || ((off & 0xf) != 4 && ((off & 0xf) != 0 || off < 0x10)))
		return 0;
	cache_begin(g);
	d = load_dest(g);
	if (off & 4) {
		li(g, T0, t);
		emit(g, LHU(d, T0, offsetof(Rcnt, mode)));
		li(g, T1, 0x1800);
		emit(g, ANDN(T1, d, T1));
		emit(g, SH(T1, T0, offsetof(Rcnt, mode)));
		if (k == 2)
			emit(g, SEXT_H(d, d));
		return 1;
	}
	cycle_now(g, n);
	li(g, T1, t);
	emit(g, LW(T2, T1, offsetof(Rcnt, rate)));
	emit(g, LW(T1, T1, offsetof(Rcnt, cycleStart)));
	emit(g, SUB(T0, T0, T1));
	/* As there, rates 0 and 1 divide by nothing */
	emit(g, ADDI(T1, X0, 1));
	one = g->p;
	emit(g, BGEU(T1, T2, 0));
	emit(g, DIVU(T0, T0, T2));
	patch(one, g->p);
	emit(g, k == 2 ? SEXT_H(d, T0) : ZEXT_H(d, T0));
	return 1;
}

/* Loads code into a0 directly from mapped memory, or through its helper
   with n instructions still to add. A constant address in RAM or the
   scratchpad is read without tests; other constant I/O addresses use a
   native read when available, or the helper. */
static void emit_load_as(struct gen *g, u32 code, unsigned n, int k)
{
	struct slow *sl;
	u32 a, host;
	s32 lo;
	u8 *fast, *j;
	int known = const_addr(g, &a), ar, img;

	/* As the interpreter, LH, LHU and LW ignore the low address bits. */
	if (known && k >= 2)
		a &= k == 4 ? ~3u : ~1u;
	if (known && k >= 2 && g->env->rcnts && emit_timer_read(g, a, k, n))
		return;
	if (known && (host = const_read_host(g, a))) {
		lo = (s32)(host << 20) >> 20;
		cache_begin(g);
		emit(g, LUI(T0, host - (u32)lo));
		load_at(g, k, lo);
		return;
	}
	if (g->t1 && t1_load(g, code, n, k))
		return;
	sl = slow_add(g, RV32_CALL_LOAD, g->env->load[k], n);
	sl->spad = g->env->spad_load[k];
	cache_begin(g);
	ar = mem_base(g, sl, code);
	/* An address known aligned needs no mask. */
	if (k >= 2 && addr_low(g, code) < (k == 4 ? 2u : 1u)) {
		emit(g, ANDI(A1, ar, k == 4 ? -4 : -2));
		ar = A1;
		sl->ar = 0;
	}
	img = ar;
	/* The value's register, taken before the paths part (any eviction
	   store runs on all of them); every path writes it */
	if (g->ld_to)
		sl->ld = load_dest(g);
	if (known && (a & 0x1fffffff) >> 16 == 0x1f80) {
		sl->spad = 0;
		site_regs(g, &sl->st);
		sl->regs = 1;
		sl->site[0] = g->p;
		emit(g, JAL(X0, 0));
		sl->cont = g->p;
		return;
	}
	if (!tail_far && spad_hint(g, code)) {
		/* The scratchpad expected: tested first; other addresses on
		   the tail's scratchpad and LUT path */
		s32 hw_lo = (s32)((u32)g->env->hw << 20) >> 20;

		emit(g, SRLI(T0, ar, 10));
		sl->lut = g->p;
		sl->lut_k = k;
		emit(g, BNE(T0, P1, 0));
#ifdef RV32REC_T1_TEST
		rv32rec_spad_first++;
#endif
		site_regs(g, &sl->st);
		sl->regs = 1;
		emit(g, ANDI(T0, ar, 0x3ff));
		emit(g, LUI(T1, (u32)g->env->hw - (u32)hw_lo));
		emit(g, ADD(T0, T0, T1));
		load_at(g, k, hw_lo);
		sl->cont = g->p;
		return;
	}
	/* The first 2 MiB of KSEG0 are read without the LUT. A predicted
	   RAM image: t0 = a - d is tested as KSEG0 RAM. */
	{
		u32 d;

		if (img_hint(g, code, &d)) {
			emit(g, LUI(T0, d));
			emit(g, SUB(T0, ar, T0));
			img = T0;
#ifdef RV32REC_T1_TEST
			rv32rec_img_loads++;
#endif
		}
	}
	if (tail_far) {
		fast = g->p;
		emit(g, BLT(img, RAM_LIMIT, 0));
		lut_addr(g, sl, 0, 0);
		load_at(g, k, 0);
		j = g->p;
		emit(g, JAL(X0, 0));
		patch(fast, g->p);
	} else {
		/* The LUT path is in the tail. */
		sl->lut = g->p;
		sl->lut_k = k;
		emit(g, BGE(img, RAM_LIMIT, 0));
		j = NULL;
	}
	site_regs(g, &sl->st);
	sl->regs = 1;
	emit(g, ADD(T0, RAM_BASE, img));
	load_at(g, k, 0);
	if (j)
		patch(j, g->p);
	sl->cont = g->p;
}


/* The word index i of the access being translated when T1 covers it */
static int t1_at(const struct gen *g, unsigned *i)
{
	*i = (g->at.pc - g->bpc) / 4;
	/* A delay slot access may only be covered: no guard in a slot */
	return g->env->t1 && t1_planned && !g->step && !g->dyn
		&& g->at.pc >= g->bpc && *i < plan_n && plan_pc == g->bpc && t1_role[*i]
		&& (!g->at.bd || t1_role[*i] == 2);
}

/* The address of word i is expected in the KUSEG scratchpad
   (1f800000-1f8003ff) with base displacement d. */
static int spad_hint_at(const struct gen *g, unsigned i, s32 d)
{
	return g->at.pc >= g->bpc && i < plan_n && plan_pc == g->bpc && sp_ok[i]
		&& (sp_val[i] + (u32)d) >> 10 == 0x1f800000 >> 10;
}

/* As spad_hint_at() for the access being translated */
static int spad_hint(const struct gen *g, u32 code)
{
	return (code >> 21 & 31) && spad_hint_at(g, (g->at.pc - g->bpc) / 4, (s16)code);
}

/* The RAM image (2 MiB of KUSEG, KSEG0 or KSEG1) holding guest address
   a, other than the first of KSEG0: *d = image start - 0x80000000, so
   a - *d is in [0x80000000, 0x80200000) exactly when a is in the image.
   Returns 0 for other addresses. */
static int img_delta(u32 a, u32 *d)
{
	u32 p = a >> 21, s = p & ~3u;

	if ((s != 0 && s != 0x400 && s != 0x500) || p == 0x400)
		return 0;
	*d = (p << 21) - 0x80000000u;
	return 1;
}

/* The image of the access being translated, by its base's expected
   value, when it is a RAM image other than the first of KSEG0 */
static int img_hint(const struct gen *g, u32 code, u32 *d)
{
	unsigned i = (g->at.pc - g->bpc) / 4;

	return g->env->img && (code >> 21 & 31) && g->at.pc >= g->bpc
		&& i < plan_n && plan_pc == g->bpc && sp_ok[i] && !sp_ld[i]
		&& img_delta(sp_val[i] + (u32)(s32)(s16)code, d);
}

/* The T1 guard of base r at word i: hp in slot *hh. A fact with stores
   also tests the pair tag of v + lo's page here (that page and the next;
   v + hi - 1 is on one of them), so its stores
   need no test: translation sets the code bit and COP0 requests change
   the no-write bit, both outside the fact. low: low bits of v known to be
   0. *pp is -1. Returns 0 without code when the slots are taken. */
static int t1_guard(struct gen *g, unsigned i, u32 r, unsigned n, unsigned low,
	int *hh, int *pp)
{
	int h = cache_find(g, HP_TAG(r)), v, cnt = 0, site = 0, a;
	u32 span, ram_pt = (u32)g->env->page_pair - ((u32)g->env->ram >> 12);
	u8 *sp_jump = NULL;
	struct slow *sl;

	for (unsigned k = 0; k < POOL; k++)
		cnt += g->cached[k] >= 32;
	if (h < 0 && cnt >= HP_MAX)
		return 0;
	if (h >= 0)
		g->pinned |= 1u << h;
	v = get(g, r, A1);
	if (h < 0)
		h = cache_slot(g, HP_TAG(r));
	/* The guard leaves before the access with the pool as it was. */
	g->cached[h] = -1;
	sl = slow_add(g, RV32_CALL_LOAD, 0, n);
	g->cached[h] = HP_TAG(r);
	g->hp_mask |= 1u << h;
	sl->guard = 1;
	sl->regs = 1;
	span = t1_hi[i] - t1_lo[i];
#ifdef RV32REC_T1_TEST
	rv32rec_t1_guards++;
	if (rv32rec_t1_force) {
		sl->site[SLOW_SITES - 1] = g->p;
		emit(g, JAL(X0, 0));
	}
#endif
	sl->t1_v = v;
	sl->t1_hp = pool[h];
	sl->t1_lo = t1_lo[i];
	sl->t1_span = span;
	/* KSEG0 RAM here: v + lo in [0x80000000, 0x80200000 - span] exactly
	   when v + lo < 0x80200001 - span as signed numbers; the scratchpad
	   and KUSEG RAM in the tail (t0 = v + lo; v itself is read for lo 0) */
	a = v;
	if (t1_lo[i]) {
		emit(g, ADDI(T0, v, t1_lo[i]));
		a = T0;
	} else
		sl->ar = v;
	if (!tail_far && span <= 0x400 && spad_hint_at(g, i, t1_lo[i])) {
		/* The scratchpad expected (KUSEG): hp = psxH + (v + lo) %
		   0x400 - lo, no page tags; other addresses in the tail */
		emit(g, SRLI(T1, a, 10));
		slow_branch(g, sl, &site, BNE(T1, P1, 0));
		emit(g, ANDI(T2, a, 0x3ff));
		li(g, T1, 0x400 - span);
		slow_branch(g, sl, &site, BLTU(T1, T2, 0));
		li(g, T1, (u32)g->env->hw - (u32)(s32)t1_lo[i]);
		emit(g, ADD(pool[h], T2, T1));
		sl->sp_first = 1;
#ifdef RV32REC_T1_TEST
		rv32rec_spad_first++;
#endif
		if (t1_st[i]) {
			sp_jump = g->p;
			emit(g, JAL(X0, 0));
		}
	} else {
		/* The base's expected value: at the access, or for a guard at
		   a branch word, at its delay slot (the branch does not write
		   the base) */
		unsigned e = t1_pre[i] ? i + 1 : i;
		u32 d = 0;
		int img = g->env->img && e < plan_n && plan_pc == g->bpc && sp_ok[e]
			&& !sp_ld[e] && img_delta(sp_val[e] + (u32)(s32)t1_lo[i], &d);

		/* A predicted image: t0 = v + lo - d is tested as KSEG0 RAM;
		   other addresses in the tail */
		if (img) {
			emit(g, LUI(T2, d));
			emit(g, SUB(T0, a, T2));
			a = T0;
			sl->img = 1;
#ifdef RV32REC_T1_TEST
			rv32rec_img_guards++;
#endif
		}
		if (fits12(1 - (s32)span))
			emit(g, ADDI(T1, RAM_LIMIT, 1 - (s32)span));
		else
			li(g, T1, 0x80200001u - span);
		slow_branch(g, sl, &site, BGE(a, T1, 0));
		if (!img)
			emit(g, ADD(pool[h], v, RAM_BASE));
		else if (!t1_lo[i])
			emit(g, ADD(pool[h], T0, RAM_BASE));
		else {
			emit(g, SUB(pool[h], v, T2));
			emit(g, ADD(pool[h], pool[h], RAM_BASE));
		}
	}
	sl->cont = g->p;
	if (t1_st[i]) {
		/* RAM: lo and hi - 1 fit 12 bits (t1_plan()), so the last
		   page is the first or the next: one pair tag covers both */
		li(g, T1, ram_pt);
		if (t1_lo[i]) {
			emit(g, ADDI(T0, pool[h], t1_lo[i]));
			emit(g, SRLI(T0, T0, 12));
		} else
			emit(g, SRLI(T0, pool[h], 12));
		emit(g, ADD(T0, T0, T1));
		emit(g, LBU(T0, T0, 0));
		slow_branch(g, sl, &site, BNE(T0, X0, 0));
	}
	sl->t1_cont = g->p;
	if (sp_jump)
		patch(sp_jump, g->p);
	/* The base is tested; covered offsets are aligned (t1_plan()). */
	if (t1_wmax[i] > 1 && low < (t1_wmax[i] > 2 ? 2u : 1u)) {
		emit(g, ANDI(T2, v, t1_wmax[i] - 1));
		slow_branch(g, sl, &site, BNE(T2, X0, 0));
	}
	*hh = h;
	*pp = -1;
	return 1;
}

/* T1: a guarded or covered load. Returns 0 to use the normal path. */
static noinline int t1_load(struct gen *g, u32 code, unsigned n, int k)
{
	unsigned i;
	u32 r = code >> 21 & 31;
	int h, p;

	if (!t1_at(g, &i))
		return 0;
	cache_begin(g);
	if (t1_role[i] == 2) {
		if ((h = cache_find(g, HP_TAG(r))) < 0)
			return 0;
		g->pinned |= 1u << h;
	} else if (!t1_guard(g, i, r, n, base_low(g), &h, &p))
		return 0;
	emit(g, load_reg(k, load_dest(g), pool[h], (s16)code));
#ifdef RV32REC_T1_TEST
	if (t1_role[i] == 2)
		rv32rec_t1_covered++;
#endif
	return 1;
}

/* T1: a guarded or covered store (only covered in a delay slot), at
   once: its guard tested the page tags. Returns 0 to use the normal path. */
static noinline int t1_store(struct gen *g, u32 code, unsigned n, u32 next)
{
	unsigned i;
	int k = store_index(code), h, p, v;
	u32 r = code >> 21 & 31;

	if (!t1_at(g, &i))
		return 0;
	cache_begin(g);
	if (t1_role[i] == 2) {
		if ((h = cache_find(g, HP_TAG(r))) < 0)
			return 0;
		g->pinned |= 1u << h;
	} else if (!t1_guard(g, i, r, n, base_low(g), &h, &p))
		return 0;
	v = get(g, code >> 16 & 31, A2);
	store_at(g, k, v, pool[h], (s16)code);
#ifdef RV32REC_T1_TEST
	if (t1_role[i] == 2)
		rv32rec_t1_covered++;
#endif
	return 1;
}

static void emit_load(struct gen *g, u32 code, unsigned n)
{
	emit_load_as(g, code, n, load_index(code));
}

/* Returns nonzero for LWL and LWR. */
static int is_partial(u32 code)
{
	return code >> 26 == 0x22 || code >> 26 == 0x26;
}

/* The word of an LWL and LWR pair (pair_at()) with n instructions still
   to add into a0, from the first 2 MiB of KSEG0 with both words inside;
   otherwise the guard exits before the pair. Uses t0 and t1. */
static void emit_pair(struct gen *g, u32 lwr, unsigned n)
{
	u32 base = (u32)g->env->ram - 0x80000000u;
	s32 lo = (s32)(base << 20) >> 20;
	struct slow *sl;
	int site = 0;

	cache_begin(g);
	/* Reading the base may take a pool slot: the exit's state follows it. */
	mem_addr(g, lwr);
	sl = slow_add(g, RV32_CALL_LOAD, 0, n);
	sl->guard = sl->pair = 1;
	sl->regs = 1;
#ifdef RV32REC_T1_TEST
	rv32rec_pairs++;
#endif
	/* a < 0x801ffffc as signed numbers: the words at a & ~3 and the
	   next one are in RAM */
	li(g, T1, 0x801ffffc);
	slow_branch(g, sl, &site, BGE(A1, T1, 0));
	sl->cont = g->p;
	emit(g, ANDI(T0, A1, -4));
	emit(g, LUI(T1, base - (u32)lo));
	emit(g, ADD(T0, T0, T1));
	/* Both offsets fit 12 bits */
	if (lo > 2043) {
		emit(g, ADDI(T0, T0, lo));
		lo = 0;
	}
	emit(g, LW(A0, T0, lo));
	emit(g, LW(T0, T0, lo + 4));
	/* (w0 >> 8s) | (w1 << 1 << (31 - 8s)), s = a % 4 */
	emit(g, ANDI(T1, A1, 3));
	emit(g, SLLI(T1, T1, 3));
	emit(g, SRL(A0, A0, T1));
	emit(g, SLLI(T0, T0, 1));
	emit(g, XORI(T1, T1, 31));
	emit(g, SLL(T0, T0, T1));
	emit(g, OR(A0, A0, T0));
}

/* LWL or LWR with n instructions still to add: reads the aligned word as
   LW does, then merges it into rt in a0 as doLWL() and doLWR() do. The
   address bits come from rs again, which the helper does not change. A
   load to rt pending during the instruction gives the old value. */
static void emit_partial(struct gen *g, u32 code, unsigned n)
{
	int rs = code >> 21 & 31, rt = code >> 16 & 31, old, a;
	s32 imm = (s16)code;

	emit_load_as(g, code, n, 4);
	if (!rt)
		return;
	cache_begin(g);
	a = get(g, rs, T0);
	if (fits12(imm))
		emit(g, ADDI(T1, a, imm));
	else {
		li(g, T1, imm);
		emit(g, ADD(T1, a, T1));
	}
	emit(g, ANDI(T1, T1, 3));
	emit(g, SLLI(T1, T1, 3));
	if ((u32)rt == g->cur.reg) {
		/* t2 holds the mask below */
		li(g, A2, pend_addr(g, g->cur.word));
		emit(g, LW(A2, A2, 0));
		old = A2;
	} else if (g->dyn) {
		/* The runtime load to rt, if any, is the old value. */
		u8 *other;

		old = get(g, rt, T2);
		emit(g, ADDI(A2, old, 0));
		emit(g, LBU(A3, S0, OFF(dloadSel)));
		emit(g, ADD(T2, S0, A3));
		emit(g, LBU(T2, T2, OFF(dloadReg)));
		emit(g, XORI(T2, T2, rt));
		other = g->p;
		emit(g, BNE(T2, X0, 0));
		emit(g, SH2ADD(A3, A3, S0));
		emit(g, LW(A2, A3, OFF(dloadVal)));
		patch(other, g->p);
		old = A2;
	} else
		old = get(g, rt, T2);
	if (code >> 26 == 0x22) {
		/* (old & 0x00ffffff >> 8s) | mem << (24 - 8s) */
		emit(g, ADDI(T0, X0, 24));
		emit(g, SUB(T0, T0, T1));
		emit(g, SLL(A0, A0, T0));
		li(g, T2, 0x00ffffff);
		emit(g, SRL(T2, T2, T1));
	} else {
		/* (old & ~(0xffffffff >> 8s)) | mem >> 8s */
		emit(g, SRL(A0, A0, T1));
		emit(g, ADDI(T2, X0, -1));
		emit(g, SRL(T2, T2, T1));
		emit(g, ANDN(T2, old, T2));
		emit(g, OR(A0, A0, T2));
		return;
	}
	emit(g, AND(T2, old, T2));
	emit(g, OR(A0, A0, T2));
}

static void cycle_at(struct gen *g);

/* Sets t0 to the cycle count at an instruction with n instructions still
   to add, as add_insns() computes it, without changing the count. Uses t1
   and t2. With the 32-bit stall routines (subCycleStep at most
   RV32REC_STEP32; stall_select() drops blocks when the choice changes)
   (s3 + n) x step + subCycle stays below 2^32, as there. */
static void cycle_now(struct gen *g, unsigned n)
{
	u32 ticks = tk(g, n);
	if (ticks <= 2047)
		emit(g, ADDI(T1, S3, ticks));
	else {
		li(g, T1, ticks);
		emit(g, ADD(T1, S3, T1));
	}
	if (g->env->tick) {
		/* The cycle count at s3 + n st ticks; the low bits of
		   subCycle do not carry (struct rv32rec_tick) */
		assert(g->env->stall == g->env->stall_at[0]);
		if (16 - g->env->tick_q)
			emit(g, SRLI(T1, T1, 16 - g->env->tick_q));
		emit(g, LW(T0, S0, OFF(cycle)));
		emit(g, ADD(T0, T0, T1));
		return;
	}
	if (g->env->stall_at[0] != g->env->stall_at[1]
	    && g->env->stall == g->env->stall_at[0]) {
		emit(g, LW(T2, S0, OFF(subCycleStep)));
		emit(g, MUL(T1, T1, T2));
		emit(g, LW(T2, S0, OFF(subCycle)));
		emit(g, ADD(T1, T1, T2));
		emit(g, SRLI(T1, T1, 16));
		emit(g, LW(T0, S0, OFF(cycle)));
		emit(g, ADD(T0, T0, T1));
		return;
	}
	cycle_at(g);
}

/* Sets t0 to the cycle count after t1 instructions, as add_insns()
   computes it. Uses t1 and t2. */
static void cycle_at(struct gen *g)
{
	emit(g, LW(T2, S0, OFF(subCycleStep)));
	emit(g, MUL(T0, T1, T2));
	emit(g, MULHU(T1, T1, T2));
	emit(g, LW(T2, S0, OFF(subCycle)));
	emit(g, ADD(T0, T0, T2));
	emit(g, SLTU(T2, T0, T2));
	emit(g, ADD(T1, T1, T2));
	emit(g, SRLI(T0, T0, 16));
	emit(g, SLLI(T1, T1, 16));
	emit(g, OR(T0, T0, T1));
	emit(g, LW(T1, S0, OFF(cycle)));
	emit(g, ADD(T0, T0, T1));
}

/* The live struct rv32rec_tick (env->tick_live) of the shared routines,
   the stub or the resident routine being written, or 0 */
static uintptr_t tick_live;

/* With tick_live: the low 12 bits of the address of field off; tick_test()
   sets t2 to the rest */
static s32 tick_lo(size_t off)
{
	return (s32)((u32)(tick_live + off) << 20) >> 20;
}

/* Sets r to tick_live->st. The field has its own upper part: it may lie
   past the 12-bit reach of the one tick_test() sets. */
static void tick_st(struct gen *g, int r)
{
	u32 a = (u32)tick_live + offsetof(struct rv32rec_tick, st);
	s32 lo = (s32)(a << 20) >> 20;

	emit(g, LUI(r, a - (u32)lo));
	emit(g, LW(r, r, lo));
}

/* Sets r to tick_live->on and returns a branch taken when it is 0 */
static u8 *tick_test(struct gen *g, int r)
{
	u8 *b;

	emit(g, LUI(T2, (u32)tick_live - (u32)tick_lo(0)));
	emit(g, LBU(r, T2, tick_lo(offsetof(struct rv32rec_tick, on))));
	b = g->p;
	emit(g, BEQ(r, X0, 0));
	return b;
}

/* cycle_at() for shared code: with ticks on, t1 is in ticks (the count at
   s3 + t1 ticks); narrow, the 32-bit form of the stall routines. Uses t1
   and t2. */
static inline __attribute__((always_inline)) void cycle_at_rt(struct gen *g, int narrow)
{
	u8 *off = NULL, *done = NULL;

	if (tick_live) {
		off = tick_test(g, T0);
		emit(g, LBU(T2, T2, tick_lo(offsetof(struct rv32rec_tick, sh))));
		emit(g, SRL(T1, T1, T2));
		emit(g, LW(T0, S0, OFF(cycle)));
		emit(g, ADD(T0, T0, T1));
		done = g->p;
		emit(g, JAL(X0, 0));
		patch(off, g->p);
	}
	if (narrow) {
		emit(g, LW(T0, S0, OFF(subCycleStep)));
		emit(g, MUL(T1, T1, T0));
		emit(g, LW(T0, S0, OFF(subCycle)));
		emit(g, ADD(T1, T1, T0));
		emit(g, SRLI(T1, T1, 16));
		emit(g, LW(T0, S0, OFF(cycle)));
		emit(g, ADD(T0, T0, T1));
	} else
		cycle_at(g);
	if (done)
		patch(done, g->p);
}

/* SXYP reads, IRGB/ORGB and FLAG accesses keep their helpers. */
static inline __attribute__((always_inline)) int cop2_inline(int k, int rd)
{
	switch (k) {
	case 0: return rd != 15 && rd != 28 && rd != 29;
	case 2: return rd != 28;
	case 3: return rd != 31;
	}
	return 1;
}

/* MFC2 of data register rd into r, with the write-back of the sign or
   zero extended value as MFC2() does it. */
static void cp2_read(struct gen *g, int rd, int r)
{
	switch (rd) {
	case 1: case 3: case 5: case 8: case 9: case 10: case 11:
		emit(g, LH(r, S0, OFF(CP2D.r[rd])));
		emit(g, SW(r, S0, OFF(CP2D.r[rd])));
		break;
	case 7: case 16: case 17: case 18: case 19:
		emit(g, LHU(r, S0, OFF(CP2D.r[rd])));
		emit(g, SW(r, S0, OFF(CP2D.r[rd])));
		break;
	default:
		emit(g, LW(r, S0, OFF(CP2D.r[rd])));
	}
}

/* MTC2 of r into data register rd: SXYP pushes the SXY FIFO, LZCS sets
   LZCR, register 31 keeps its value. Uses t1 and t2; r is neither. */
static void cp2_write(struct gen *g, int rd, int r)
{
	if (rd == 15) {
		emit(g, LW(T1, S0, OFF(CP2D.r[13])));
		emit(g, LW(T2, S0, OFF(CP2D.r[14])));
		emit(g, SW(T1, S0, OFF(CP2D.r[12])));
		emit(g, SW(T2, S0, OFF(CP2D.r[13])));
		emit(g, SW(r, S0, OFF(CP2D.r[14])));
		emit(g, SW(r, S0, OFF(CP2D.r[15])));
	} else if (rd == 30) {
		/* LZCR = 1 + clrsb(LZCS): clz(v ^ v >> 31), 32 for 0 and -1 */
		emit(g, SW(r, S0, OFF(CP2D.r[30])));
		emit(g, SRAI(T1, r, 31));
		emit(g, XOR(T1, r, T1));
		emit(g, CLZ(T1, T1));
		emit(g, SW(T1, S0, OFF(CP2D.r[31])));
	} else if (rd != 31)
		emit(g, SW(r, S0, OFF(CP2D.r[rd])));
}

/* The fewest whole cycles from the instruction at pc to the one at
   g->at.pc on the straight path: stalls and helpers only add cycles. */
static unsigned step_cycles(const struct gen *g, u32 pc)
{
	return (u64)((g->at.pc - pc) / 4) * g->env->step >> 16;
}

/* The fewest instructions after which a busy cycle lat cycles after the
   cycle is past */
static unsigned thr_counts(const struct gen *g, unsigned lat)
{
	return ((((u64)lat + 1) << 16) + g->env->step - 1) / g->env->step;
}

/* Returns nonzero when the COP2 transfer at g->at.pc may stall, that is
   gteBusyCycle - cycle may be 0..44 there. After a transfer, busy is at
   most the cycle. The busy cycle of a command gte_lat or more words back
   is past, as each instruction adds a cycle.
   Without the check, a busy cycle in the past stays where it is;
   gteCheckStall() would set it to the cycle. Both values give the same
   result in every later check while they are less than 2^32 - 44 cycles
   old; psxBranchTest() keeps them younger. Otherwise, as for a command
   (cmd), more than gte_lat cycles must pass: a stall of 0 cycles still
   updates the budget. */
static int gte_may_stall(const struct gen *g, int cmd)
{
	switch (g->gte) {
	case GS_IDLE:
		return 0;
	case GS_CMD:
		if (!cmd && g->env->step1 && (g->at.pc - g->gte_pc) / 4 >= g->gte_lat)
			return 0;
		return step_cycles(g, g->gte_pc) <= g->gte_lat;
	}
	return 1;
}

/* The same for MFHI and MFLO */
static int md_may_stall(const struct gen *g)
{
	switch (g->md) {
	case GS_IDLE:
		return 0;
	case GS_CMD:
		return step_cycles(g, g->md_pc) <= g->md_lat;
	}
	return 1;
}

/* A command's busy cycle is pending while its latency may last: each
   instruction adds at least step cycles. A site before the instruction at
   g->at.pc (an exit, a guard) is one instruction earlier than a transfer's
   check there, so the instructions after the command are counted without
   it. After its latency, busy is below the cycle, as any busy cycle stored
   before it, and both give the same result in every later check. */
static int busy_live(const struct gen *g)
{
	u32 d = (g->at.pc - g->bz_pc) / 4;

	return d < 2 || ((u64)(d - 1) * g->env->step >> 16) <= g->bz_lat;
}

/* Stores gteBusyCycle = the cycle at n instructions pending + lat; with
   chk, not when a slow path stored it already. Uses t0-t2. */
static void busy_emit(struct gen *g, unsigned n, unsigned lat, int chk)
{
	u8 *b = NULL;

	if (chk) {
		emit(g, LW(T0, SP, FRAME_BZ));
		b = g->p;
		emit(g, BNE(T0, X0, 0));
	}
	cycle_now(g, n);
	emit(g, ADDI(T0, T0, lat));
	emit(g, SW(T0, S0, OFF(gteBusyCycle)));
	if (b)
		patch(b, g->p);
}

/* Stores the pending busy cycle where it may be read or its cycle base
   may move; drops it once past. */
static void busy_store(struct gen *g)
{
	if (g->bz && busy_live(g))
		busy_emit(g, g->bz_n, g->bz_lat, g->bz_slow);
	g->bz = 0;
}

/* Before an instruction that may have a slow path while a busy cycle is
   pending: clears the flag its slow paths set, on every path to them */
static void busy_slow_ahead(struct gen *g)
{
	if (g->bz && !g->bz_slow && busy_live(g)) {
		emit(g, SW(X0, SP, FRAME_BZ));
		g->bz_slow = 1;
	}
}

/* The same in a slow path or trap of site st, which then sets the flag:
   the path may move the cycle before it joins the block again. With
   call, through the shared busy_set routine (cold exits; uses ra). */
static void busy_store_site(struct gen *g, const struct rv32_site *st, int call)
{
	const struct rv32rec_env *e = g->env;

	if (!st->busy)
		return;
	if (call && e->busy_set) {
		uintptr_t fn = e->busy_set - (st->busy_chk ? 8 : 0);
		u32 at, to = e->copy + (u32)(fn - e->shared);

		assert(st->busy_n < 256);
		/* With tick_live, ticks in 16 bits (RV32REC_TICK_STMAX) */
		if (e->tick_live)
			li(g, T1, tk(g, st->busy_n) | (u32)st->busy_lat << 16);
		else
			li(g, T1, st->busy_n | st->busy_lat << 8);
		at = e->code_seen + (u32)((uintptr_t)g->p - e->code_host);
		if (!g->build && e->copy && (s32)(to - at) >= -(1 << 20)
		    && (s32)(to - at) < (1 << 20))
			emit(g, JAL(RA, to - at));
		else {
			li(g, RA, fn);
			emit(g, JALR(RA, RA, 0));
		}
		return;
	}
	busy_emit(g, st->busy_n, st->busy_lat, st->busy_chk);
	emit(g, ADDI(T0, X0, 1));
	emit(g, SW(T0, SP, FRAME_BZ));
}

/* Jumps to shared routine fn: its copy in this code region when jal
   reaches, else through t2. */
static void shared_jump(struct gen *g, uintptr_t fn)
{
	const struct rv32rec_env *e = g->env;
	u32 at = e->code_seen + (u32)((uintptr_t)g->p - e->code_host);
	u32 to = e->copy + (u32)(fn - e->shared);

	if (!g->build && e->copy && (s32)(to - at) >= -(1 << 20)
	    && (s32)(to - at) < (1 << 20))
		emit(g, JAL(X0, to - at));
	else {
		li(g, T2, fn);
		emit(g, JALR(X0, T2, 0));
	}
}

/* With the threshold at frame word off and n instructions pending:
   a branch taken when the unit cannot stall, to patch past the test */
static u8 *thr_skip(struct gen *g, int off, unsigned n)
{
	u8 *b;

	emit(g, LW(T1, SP, off));
	n = tk(g, n);
	if (n && fits12(n))
		emit(g, ADDI(T0, S3, n));
	else if (n) {
		li(g, T0, n);
		emit(g, ADD(T0, S3, T0));
	}
	b = g->p;
	emit(g, BGEU(n ? T0 : S3, T1, 0));
	return b;
}

/* Sets the threshold at frame word off for a busy cycle lat cycles after
   the cycle, n instructions pending */
static void thr_set(struct gen *g, int off, unsigned n, unsigned lat)
{
	u32 t = tk(g, n + thr_counts(g, lat));

	if (fits12(t))
		emit(g, ADDI(T0, S3, t));
	else {
		li(g, T0, t);
		emit(g, ADD(T0, S3, T0));
	}
	emit(g, SW(T0, SP, off));
}

/* A check whose busy cycle is still pending (g->bz) on the straight
   path: s3, subCycle and step stay since the command (a stall_add moves
   the cycle only), so busy - now is lat - floor((A mod 2^16 + d step)
   / 2^16) with A = (s3 + bz_n) step + subCycle and d the instructions
   run since. Not in step blocks, delay slots and built paths. */
static int stall_phase_ok(const struct gen *g)
{
	return g->env->stalls && g->bz && busy_live(g) && !g->step && !g->at.bd && !g->build;
}

/* That check at n instructions pending: a difference above 0 stalls
   through stall_add; at 0 the routine would change nothing. Busy is
   not stored: it is then at most the cycle, as the routine leaves it.
   After a slow path that stored busy (FRAME_BZ), old() runs. Uses
   t0-t2. */
static void stall_command(struct gen *g, unsigned n, unsigned lat);

#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
/* Host tests: at p, register reg holds the check's busy - now, for a
   transfer (cmd 0) or a command */
void (*rv32rec_phase_hook)(const void *p, int cmd, int reg);
#endif

static void stall_phase(struct gen *g, unsigned n, unsigned lat,
	void (*old)(struct gen *g, unsigned n, unsigned lat))
{
	/* ds = k 2^16 + dl. With x = A mod 2^16 and left = lat - k > 0 (so
	   ds < 2^23, no wrap): busy - now = left - (x + dl >= 2^16) = (left -
	   1) + (x < 2^16 - dl), and left when dl = 0. Else the full form. */
	u32 ds = (n - g->bz_n) * g->env->step, dl = ds & 0xffff;
	s32 left = (s32)g->bz_lat - (s32)(ds >> 16);
	/* left <= 0 (with ds < 2^32 - 2^16, no wrap): busy - now <= left,
	   never a stall; only a slow path's stored busy cycle is checked */
	int none = left <= 0 && ds < 0xffff0000u;
	u8 *slow = NULL, *skip = NULL, *done;

	if (none) {
		/* After a slow path stored the busy cycle, old() still runs: it
		   stalls never here, but a transfer's check stores busy = now,
		   which keeps gteBusyCycle as without this case. */
		if (g->bz_slow) {
			emit(g, LW(T0, SP, FRAME_BZ));
			skip = g->p;
			emit(g, BEQ(T0, X0, 0));
			old(g, n, lat);
			patch(skip, g->p);
		}
		return;
	}
	if (g->bz_slow) {
		emit(g, LW(T0, SP, FRAME_BZ));
		slow = g->p;
		emit(g, BNE(T0, X0, 0));
	}
	if (!dl && left > 0) {
		/* busy - now = left whatever the phase */
		emit(g, ADDI(T1, X0, left));
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
		if (rv32rec_phase_hook)
			rv32rec_phase_hook(g->p, old == stall_command, T1);
#endif
		goto add;
	}
	if (fits12(tk(g, g->bz_n)))
		emit(g, ADDI(T1, S3, tk(g, g->bz_n)));
	else {
		li(g, T1, tk(g, g->bz_n));
		emit(g, ADD(T1, S3, T1));
	}
	if (g->env->tick) {
		/* (s3 + bz_n st) << q is A less the low q bits of subCycle:
		   dl and ds are multiples of 2^q, so neither test below
		   changes (struct rv32rec_tick) */
		if (g->env->tick_q)
			emit(g, SLLI(T1, T1, g->env->tick_q));
	} else {
		emit(g, LW(T2, S0, OFF(subCycleStep)));
		emit(g, MUL(T1, T1, T2));
		emit(g, LW(T2, S0, OFF(subCycle)));
		emit(g, ADD(T1, T1, T2));
	}
	emit(g, ZEXT_H(T1, T1));
	if (left > 0 && left - 1 < 2048) {
		li(g, T2, 0x10000 - dl);
		emit(g, SLTU(T1, T1, T2));
		if (left > 1)
			emit(g, ADDI(T1, T1, left - 1));
	} else {
		li(g, T2, ds);
		emit(g, ADD(T1, T1, T2));
		emit(g, SRLI(T1, T1, 16));
		emit(g, ADDI(T2, X0, g->bz_lat));
		emit(g, SUB(T1, T2, T1));
	}
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
	if (rv32rec_phase_hook)
		rv32rec_phase_hook(g->p, old == stall_command, T1);
#endif
	/* At left > 1 the stall is certain */
	if (left <= 1) {
		skip = g->p;
		emit(g, BGE(X0, T1, 0));
	}
add:
	if (g->env->tick && !g->build
#ifdef RV32REC_T1_TEST
	    && g->env->tick_add
#endif
	    ) {
		/* Add stall cycles to s3 in ticks. */
		if (16 - g->env->tick_q)
			emit(g, SLLI(T1, T1, 16 - g->env->tick_q));
		emit(g, ADD(S3, S3, T1));
		call_done(g, RV32_CALL_STALL_ADD);
	} else
		call_to(g, RV32_CALL_STALL_ADD, g->env->stall_add);
	if (skip)
		patch(skip, g->p);
	if (!slow)
		return;
	done = g->p;
	emit(g, JAL(X0, 0));
	patch(slow, g->p);
	old(g, n, lat);
	patch(done, g->p);
}

/* The routine checks, for a transfer and for a command */
static void stall_transfer(struct gen *g, unsigned n, unsigned lat)
{
	u8 *skip = thr_skip(g, FRAME_TG, n);

	(void)lat;
	busy_store(g);
	call_count(g, RV32_CALL_STALL, n);
	call_to(g, RV32_CALL_STALL, g->env->stall);
	patch(skip, g->p);
}

static void stall_command(struct gen *g, unsigned n, unsigned lat)
{
	u8 *skip = thr_skip(g, FRAME_TG, n);

	busy_store(g);
	li(g, A2, lat);
	call_count(g, RV32_CALL_STALL_CMD, n);
	call_to(g, RV32_CALL_STALL_CMD, g->env->stall_cmd);
	patch(skip, g->p);
}

/* Emits a transfer with n instructions pending. With stalls enabled and
   unless gte_may_stall() says no, the shared check adds a stall to the
   cycle count and sets gteBusyCycle to the cycle, also for rt = 0.
   src holds the MTC2/CTC2 value; MFC2/CFC2 write load_dest(). */
static void emit_cop2_inline(struct gen *g, u32 code, unsigned n, int src)
{
	int k = cop2_index(code), rd = code >> 11 & 31;

	if (g->env->stalls && gte_may_stall(g, 0)) {
		if (stall_phase_ok(g))
			stall_phase(g, n, 0, stall_transfer);
		else
			stall_transfer(g, n, 0);
		emit(g, SW(X0, SP, FRAME_TG));
	}
	/* After the check, or without one, busy is at most the cycle. */
	g->bz = 0;
	switch (k) {
	case 0:
		cp2_read(g, rd, load_dest(g));
		break;
	case 1:
		emit(g, LW(load_dest(g), S0, OFF(CP2C.r[rd])));
		break;
	case 2:
		cp2_write(g, rd, src);
		break;
	case 3:
		switch (rd) {
		case 4: case 12: case 20: case 26: case 27: case 29: case 30:
			emit(g, SEXT_H(A1, src));
			src = A1;
		}
		emit(g, SW(src, S0, OFF(CP2C.r[rd])));
		/* The GTE routines and handlers check the register's group
		   again: one store per group until a GTE command, join or
		   branch */
		if (rv32rec_gte_group(rd)) {
			int b = rv32rec_gte_group(rd) >> 8 & 1;

			if (!(g->gte_clr >> b & 1))
				emit(g, SB(X0, SP, KNOWN_SP + b));
			g->gte_clr |= 1u << b;
		}
		break;
	}
}

/* T1 pointers saved over a call (F2) */
struct hp_save {
	unsigned n;
	u8 k[POOL];
	s8 tag[POOL];
};

/* Before a call that clobbers the pool: saves the T1 pointers that later
   accesses of the plan use (t1_keep_at), in FRAME_HPA */
static void hp_save(struct gen *g, struct hp_save *s)
{
	unsigned i = (g->at.pc - g->bpc) / 4;
	u32 keep = 0;

	s->n = 0;
	if (RV32REC_F2 && g->env->t1 && t1_planned && !g->step && !g->dyn
	    && plan_pc == g->bpc && g->at.pc >= g->bpc && i < plan_n)
		keep = t1_keep_at[i];
	for (unsigned m = g->hp_mask; m; m &= m - 1) {
		unsigned k = __builtin_ctz(m);

		if (keep >> (g->cached[k] - 31) & 1) {
			s->k[s->n] = k;
			s->tag[s->n++] = g->cached[k];
		}
	}
	assert(s->n <= HP_MAX);
	for (unsigned j = 0; j < s->n; j++)
		emit(g, SW(pool[s->k[j]], SP, FRAME_HPA + 4 * j));
}

/* After the call: the saved pointers are back in their slots */
static void hp_restore(struct gen *g, const struct hp_save *s)
{
	for (unsigned j = 0; j < s->n; j++) {
		emit(g, LW(pool[s->k[j]], SP, FRAME_HPA + 4 * j));
		g->cached[s->k[j]] = s->tag[j];
		g->hp_mask |= 1u << s->k[j];
	}
}

/* Emits a transfer or calls its helper with n instructions pending.
   MFC2/CFC2 inline write load_dest(), the helper returns the value in
   a0. */
static void emit_cop2(struct gen *g, u32 code, unsigned n)
{
	int k = cop2_index(code), rd = code >> 11 & 31, r = A1;

	cache_begin(g);
	if (k >= 2) {
		r = get(g, code >> 16 & 31, A1);
		/* The inline write reads r: the stall routine keeps the pool
		   and the fixed registers. The helper takes a1. */
		if (r != A1 && !cop2_inline(k, rd)) {
			emit(g, ADDI(A1, r, 0));
			r = A1;
		}
	}
	if (cop2_inline(k, rd))
		emit_cop2_inline(g, code, n, r);
	else {
		struct hp_save hs;

		busy_store(g);
		hp_save(g, &hs);
		call_pre(g, k < 2 ? RV32_CALL_MFC2 : RV32_CALL_MTC2);
		emit(g, ADDI(C2, X0, rd));
		call_count(g, k < 2 ? RV32_CALL_MFC2 : RV32_CALL_MTC2, n);
		call_to(g, k < 2 ? RV32_CALL_MFC2 : RV32_CALL_MTC2, g->env->cop2[k]);
		hp_restore(g, &hs);
	}
	g->gte = GS_IDLE;
}

static void slow_branch(struct gen *g, struct slow *sl, int *site, u32 w);

/* The GTE commands gte.c has a handler for; each writes FLAG */
static int gte_writes_flag(u32 code)
{
	static const u32 ops[2] = {
		/* 01 06 0c, 10-14 16 1b 1c 1e */
		1u << 0x01 | 1u << 0x06 | 1u << 0x0c | 1u << 0x10 | 1u << 0x11 | 1u << 0x12
		| 1u << 0x13 | 1u << 0x14 | 1u << 0x16 | 1u << 0x1b | 1u << 0x1c | 1u << 0x1e,
		/* 20, 28-2a, 2d 2e, 30, 3d-3f */
		1u << 0 | 1u << 8 | 1u << 9 | 1u << 10 | 1u << 13 | 1u << 14 | 1u << 16
		| 1u << 29 | 1u << 30 | 1u << 31,
	};

	return code >> 25 == 0x25 && ops[(code & 0x3f) >> 5] >> (code & 31) & 1;
}

/* FLAG of the GTE command at i is dead when, on the straight path after
   it, the next GTE command writes FLAG and nothing between can read FLAG
   or leave generated code: only ALU ops without traps, MULT/DIV and HI/LO
   moves, and inline COP2 transfers other than CFC2/CTC2 31. Branches,
   memory, traps, helpers and the block end keep FLAG live. Returns that
   command's index, or 0. */
static unsigned flag_dead_until(const u32 *src, unsigned i, unsigned count)
{
	for (unsigned j = i + 1; j < count; j++) {
		u32 c = src[j], op = c >> 26, rd = c >> 11 & 31;

		if (gte_writes_flag(c))
			return j;
		if (op == 0) {
			switch (c & 0x3f) {
			case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
			case 0x10: case 0x11: case 0x12: case 0x13:
			case 0x18: case 0x19: case 0x1a: case 0x1b:
			case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
			case 0x2a: case 0x2b:
				continue;
			}
			return 0;
		}
		if (op >= 0x09 && op <= 0x0f)
			continue;
		if (op == 0x12 && !(c >> 25 & 1)) {
			int k = cop2_index(c);

			if (k >= 0 && cop2_inline(k, rd) && !((k == 1 || k == 3) && rd == 31))
				continue;
		}
		return 0;
	}
	return 0;
}

/* A GTE command with n instructions still to add: its stall check, then
   its handler, or the flagless handler h_nf when nonzero. The command
   reads no GPR. */
static void emit_gte(struct gen *g, u32 code, unsigned n, u32 h_nf)
{
	unsigned lat = g->env->stalls ? g->env->gte_cycles[code & 0x3f] : 0;
	int nclip = g->env->gte_nclip && g->env->nclip && (code & 0x3f) == 0x06;
	/* RTPS with sf = 1, lm = 0 */
	int rtps = !nclip && !h_nf && g->env->rtps && (code & 0x3f) == 0x01
		&& (code >> 19 & 1) && !(code >> 10 & 1);
	/* MVMVA but mx = 3 and cv = 2 (gte.c's quirks); also for h_nf: the
	   routine's FLAG is the exact one */
	unsigned mx = code >> 17 & 3, mv_v = code >> 15 & 3, cv = code >> 13 & 3;
	int mvmva = g->env->mvmva[0] && (code & 0x3f) == 0x12 && mx != 3 && cv != 2;
	/* RTPT with sf = 1 */
	int rtpt = !nclip && g->env->rtpt[0] && (code & 0x3f) == 0x30 && (code >> 19 & 1);
	/* DPCS with sf = 1 (one copy, far call) */
	int dpcs = g->env->dpcs[code >> 10 & 1] && (code & 0x3f) == 0x10 && (code >> 19 & 1);
	/* DCPL with sf = 1 (one copy, far call) */
	int dcpl = g->env->dcpl[code >> 10 & 1] && (code & 0x3f) == 0x29 && (code >> 19 & 1);
	/* GPF with sf = 1 (one copy, far call) */
	int gpf = g->env->gpf[code >> 10 & 1] && (code & 0x3f) == 0x3d && (code >> 19 & 1);
	struct hp_save hs;

	cache_begin(g);
	if (!nclip && !rtps && !mvmva && !rtpt && !dpcs && !dcpl && !gpf) {
		li(g, A1, code);
		li(g, A3, h_nf ? h_nf : g->env->gte_handler(code));
	}
	if (g->env->stalls) {
		u8 *skip = NULL, *done = NULL;

		if (gte_may_stall(g, 1) && stall_phase_ok(g))
			stall_phase(g, n, lat, stall_command);
		else if (gte_may_stall(g, 1)) {
			/* After any stall, busy = now + a2 (rv32rec_shared()) */
			skip = thr_skip(g, FRAME_TG, n);
			/* The routine reads the last command's busy cycle; on the
			   skip path it is past. */
			busy_store(g);
			li(g, A2, lat);
			call_count(g, RV32_CALL_STALL_CMD, n);
			call_to(g, RV32_CALL_STALL_CMD, g->env->stall_cmd);
			done = g->p;
			emit(g, JAL(X0, 0));
			patch(skip, g->p);
		}
		/* The busy cycle waits for a reader (busy_store()), except in
		   step blocks and delay slots */
		g->bz = 0;
		if (g->step || g->at.bd) {
			cycle_now(g, n);
			emit(g, ADDI(T0, T0, lat));
			emit(g, SW(T0, S0, OFF(gteBusyCycle)));
		} else {
			g->bz = 1;
			g->bz_n = n;
			g->bz_lat = lat;
			g->bz_pc = g->at.pc;
			g->bz_slow = 0;
		}
		if (done)
			patch(done, g->p);
		thr_set(g, FRAME_TG, n, lat);
	}
	/* The generated GTE routines but RTPT keep the pool. */
	hs.n = 0;
	if (!nclip && !rtps && !mvmva && !dpcs && !dcpl && !gpf)
		hp_save(g, &hs);
	if (dpcs) {
		li(g, RA, g->env->dpcs[code >> 10 & 1]);
		emit(g, JALR(RA, RA, 0));
		call_done(g, RV32_CALL_DPCS);
	} else if (dcpl) {
		li(g, RA, g->env->dcpl[code >> 10 & 1]);
		emit(g, JALR(RA, RA, 0));
		call_done(g, RV32_CALL_DCPL);
	} else if (gpf) {
		li(g, RA, g->env->gpf[code >> 10 & 1]);
		emit(g, JALR(RA, RA, 0));
		call_done(g, RV32_CALL_GPF);
	} else if (nclip)
		call_to(g, RV32_CALL_NCLIP, g->env->nclip);
	else if (rtpt)
		call_to(g, RV32_CALL_RTPT, g->env->rtpt[code >> 10 & 1]);
	else if (mvmva) {
		/* x28, x29, x10, x14, x11, x15 (rv32rec.h mvmva) */
		emit(g, ADDI(A2, S0, OFF(CP2C.r[8 * mx])));
		emit(g, ADDI(A3, S0, mv_v == 3 ? OFF(CP2D.r[9]) : OFF(CP2D.r[2 * mv_v])));
		if (cv != 3)
			emit(g, ADDI(A0, S0, OFF(CP2C.r[8 * cv + 5])));
		emit(g, ADDI(T0, X0, RV32REC_GTE_MATRIX(mx)
			| (cv == 3 ? 0 : RV32REC_GTE_VECTOR(cv))));
		call_to(g, RV32_CALL_MVMVA, g->env->mvmva[(code >> 19 & 1) << 3
				| (code >> 10 & 1) << 2 | (cv == 3) << 1 | (mv_v == 3)]);
	}
	else if (rtps)
		call_to(g, RV32_CALL_RTPS, g->env->rtps);
	else {
		flush_main(g);
		emit(g, ADDI(A0, S0, OFF(CP2)));
		c_call(g, A3);
		call_done(g, RV32_CALL_GTE_H);
	}
	hp_restore(g, &hs);
	if (g->env->stalls) {
		g->gte = GS_CMD;
		g->gte_lat = lat;
		g->gte_pc = g->at.pc;
	}
}

/* Returns the index in env->muldiv of MFHI, MFLO, MULT, MULTU, DIV or
   DIVU, or -1. */
static int muldiv_index(u32 code)
{
	if (code >> 26)
		return -1;
	switch (code & 0x3f) {
	case 0x10: return 0;
	case 0x12: return 1;
	case 0x18: case 0x19: case 0x1a: case 0x1b: return 2 + (code & 3);
	}
	return -1;
}

/* Returns nonzero for MTHI and MTLO. */
static int is_mthilo(u32 code)
{
	return !(code >> 26) && ((code & 0x3f) == 0x11 || (code & 0x3f) == 0x13);
}

/* MTHI and MTLO write HI or LO directly. */
static void emit_mthilo(struct gen *g, u32 code)
{
	int a;

	cache_begin(g);
	a = get(g, code >> 21 & 31, T0);
	emit(g, SW(a, S0, GPR((code & 0x3f) == 0x11 ? 33 : 32)));
}

#ifdef RV32REC_T1_TEST
/* 0: the stall_add slow path, as with instruction counts */
int rv32rec_md_add = 1;
#endif
/* The multiply and divide stall is added to s3 in the block (ticks). */
static int md_tick_add(const struct gen *g)
{
	return g->env->tick && !g->build
#ifdef RV32REC_T1_TEST
		&& g->env->tick_add && rv32rec_md_add
#endif
		;
}

/* MULT, MULTU, DIV, DIVU, MFHI and MFLO with n instructions still to add,
   as the interpreter runs them, with the multiply and divide stall unless
   DisableStalls. MFHI and MFLO leave the value in a0; a stall adds its
   cycles to s3 (ticks) or in stall_add on a slow path. */
static void emit_muldiv(struct gen *g, u32 code, unsigned n)
{
	int k = muldiv_index(code), a, b;
	u8 *br[2];

	cache_begin(g);
	if (k < 2) {
		struct slow *sl = NULL;

		u8 *skip = NULL;
		/* After a MULT or DIV on this path, busy is at most 37 cycles
		   ahead: the check leaves it at most the cycle. */
		int known = g->md != GS_UNKNOWN;

		if (g->env->stalls && md_may_stall(g)) {
			/* Stalls when 0 < busy - cycle <= 37: t1 = busy - cycle
			   cycles. At 0, busy is the cycle: no later stall. */
			skip = thr_skip(g, FRAME_TM, n);
			if (md_tick_add(g)) {
				struct rv32_site st;
				u8 *none;

				/* Ticks: the stall goes to s3 here, with no call
				   (the cached registers stay); the threshold
				   is over on both ways. A pending busy cycle is
				   stored before the stall moves its base, as in
				   a slow path (ra holds the stall). */
				site_here(g, &st, n - 1, RV32_PH_DURING);
				assert(!st.busy || g->bz_slow);
				cycle_now(g, n);
				emit(g, LW(T1, S0, OFF(muldivBusyCycle)));
				emit(g, SUB(T1, T1, T0));
				emit(g, ADDI(T2, T1, -1));
				emit(g, SLTIU(T2, T2, 37));
				none = g->p;
				emit(g, BEQ(T2, X0, 0));
				if (st.busy) {
					emit(g, ADDI(RA, T1, 0));
					busy_store_site(g, &st, 0);
					emit(g, ADDI(T1, RA, 0));
				}
				if (16 - g->env->tick_q)
					emit(g, SLLI(T1, T1, 16 - g->env->tick_q));
				emit(g, ADD(S3, S3, T1));
				patch(none, g->p);
				if (known)
					emit(g, SW(X0, SP, FRAME_TM));
				patch(skip, g->p);
				goto value;
			}
			sl = slow_add(g, RV32_CALL_STALL_ADD, g->env->stall_add, n);
			cycle_now(g, n);
			emit(g, LW(T1, S0, OFF(muldivBusyCycle)));
			emit(g, SUB(T1, T1, T0));
			emit(g, ADDI(T2, T1, -1));
			emit(g, SLTIU(T2, T2, 37));
			if (tail_far) {
				emit(g, BEQ(T2, X0, 8));
				sl->site[0] = g->p;
				emit(g, JAL(X0, 0));
			} else {
				sl->site[0] = g->p;
				rel.far = 1;
				emit(g, BNE(T2, X0, 0));
				rel.far = 0;
			}
			site_regs(g, &sl->st);
			sl->regs = 1;
			if (known)
				emit(g, SW(X0, SP, FRAME_TM));
			patch(skip, g->p);
		}
		/* After stall_add, the slow path returns to the load. */
		if (sl)
			sl->cont = g->p;
value:
		emit(g, LW(A0, S0, GPR(k ? 32 : 33)));
		if (known)
			g->md = GS_IDLE;
		return;
	}
	a = get(g, code >> 21 & 31, T0);
	b = get(g, code >> 16 & 31, T1);
	switch (k) {
	case 2: case 3:
		emit(g, MUL(T0, a, b));
		emit(g, SW(T0, S0, GPR(32)));
		emit(g, k == 2 ? MULH(T0, a, b) : MULHU(T0, a, b));
		emit(g, SW(T0, S0, GPR(33)));
		if (!g->env->stalls)
			return;
		/* The interpreter uses clz(v | 1) < 11 and < 22. Test bits
		   21..31 and 10..31 directly, including v == 0. */
		if (k == 2) {
			emit(g, SRAI(A1, a, 21));
			emit(g, XOR(A1, a, A1));
			a = A1;
		}
		emit(g, SRLI(A2, a, 21));
		emit(g, SLTIU(A1, a, 1024));
		emit(g, SLTU(A2, X0, A2));
		/* 11 + 4 * ((v >= 2^21) - (v < 2^10)) */
		emit(g, SUB(A1, A2, A1));
		emit(g, SLLI(A1, A1, 2));
		break;
	case 4:
		/* RV32 gives rs and -1 for a zero divisor and the PS1 results
		   for INT_MIN / -1; LO is 1 for a negative rs over zero. */
		emit(g, DIV(T0, a, b));
		emit(g, REM(T1, a, b));
		br[0] = g->p;
		emit(g, BNE(b, X0, 0));
		br[1] = g->p;
		emit(g, BGE(a, X0, 0));
		emit(g, ADDI(T0, X0, 1));
		patch(br[0], g->p);
		patch(br[1], g->p);
		emit(g, SW(T0, S0, GPR(32)));
		emit(g, SW(T1, S0, GPR(33)));
		break;
	case 5:
		/* RV32 gives the PS1 results for a zero divisor. */
		emit(g, DIVU(T0, a, b));
		emit(g, REMU(T1, a, b));
		emit(g, SW(T0, S0, GPR(32)));
		emit(g, SW(T1, S0, GPR(33)));
		break;
	}
	if (!g->env->stalls)
		return;
	cycle_now(g, n);
	if (k < 4) {
		emit(g, ADD(T0, A1, T0));
		emit(g, ADDI(T0, T0, 11));
	} else
		emit(g, ADDI(T0, T0, 37));
	emit(g, SW(T0, S0, OFF(muldivBusyCycle)));
	g->md = GS_CMD;
	g->md_lat = k < 4 ? 15 : 37;
	g->md_pc = g->at.pc;
	thr_set(g, FRAME_TM, n, g->md_lat);
}

/* The conditional branch w (offset 0) to the slow path of sl; with the
   long forms (tail_far), the opposite branch over a jump. Slow paths sit
   in the tail, out of a compressed branch's reach. */
static void slow_branch(struct gen *g, struct slow *sl, int *site, u32 w)
{
	if (tail_far) {
		emit(g, (w ^ 1u << 12) | b_type(8, 0, 0, 0));
		sl->site[(*site)++] = g->p;
		emit(g, JAL(X0, 0));
	} else {
		sl->site[(*site)++] = g->p;
		rel.far = 1;
		emit(g, w);
		rel.far = 0;
	}
}

/* The store with index k of v to off(base) */
static void store_at(struct gen *g, int k, int v, int base, int off)
{
	switch (k) {
	case 0: emit(g, SB(v, base, off)); break;
	case 1: emit(g, SH(v, base, off)); break;
	case 2: emit(g, SW(v, base, off)); break;
	}
}

/* SWL (swr = 0) or SWR of v into the word at off(t0) for the address in
   a1, with the bytes doSWL() and doSWR() write. Uses t1, t2 and a0. */
static void partial_merge(struct gen *g, int swr, int v, int off)
{
	/* SWL: (old & ~(0xffffffff >> s)) | v >> s, s = 8 * (3 - a1 % 4);
	   SWR: (old & ~(0xffffffff << s)) | v << s, s = 8 * (a1 % 4) */
	emit(g, ANDI(T1, A1, 3));
	if (!swr)
		emit(g, XORI(T1, T1, 3));
	emit(g, SLLI(T1, T1, 3));
	emit(g, LW(A0, T0, off));
	emit(g, ADDI(T2, X0, -1));
	emit(g, swr ? SLL(T2, T2, T1) : SRL(T2, T2, T1));
	emit(g, ANDN(A0, A0, T2));
	emit(g, swr ? SLL(T2, v, T1) : SRL(T2, v, T1));
	emit(g, OR(A0, A0, T2));
	emit(g, SW(A0, T0, off));
}

/* Stores code directly, or through its helper with n instructions still
   to add. In a delay slot, a0 is then the helper's exit flag. Otherwise
   the slow path exits with pc = next when the helper asks.
   Direct RAM stores need a page_code byte of 0. The first 2 MiB of KSEG0
   are inline, the KUSEG scratchpad is in the block tail, and the shared
   routine of the slow path tries the other scratchpad windows and RAM
   through the write LUT. A constant address in RAM tests its page_code
   byte only; one in the scratchpad stores at once; one in the I/O page
   goes to the helper. The slow path gets the address in a1 and the value
   in a2. */
static void emit_store(struct gen *g, u32 code, unsigned n, int slot, u32 next)
{
	int k = store_index(code), size = 1 << k, site = 3, v, img;
	u32 tags = (u32)g->env->page_code;
	u32 a = 0, phys, host;
	struct slow *sl;
	int known = const_addr(g, &a);
	s32 lo;

	if (!slot && g->t1 && t1_store(g, code, n, next))
		return;
	cache_begin(g);
	phys = a & 0x1fffffff;
	if (known && (a >> 29 == 0 || a >> 29 == 4 || a >> 29 == 5)
	    && phys >> 10 == 0x1f800000 >> 10) {
		/* The scratchpad, low bits masked as psxmem.c does */
		host = (u32)g->env->hw + (phys & (0x400 - size));
		lo = (s32)(host << 20) >> 20;
		v = get(g, code >> 16 & 31, A2);
		emit(g, LUI(T0, host - (u32)lo));
		store_at(g, k, v, T0, lo);
		if (slot)
			emit(g, ADDI(A0, X0, 0));
		return;
	}
	sl = slow_add(g, RV32_CALL_STORE, g->env->store[k], n);
	sl->spad = g->env->spad_store[k];
	if (!slot) {
		sl->exit = 1;
		sl->next = next;
	}
	if (known && ((phys >> 16 == 0x1f80)
	    || (!(a & (size - 1)) && (host = const_host(g, a))))) {
		v = get(g, code >> 16 & 31, A2);
		site_regs(g, &sl->st);
		sl->regs = 1;
		sl->value = v;
		sl->addr_known = 1;
		sl->addr = a;
		sl->spad = 0;
		if (phys >> 16 == 0x1f80) {
			/* I/O */
			sl->site[site++] = g->p;
			emit(g, JAL(X0, 0));
			sl->cont = g->p;
			return;
		}
		/* RAM */
		tags += (phys & 0x1fffff) >> 12;
		lo = (s32)(tags << 20) >> 20;
		emit(g, LUI(T0, tags - (u32)lo));
		emit(g, LBU(T0, T0, lo));
		slow_branch(g, sl, &site, BNE(T0, X0, 0));
		lo = (s32)(host << 20) >> 20;
		emit(g, LUI(T0, host - (u32)lo));
		store_at(g, k, v, T0, lo);
		if (slot)
			emit(g, ADDI(A0, X0, 0));
		sl->cont = g->p;
		return;
	}
	mem_addr(g, code);
	v = get(g, code >> 16 & 31, A2);
	site_regs(g, &sl->st);
	sl->regs = 1;
	sl->value = v;
	if (!tail_far && spad_hint(g, code)) {
		/* The scratchpad expected: tested first, low bits masked as
		   psxmem.c does; other addresses on the tail's scratchpad and
		   slow path */
		s32 hw_lo = (s32)((u32)g->env->hw << 20) >> 20;

		emit(g, SRLI(T0, A1, 10));
		sl->lut = g->p;
		sl->lut_k = k;
		emit(g, BNE(T0, P1, 0));
#ifdef RV32REC_T1_TEST
		rv32rec_spad_first++;
#endif
		emit(g, ANDI(T0, A1, 0x400 - size));
		emit(g, LUI(T1, (u32)g->env->hw - (u32)hw_lo));
		emit(g, ADD(T0, T0, T1));
		store_at(g, k, v, T0, hw_lo);
		if (slot)
			emit(g, ADDI(A0, X0, 0));
		sl->cont = g->p;
		return;
	}
	/* The first 2 MiB of KSEG0, or a predicted RAM image: t2 = a1 - d
	   tested as KSEG0 RAM, a1 kept for the slow path */
	img = A1;
	{
		u32 d;

		if (img_hint(g, code, &d)) {
			emit(g, LUI(T2, d));
			emit(g, SUB(T2, A1, T2));
			img = T2;
#ifdef RV32REC_T1_TEST
			rv32rec_img_stores++;
#endif
		}
	}
	if (tail_far)
		slow_branch(g, sl, &site, BGE(img, RAM_LIMIT, 0));
	else {
		sl->lut = g->p;
		sl->lut_k = k;
		emit(g, BGE(img, RAM_LIMIT, 0));
	}
	if (k && addr_low(g, code) < (unsigned)k) {
		emit(g, ANDI(T1, A1, size - 1));
		slow_branch(g, sl, &site, BNE(T1, X0, 0));
	}
	tags -= 0x80000;
	lo = (s32)(tags << 20) >> 20;
	emit(g, SRLI(T0, img, 12));
	emit(g, LUI(T1, tags - (u32)lo));
	emit(g, ADD(T0, T0, T1));
	emit(g, LBU(T0, T0, lo));
	slow_branch(g, sl, &site, BNE(T0, X0, 0));
	emit(g, ADD(T0, RAM_BASE, img));
	store_at(g, k, v, T0, 0);
	if (slot)
		emit(g, ADDI(A0, X0, 0));
	sl->cont = g->p;
}

/* SWL or SWR with rt as the value, n instructions still to add. As
   emit_store() for words: the aligned word in the first 2 MiB of KSEG0
   with a page_code byte of 0 is merged inline, the KUSEG scratchpad in
   the block tail; other addresses go to the helper with the address in
   a1 and the value in a2. In a delay slot, a0 is then the exit flag.
   Otherwise the slow path exits with pc = next when the helper asks. */
static void emit_store_partial(struct gen *g, u32 code, unsigned n, int slot, u32 next)
{
	int swr = store_partial_index(code), site = 3, v, img;
	u32 tags = (u32)g->env->page_code - 0x80000;
	struct slow *sl = slow_add(g, RV32_CALL_PARTIAL, g->env->store_partial[swr], n);
	s32 lo;

	cache_begin(g);
	mem_addr(g, code);
	if (!slot) {
		sl->exit = 1;
		sl->next = next;
	}
	v = get(g, code >> 16 & 31, A2);
	site_regs(g, &sl->st);
	sl->regs = 1;
	sl->value = v;
	img = A1;
	{
		u32 d;

		/* A predicted RAM image, as emit_store() */
		if (img_hint(g, code, &d)) {
			emit(g, LUI(T2, d));
			emit(g, SUB(T2, A1, T2));
			img = T2;
#ifdef RV32REC_T1_TEST
			rv32rec_img_stores++;
#endif
		}
	}
	if (tail_far)
		slow_branch(g, sl, &site, BGE(img, RAM_LIMIT, 0));
	else {
		sl->lut = g->p;
		sl->lut_k = swr;
		emit(g, BGE(img, RAM_LIMIT, 0));
	}
	lo = (s32)(tags << 20) >> 20;
	emit(g, SRLI(T0, img, 12));
	emit(g, LUI(T1, tags - (u32)lo));
	emit(g, ADD(T0, T0, T1));
	emit(g, LBU(T0, T0, lo));
	slow_branch(g, sl, &site, BNE(T0, X0, 0));
	emit(g, ADD(T0, RAM_BASE, img));
	emit(g, ANDI(T0, T0, -4));
	partial_merge(g, swr, v, 0);
	if (slot)
		emit(g, ADDI(A0, X0, 0));
	sl->cont = g->p;
}

/* LWC2 or SWC2 with n instructions still to add; no GPR is written. In a
   delay slot, a0 is then the SWC2 exit flag. Otherwise the slow path exits
   after SWC2 with pc = next when the helper asks.
   Plain CP2 registers run here in the KUSEG scratchpad and in the first
   2 MiB of KSEG0 (SWC2: a page_code byte of 0). The address tests come
   before the stall check; a0 keeps the host address across it. Other
   cases run the helper with a1 (address) and a2 (rt). */
static void emit_cop2_mem(struct gen *g, u32 code, unsigned n, int slot, u32 next)
{
	int k = cop2_mem_index(code), call = k ? RV32_CALL_SWC2 : RV32_CALL_LWC2;
	int rt = code >> 16 & 31, site = 0, aligned = addr_low(g, code) == 2, ar, img;
	u32 d;
	struct slow *sl;
	s32 hw_lo = (s32)((u32)g->env->hw << 20) >> 20;
	u32 tags = (u32)g->env->page_code - 0x80000;
	s32 tags_lo = (s32)(tags << 20) >> 20;
	u8 *spad, *done;

	if (!slot && g->t1 && t1_cop2_mem(g, code, n, next))
		return;
	sl = slow_add(g, call, g->env->cop2_mem[k], n);
	cache_begin(g);
	ar = mem_base(g, sl, code);
	sl->value = rt;
	site_regs(g, &sl->st);
	sl->regs = 1;
	if (!cop2_inline(k ? 0 : 2, rt)) {
		sl->site[site++] = g->p;
		emit(g, JAL(X0, 0));
		goto out;
	}
	/* The scratchpad through KUSEG: 1f800000-1f8003ff */
	emit(g, SRLI(T0, ar, 10));
	spad = g->p;
	emit(g, BEQ(T0, P1, 0));
	/* RAM, KSEG0 first 2 MiB or a predicted image (t2 = a - d), word
	   aligned */
	img = ar;
	if (img_hint(g, code, &d)) {
		emit(g, LUI(T2, d));
		emit(g, SUB(T2, ar, T2));
		img = T2;
#ifdef RV32REC_T1_TEST
		if (k)
			rv32rec_img_stores++;
		else
			rv32rec_img_loads++;
#endif
	}
	slow_branch(g, sl, &site, BGE(img, RAM_LIMIT, 0));
	if (!aligned) {
		emit(g, ANDI(T1, ar, 3));
		slow_branch(g, sl, &site, BNE(T1, X0, 0));
	}
	if (k) {
		emit(g, SRLI(T0, img, 12));
		emit(g, LUI(T1, tags - (u32)tags_lo));
		emit(g, ADD(T0, T0, T1));
		emit(g, LBU(T0, T0, tags_lo));
		slow_branch(g, sl, &site, BNE(T0, X0, 0));
	}
	/* Both paths end at one access with offset 0. */
	emit(g, ADD(A0, RAM_BASE, img));
	done = g->p;
	emit(g, JAL(X0, 0));
	patch(spad, g->p);
	if (!aligned) {
		emit(g, ANDI(T1, ar, 3));
		slow_branch(g, sl, &site, BNE(T1, X0, 0));
	}
	emit(g, ANDI(T0, ar, 0x3ff));
	emit(g, LUI(T1, (u32)g->env->hw - (u32)hw_lo));
	if (hw_lo)
		emit(g, ADDI(T1, T1, hw_lo));
	emit(g, ADD(A0, T0, T1));
	patch(done, g->p);
	if (g->env->stalls && gte_may_stall(g, 0)) {
		/* After any stall, busy = now (rv32rec_shared()) */
		u8 *skip = thr_skip(g, FRAME_TG, n);

		busy_store(g);
		call_count(g, RV32_CALL_STALL, n);
		call_to(g, RV32_CALL_STALL, g->env->stall);
		emit(g, SW(X0, SP, FRAME_TG));
		patch(skip, g->p);
	}
	g->bz = 0;
	if (!k) {
		emit(g, LW(T0, A0, 0));
		cp2_write(g, rt, T0);
	} else {
		cp2_read(g, rt, T0);
		emit(g, SW(T0, A0, 0));
		if (slot)
			emit(g, ADDI(A0, X0, 0));
	}
	assert(site <= SLOW_SITES);
out:
	if (rv32_contract[call].result == RV32_RES_EXIT && !slot) {
		sl->exit = 1;
		sl->next = next;
	}
	sl->cont = g->p;
	g->gte = GS_IDLE;
}

/* T1: a guarded or covered LWC2 or SWC2 outside delay slots, in the order
   of emit_cop2_mem(): the stall check, then the access. Its guard tested
   SWC2's page tags; neither has a slow path. Returns 0 to use the normal
   path. */
static noinline int t1_cop2_mem(struct gen *g, u32 code, unsigned n, u32 next)
{
	unsigned i;
	int k = cop2_mem_index(code), rt = code >> 16 & 31, h, p;
	u32 r = code >> 21 & 31;
	s32 d = (s16)code;

	if (!t1_at(g, &i))
		return 0;
	cache_begin(g);
	if (t1_role[i] == 2) {
		if ((h = cache_find(g, HP_TAG(r))) < 0)
			return 0;
		g->pinned |= 1u << h;
	} else if (!t1_guard(g, i, r, n, base_low(g), &h, &p))
		return 0;
	/* The stall routines keep the pool. */
	if (g->env->stalls && gte_may_stall(g, 0)) {
		u8 *skip = thr_skip(g, FRAME_TG, n);

		busy_store(g);
		call_count(g, RV32_CALL_STALL, n);
		call_to(g, RV32_CALL_STALL, g->env->stall);
		emit(g, SW(X0, SP, FRAME_TG));
		patch(skip, g->p);
	}
	g->bz = 0;
	if (!k) {
		emit(g, LW(T0, pool[h], d));
		cp2_write(g, rt, T0);
	} else {
		cp2_read(g, rt, T0);
		emit(g, SW(T0, pool[h], d));
	}
#ifdef RV32REC_T1_TEST
	if (t1_role[i] == 2)
		rv32rec_t1_covered++;
#endif
	g->gte = GS_IDLE;
	return 1;
}

/* Returns the exit that asks the dispatcher to run code with kind k in
   the interpreter. */
static int request(const struct rv32rec_env *env, u32 code, enum kind k)
{
	u32 target;

	if (k != K_END)
		return RET(EXEC, 0);
	switch (code >> 26) {
	case 0x00:
		switch (code & 0x3f) {
		case 0x08: return RET(JR, 0);
		case 0x09: return RET(JALR, 0);
		}
		/* SYSCALL with any code field; BREAK is END */
		if (!env->precise && (code & 0x3f) == 0x0c)
			return RET(SYSCALL, 0);
		break;
	case 0x10:
		return RET(COP0, 0);
	case 0x3b:
		if (!env->precise)
			return RET(HLE, 0);
		break;
	}
	if (branch_target(code, 0, &target))
		return RET(SLOT, 0);
	return RET(END, 0);
}

/* Returns nonzero if the branch is always taken. */
static int branch_always(u32 code)
{
	u32 rs = code >> 21 & 31, rt = code >> 16 & 31;

	switch (code >> 26) {
	case 0x01: return !rs && (rt & 1);	/* BGEZ(AL) zero */
	case 0x02: case 0x03: return 1;
	case 0x04: return rs == rt;
	case 0x06: return !rs;
	}
	return 0;
}

/* How a conditional branch's not-taken path left its delay slot load:
   none, written at once, or pending in an exit */
enum { PN_NONE, PN_EARLY, PN_EXIT };
static void plan_note_nt(unsigned i, int how);
static void plan_note_t(unsigned i, int how);

struct block {
	const u32 *src;
	u32 pc;
	unsigned count;
	u8 *label[RV32REC_BLOCK_INSNS];	/* code at a branch target */
	u8 is_target[RV32REC_BLOCK_INSNS];
	struct {
		u8 *site;
		unsigned to;
		u8 *dest;	/* the label or the deferred exit, in the tail */
	} fix[RV32REC_BLOCK_INSNS];
	unsigned nfix;
};

/* Returns the index of target in the block, or -1. */
static int block_index(const struct block *b, u32 target)
{
	u32 i = (target - b->pc) / 4;

	return !(target & 3) && target >= b->pc && i < b->count ? (int)i : -1;
}

/* GTE and multiply/divide timing at a join: the merge of the states that
   the in-block edges bring, with each command's pc moved so that the
   instructions run since it on that edge count as on the straight path.
   A backward target assumes its merged forward state; a back edge with a
   newer or longer command makes the block go again with the target
   unknown. */
struct jstate {
	u8 kind, lat;
	u32 pc;
};
static EXT_RAM_BSS_ATTR struct jstate lab_gte[RV32REC_BLOCK_INSNS], lab_md[RV32REC_BLOCK_INSNS];
static u8 lab_has[RV32REC_BLOCK_INSNS], lab_back[RV32REC_BLOCK_INSNS];
/* Kept over the emissions of one block: targets taken as unknown */
static u8 lab_unknown[RV32REC_BLOCK_INSNS];
static int lab_again;

static void js_merge(struct jstate *a, u8 kind, u8 lat, u32 pc)
{
	if (a->kind == GS_UNKNOWN || kind == GS_UNKNOWN) {
		a->kind = GS_UNKNOWN;
		return;
	}
	if (kind == GS_IDLE)
		return;
	if (a->kind == GS_IDLE) {
		a->kind = GS_CMD;
		a->lat = lat;
		a->pc = pc;
		return;
	}
	if (lat > a->lat)
		a->lat = lat;
	if ((s32)(pc - a->pc) > 0)
		a->pc = pc;
}

/* Whether a back edge's state is covered by the state assumed at its
   target */
static int js_covered(u8 kind, u8 lat, u32 pc, const struct jstate *a)
{
	if (a->kind == GS_UNKNOWN || kind == GS_IDLE)
		return 1;
	if (kind == GS_UNKNOWN || a->kind == GS_IDLE)
		return 0;
	return lat <= a->lat && (s32)(pc - a->pc) <= 0;
}

enum {
	SLOT_NATIVE, SLOT_LOAD, SLOT_STORE, SLOT_MULDIV, SLOT_GTE, SLOT_LWC2,
	SLOT_COP2, SLOT_NONE
};

/* Returns how the delay slot runs. With SLOT_NONE, the interpreter runs
   the branch and its slot. */
static int slot_kind_op(const struct rv32rec_env *env, u32 code, const struct rv32_op *op)
{
	if (op->kind == RV32_K_NATIVE)
		return SLOT_NATIVE;
	if (!env->precise && (load_index(code) >= 0 || is_partial(code)))
		return SLOT_LOAD;
	if (!env->precise && (store_index(code) >= 0 || store_partial_index(code) >= 0
	    || cop2_mem_index(code) == 1))
		return SLOT_STORE;
	if (!env->precise && cop2_mem_index(code) == 0)
		return SLOT_LWC2;
	if (is_mthilo(code) || muldiv_index(code) >= 0)
		return SLOT_MULDIV;
	if (!env->precise && env->cu2 && is_gte(code))
		return SLOT_GTE;
	if (!env->precise && env->cu2 && cop2_index(code) >= 0)
		return SLOT_COP2;
	return SLOT_NONE;
}

static int slot_kind(const struct rv32rec_env *env, u32 code)
{
	struct rv32_op op;

	rv32rec_decode(code, &op);
	return slot_kind_op(env, code, &op);
}

/* Returns the register that a delay slot of kind loads through the load
   delay, or 0. */
static u32 slot_load_reg(int kind, u32 slot)
{
	if (kind == SLOT_LOAD || (kind == SLOT_COP2 && cop2_index(slot) < 2))
		return slot >> 16 & 31;
	return 0;
}

/* Sets s2 to 1 when the conditional branch is taken. */
static void branch_cond(struct gen *g, u32 code, int x, int y)
{
	switch (code >> 26) {
	case 0x01:
		emit(g, SLT(S2, x, X0));
		if (code >> 16 & 1)
			emit(g, XORI(S2, S2, 1));
		break;
	case 0x04:
		emit(g, XOR(S2, x, y));
		emit(g, SLTIU(S2, S2, 1));
		break;
	case 0x05:
		emit(g, XOR(S2, x, y));
		emit(g, SLTU(S2, X0, S2));
		break;
	case 0x06:
		emit(g, SLT(S2, X0, x));
		emit(g, XORI(S2, S2, 1));
		break;
	case 0x07:
		emit(g, SLT(S2, X0, x));
		break;
	}
}

/* Sets branching as doBranch() has it when the delay slot of br raises
   an exception, and the pc after the branch in env->fault. Uses s2. */
static void trap_branch(struct gen *g, const struct slot_branch *br)
{
	u8 *nt;

	if (br->reg) {
		emit(g, ADDI(T0, S2, 0));
		emit(g, ADDI(T1, X0, R3000A_BRANCH_TAKEN));
	} else {
		branch_cond(g, br->code, br->x, br->y);
		emit(g, ADDI(T1, S2, R3000A_BRANCH_NOT_TAKEN));
		li(g, T0, br->pc + 8);
		nt = g->p;
		emit(g, BEQ(S2, X0, 0));
		li(g, T0, br->target);
		patch(nt, g->p);
	}
	emit(g, SB(T1, S0, OFF(branching)));
	li(g, T2, g->env->fault);
	emit(g, SW(T0, T2, offsetof(struct rv32rec_fault, target)));
}

/* Runs the delay slot at pc. Returns the cycles still to add: helpers
   see the cycle count at their instruction, as in the interpreter. A
   load, MFC2 or CFC2 leaves its value in a0; a store leaves the exit flag
   in a0. */
static unsigned emit_slot(struct gen *g, u32 pc, u32 slot, int kind,
	unsigned pending, const struct slot_branch *br)
{
	struct rv32_site fault;

	g->at.pc = pc;
	g->at.bd = 1;
	switch (kind) {
	case SLOT_NATIVE:
		/* The delay slot keeps a1, a2 and s2. */
		site_here(g, &fault, pending, RV32_PH_DURING);
		emit_native(g, slot, &fault, br);
		return pending + 1;
	case SLOT_LOAD:
		if (is_partial(slot))
			emit_partial(g, slot, pending + 1);
		else
			emit_load(g, slot, pending + 1);
		return pending + 1;
	case SLOT_MULDIV:
		/* These keep s2. */
		if (is_mthilo(slot))
			emit_mthilo(g, slot);
		else {
			emit_muldiv(g, slot, pending + 1);
			if (muldiv_index(slot) < 2 && (slot >> 11 & 31))
				put(g, slot >> 11 & 31, A0);
		}
		return pending + 1;
	case SLOT_GTE:
		/* The helper keeps s2. */
		emit_gte(g, slot, pending + 1, 0);
		return pending + 1;
	case SLOT_LWC2:
		emit_cop2_mem(g, slot, pending + 1, 1, 0);
		return pending + 1;
	case SLOT_COP2:
		/* The stall routine and the helpers keep s2. */
		emit_cop2(g, slot, pending + 1);
		return pending + 1;
	}
	assert(kind == SLOT_STORE);
	if (cop2_mem_index(slot) == 1)
		emit_cop2_mem(g, slot, pending + 1, 1, 0);
	else if (store_partial_index(slot) >= 0)
		emit_store_partial(g, slot, pending + 1, 1, 0);
	else if (g->t1 && t1_store(g, slot, pending + 1, 0))
		t1_slot_store = 1;	/* covered: no exit test */
	else
		emit_store(g, slot, pending + 1, 1, 0);
	return pending + 1;
}

/* Emits the guest conditional branch code on x and y as one RV32 branch
   with offset 0, taken when the guest branch is taken (or not, with
   !taken). Returns its site. */
static u8 *cond_branch(struct gen *g, u32 code, int x, int y, int taken)
{
	u8 *site = g->p;
	u32 w = 0;

	switch (code >> 26) {
	case 0x01: w = code >> 16 & 1 ? BGE(x, X0, 0) : BLT(x, X0, 0); break;
	case 0x04: w = BEQ(x, y, 0); break;
	case 0x05: w = BNE(x, y, 0); break;
	case 0x06: w = BGE(X0, x, 0); break;
	case 0x07: w = BLT(X0, x, 0); break;
	}
	emit(g, taken ? w : w ^ 1u << 12);
	return site;
}

/* After a store in a delay slot, exits when the store asks to. The next
   pc is target, next or as the branch goes: s2 ? target : next, or the
   condition of fused on x and y. */
static void slot_store_exit(struct gen *g, int always, u32 target, u32 next,
	int reg, int ret, u32 fused, int x, int y)
{
	u8 *ok = g->p, *nt = NULL;

	leave_note(reg ? RV32_PC_S2 : always ? RV32_PC_CONST : RV32_PC_BRANCH,
		target, next, RV32_FX_HOST, 0, ret, 0);
	emit(g, BEQ(A0, X0, 0));
	if (reg)
		emit(g, ADDI(T0, S2, 0));
	else if (always)
		li(g, T0, target);
	else {
		li(g, T0, next);
		nt = g->p;
		if (fused)
			cond_branch(g, fused, x, y, 0);
		else
			emit(g, BEQ(S2, X0, 0));
		li(g, T0, target);
		patch(nt, g->p);
	}
	emit(g, SW(T0, S0, OFF(pc)));
	exit_now(g, ret);
	patch(ok, g->p);
}

/* Leaves the delay slot load in a0 pending for register rt, as the
   interpreter does. The load goes to the slot that the second next
   instruction applies; see doLoad() and dloadStep() in the interpreter. */
static void slot_load_pending(struct gen *g, u32 rt)
{
	slot_write(g, rt, 1);
}

static void see(struct gen *g, unsigned words)
{
	if (g->seen < words)
		g->seen = words;
}

static const struct rv32_op *plan_op_at(const u32 *src, unsigned i);
static const struct rv32_op *slot_op(const struct gen *g, const struct block *b,
	unsigned i, u32 slot, struct rv32_op *op);

/* Returns nonzero when the instruction at index i, as translated here,
   lets a load before it that it does not read be applied before anything
   can see it pending: it does not exit or request before that load is
   applied or flushed. A load at i may still be a request (joins, room);
   loads do not stop the frame or run other guest code. The callers
   cover word i; the delay slot read here is covered either way. Raises
   *seen to the words read. With planned set, uses the decoded plan words. */
static int early_ok(const struct rv32rec_env *env, const u32 *src,
	u32 pc, unsigned count, unsigned i, unsigned *seen, int planned)
{
	u32 code = src[i], target;

	if ((planned ? plan_op_at(src, i)->kind : classify(code)) == K_NATIVE
	    || is_mthilo(code) || muldiv_index(code) >= 0)
		return 1;
	if (env->precise)
		return 0;
	if (load_index(code) >= 0 || is_partial(code) || cop2_mem_index(code) == 0)
		return 1;
	if (env->cu2 && (cop2_index(code) >= 0 || is_gte(code)))
		return 1;
	if (i + 1 < count && (branch_target(code, pc + 4 * i, &target)
	    || (code >> 26 == 0 && (code & 0x3e) == 0x08))) {
		if (*seen < i + 2)
			*seen = i + 2;
		return (planned ? slot_kind_op(env, src[i + 1], plan_op_at(src, i + 1))
			: slot_kind(env, src[i + 1])) != SLOT_NONE;
	}
	return 0;
}

const uint32_t *rv32rec_ff_page;
uint32_t rv32rec_ff_page_pc, rv32rec_ff_lo, rv32rec_ff_hi;

/* Continues at pc after a delay slot load in a0 to a nonzero register.
   The value is written at once if the covered instruction at pc does
   not use it, allows it (early_ok()), and no event is due.
   Otherwise the load stays pending and the block exits. Returns the jump
   to pc for patching, or NULL. */
static u8 *slot_load_next(struct gen *g, const struct block *b, u32 slot,
	u32 pc)
{
	u32 rt = slot >> 16 & 31;
	const u32 *src = b->src;
	u32 base = b->pc;
	unsigned count = b->count;
	int i = block_index(b, pc);
	u8 *ok, *j;
	unsigned seen = 0;
	int external = i < 0;
	int store;

	if (i >= 0)
		see(g, i + 1);
	else if (rv32rec_ff_page && !(pc & 3)
	    && (pc & ~0xfffu) == rv32rec_ff_page_pc
	    && (pc & 0x1fffff) >= 0x100 && !stop_pc(g->env, pc)) {
		src = rv32rec_ff_page + (pc & 0xfff) / 4;
		base = pc;
		count = (0x1000 - (pc & 0xfff)) / 4;
		i = 0;
	}
	store = !external && i >= 0 && !g->env->precise && (store_index(src[i]) >= 0
		|| store_partial_index(src[i]) >= 0 || cop2_mem_index(src[i]) == 1);
	if (i < 0 || pc == g->env->bios_check || uses_reg(src[i], rt)
	    || (!store && !early_ok(g->env, src, base, count, i,
		external ? &seen : &g->seen, 0))) {
		slot_load_pending(g, rt);
		exit_pc(g, pc, RET(BRANCH, 1), rt);
		return NULL;
	}
	ok = g->p;
	emit(g, BLT(S3, S4, 0));
	slot_load_pending(g, rt);
	exit_pc(g, pc, RET(DUE, 1), rt);
	patch(ok, g->p);
	if (store) {
		u8 *bad[5], *good, *spad, *in[2], *spad_good;
		unsigned nbad = 0;
		int k = store_index(src[i]);
		u32 tags = (u32)g->env->page_code - 0x80000;

		/* A helper may stop before the next load step. Keep it pending
		   unless the store completes directly in uncoded RAM or in the
		   scratchpad (the shared routine, without an exit). */
		cache_begin(g);
		mem_addr(g, src[i]);
		spad = g->p;
		emit(g, BGE(A1, RAM_LIMIT, 0));
		if (k > 0 || cop2_mem_index(src[i]) == 1) {
			emit(g, ANDI(T0, A1, k > 0 ? (1 << k) - 1 : 3));
			bad[nbad++] = g->p;
			emit(g, BNE(T0, X0, 0));
		}
		emit(g, SRLI(T0, A1, 12));
		li(g, T1, tags);
		emit(g, ADD(T0, T0, T1));
		emit(g, LBU(T0, T0, 0));
		good = g->p;
		emit(g, BEQ(T0, X0, 0));
		bad[nbad++] = g->p;
		emit(g, JAL(X0, 0));
		/* The scratchpad pages, as the shared routine tests them */
		patch(spad, g->p);
		emit(g, SRLI(T0, A1, 10));
		in[0] = g->p;
		emit(g, BEQ(T0, P1, 0));
		emit(g, LUI(T1, 0x9f800000u >> 10));
		in[1] = g->p;
		emit(g, BEQ(T0, T1, 0));
		emit(g, LUI(T1, 0xbf800000u >> 10));
		bad[nbad++] = g->p;
		emit(g, BNE(T0, T1, 0));
		for (unsigned m = 0; m < 2; m++)
			patch(in[m], g->p);
		if (k > 0 || cop2_mem_index(src[i]) == 1) {
			emit(g, ANDI(T0, A1, k > 0 ? (1 << k) - 1 : 3));
			bad[nbad++] = g->p;
			emit(g, BNE(T0, X0, 0));
		}
		spad_good = g->p;
		emit(g, JAL(X0, 0));
		while (nbad)
			patch(bad[--nbad], g->p);
		slot_load_pending(g, rt);
		exit_pc(g, pc, RET(BRANCH, 1), rt);
		patch(good, g->p);
		patch(spad_good, g->p);
	}
	put(g, rt, A0);
	if (external) {
		/* The admission read participates in the page's invalidation. */
		if (!rv32rec_ff_hi || pc < rv32rec_ff_lo)
			rv32rec_ff_lo = pc;
		if (pc + 4 * (seen ? seen : 1) > rv32rec_ff_hi)
			rv32rec_ff_hi = pc + 4 * (seen ? seen : 1);
		exit_slot(g, pc, 1);
		return NULL;
	}
	j = g->p;
	emit(g, JAL(X0, 0));
	return j;
}

/* Loop fast-forward: a back edge whose loop pass qualifies calls env->ff,
   which may skip whole passes up to the next event; see struct
   rv32rec_ff. */

enum { FF_BAD, FF_ALU, FF_LOAD, FF_STORE, FF_BRANCH, FF_J };

/* The kind of a guest instruction a loop pass may contain */
static int ff_kind(u32 code)
{
	u32 op = code >> 26, fn = code & 63, rt = code >> 16 & 31;

	switch (op) {
	case 0x00:
		switch (fn) {
		case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
		case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
		case 0x2a: case 0x2b:
			return FF_ALU;
		}
		return FF_BAD;
	case 0x01:
		return rt < 2 ? FF_BRANCH : FF_BAD;
	case 0x02:
		return FF_J;
	case 0x04: case 0x05: case 0x06: case 0x07:
		return FF_BRANCH;
	case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f:
		return FF_ALU;
	case 0x20: case 0x21: case 0x23: case 0x24: case 0x25:
		return FF_LOAD;
	case 0x2b:
		return FF_STORE;
	}
	return FF_BAD;
}

/* The register an instruction writes, or 0 */
static u32 ff_dest(u32 code)
{
	switch (ff_kind(code)) {
	case FF_ALU:
		return code >> 26 ? code >> 16 & 31 : code >> 11 & 31;
	case FF_LOAD:
		return code >> 16 & 31;
	}
	return 0;
}

/* The registers an instruction reads, as a mask */
static u32 ff_reads(u32 code)
{
	u32 op = code >> 26, rs = 1u << (code >> 21 & 31), rt = 1u << (code >> 16 & 31);

	switch (ff_kind(code)) {
	case FF_ALU:
		if (op)
			return op == 0x0f ? 0 : rs;
		return (code & 63) < 4 ? rt : rs | rt;
	case FF_LOAD:
		return rs;
	case FF_STORE:
		return rs | rt;
	case FF_BRANCH:
		return op == 0x04 || op == 0x05 ? rs | rt : rs;
	}
	return 0;
}

struct ff_ctx {
	const struct block *b;
	u32 head, back, bios;
};

struct ff_path {
	unsigned n;
	u32 taken;
	u32 pc[RV32REC_FF_MAX], code[RV32REC_FF_MAX];
};

/* Reads the guest word at pc: from the block, or from the page of the back
   edge. */
static int ff_read(const struct ff_ctx *c, u32 pc, u32 *w)
{
	const struct block *b = c->b;

	if ((pc ^ c->back) & ~0xfffu || pc & 3)
		return 0;
	if (pc - b->pc < 4 * b->count) {
		*w = b->src[(pc - b->pc) / 4];
		return 1;
	}
	if (!rv32rec_ff_page || (pc & ~0xfffu) != rv32rec_ff_page_pc)
		return 0;
	*w = rv32rec_ff_page[(pc & 0xfff) / 4];
	return 1;
}

/* Whether the dispatcher may act at pc: the HLE vsync check or the low
   vectors (exception, A0, B0, C0), as RAM offsets */
static int ff_special(const struct ff_ctx *c, u32 pc)
{
	return (pc & 0x1fffff) < 0x100 || !((pc ^ c->bios) & 0x1fffff);
}

/* Copies the n words of s and its taken mask */
static void ff_copy(struct ff_path *d, const struct ff_path *s)
{
	d->n = s->n;
	d->taken = s->taken;
	memcpy(d->pc, s->pc, 4 * s->n);
	memcpy(d->code, s->code, 4 * s->n);
}

/* How often each word of the back edge's page (ff_read() reads no word
   outside it) is on the path being walked: ff_walk() counts the words it
   appends and takes them off before it returns. */
static EXT_RAM_BSS_ATTR u8 ff_seen[1024];

static noinline void ff_unmark(const struct ff_path *p, unsigned from, unsigned to)
{
	for (unsigned i = from; i < to; i++)
		ff_seen[(p->pc[i] & 0xfff) / 4]--;
}

static noinline void ff_add(struct ff_path *p, u32 pc, u32 code)
{
	ff_seen[(pc & 0xfff) / 4]++;
	p->pc[p->n] = pc;
	p->code[p->n++] = code;
}

/* Follows one pass to the back edge. Rejects special pcs except in ALU
   delay slots; each other branch has one returning path. */
static int ff_walk(const struct ff_ctx *c, struct ff_path *p, u32 pc)
{
	unsigned n0 = p->n, own;
	int r;

	for (;;) {
		u32 code, slot, target = 0;
		unsigned at;
		int k;

		if (p->n + 2 > RV32REC_FF_MAX || ff_special(c, pc) || !ff_read(c, pc, &code)
		    || ff_seen[(pc & 0xfff) / 4]) {
			r = 0;
			break;
		}
		k = ff_kind(code);
		if (k == FF_BAD) {
			r = 0;
			break;
		}
		if (k != FF_BRANCH && k != FF_J) {
			ff_add(p, pc, code);
			pc += 4;
			continue;
		}
		/* Delay slots: plain ALU instructions */
		if (!ff_read(c, pc + 4, &slot) || ff_kind(slot) != FF_ALU) {
			r = 0;
			break;
		}
		branch_target(code, pc, &target);
		if (ff_special(c, target) || (k != FF_J && ff_special(c, pc + 8))) {
			r = 0;
			break;
		}
		at = p->n;
		ff_add(p, pc, code);
		ff_add(p, pc + 4, slot);
		if (pc == c->back) {
			p->taken |= 1u << at;
			r = target == c->head;
			break;
		}
		if (k == FF_J) {
			pc = target;
			continue;
		}
		{
			/* The taken way on a copy of the words so far, the
			   other one on p */
			struct ff_path t;
			int a, b;

			own = p->n;
			ff_copy(&t, p);
			t.taken |= 1u << at;
			a = ff_walk(c, &t, target);
			b = ff_walk(c, p, pc + 8);
			if (a != b && a)
				ff_copy(p, &t);
			ff_unmark(p, n0, own);
			return a != b;
		}
	}
	ff_unmark(p, n0, p->n);
	return r;
}

/* Values: invariant (registers the pass does not write, constants, and
   what is computed from them only), loaded (a load result, or computed
   from one), or the counter plus a constant */
enum { V_INV, V_LOAD, V_AFF };

/* Checks the data flow of a pass and fills d: one counter at most (a
   register read before it is written, or the one stored word); other
   values recomputed before use; load and store addresses invariant; the
   counter only moved by constants, stored, or compared for equality with
   a register the pass does not write, the pass leaving when equal. */
static noinline int ff_flow(const struct ff_path *p, struct rv32rec_ff *d)
{
	u32 written = 0, seen = 0, carried = 0;
	u8 kind[32] = {0};
	s32 aff[32] = {0}, stored = 0;
	int store = -1, have_store = 0;
	unsigned i;

	memset(d, 0, sizeof(*d));
	d->n = p->n;
	d->taken = p->taken;
	for (i = 0; i < p->n; i++) {
		u32 c = p->code[i], w = ff_dest(c);

		carried |= ff_reads(c) & ~seen & ~1u;
		if (w)
			seen |= 1u << w;
		written |= w ? 1u << w : 0;
		d->code[i] = c;
		if (ff_kind(c) == FF_STORE) {
			if (store >= 0)
				return 0;
			store = i;
		}
	}
	for (i = 0; i < p->n; i++) {
		u32 c = p->code[i], w = ff_dest(c);

		/* A load's next instruction neither reads nor writes it. */
		if (ff_kind(c) == FF_LOAD && w && (ff_reads(p->code[i + 1]) >> w & 1
			|| ff_dest(p->code[i + 1]) == w))
			return 0;
	}
	carried &= written;
	if (store >= 0) {
		u32 c = p->code[store];

		if (carried || written >> (c >> 21 & 31) & 1)
			return 0;
		d->counter = RV32REC_FF_WORD;
		d->reg = c >> 21 & 31;
		d->off = (s16)c;
	} else if (carried) {
		if (carried & (carried - 1))
			return 0;
		d->counter = RV32REC_FF_REG;
		d->reg = __builtin_ctz(carried);
		kind[d->reg] = V_AFF;
	}
	for (i = 0; i < p->n; i++) {
		u32 c = p->code[i], op = c >> 26, rs = c >> 21 & 31, rt = c >> 16 & 31;
		u32 fn = c & 63, w = ff_dest(c), r = ff_reads(c);
		int k = ff_kind(c), v = V_INV;
		s32 a = 0;

		switch (k) {
		case FF_ALU:
			if (!op && (fn == 0x21 || fn == 0x25) && (!rs || !rt)
			    && kind[rs ? rs : rt] == V_AFF) {
				v = V_AFF;
				a = aff[rs ? rs : rt];
			} else if (!op && fn == 0x23 && !rt && kind[rs] == V_AFF) {
				v = V_AFF;
				a = aff[rs];
			} else if (op == 0x09 && kind[rs] == V_AFF) {
				v = V_AFF;
				a = aff[rs] + (s16)c;
			} else if ((r & 1u << rs && kind[rs] == V_AFF)
				   || (r & 1u << rt && kind[rt] == V_AFF))
				return 0;
			else if ((r & 1u << rs && kind[rs] == V_LOAD)
				 || (r & 1u << rt && kind[rt] == V_LOAD))
				v = V_LOAD;
			break;
		case FF_LOAD:
			/* The same address in every pass */
			if (kind[rs] != V_INV)
				return 0;
			v = V_LOAD;
			if (d->counter == RV32REC_FF_WORD && rs == d->reg && (s16)c == d->off) {
				if (op != 0x23)
					return 0;
				v = V_AFF;
				a = have_store ? stored : 0;
			}
			break;
		case FF_STORE:
			if (kind[rt] != V_AFF || aff[rt] == 0)
				return 0;
			have_store = 1;
			stored = aff[rt];
			break;
		case FF_BRANCH:
			if (kind[rs] == V_AFF || (r & 1u << rt && kind[rt] == V_AFF)) {
				u32 other = kind[rs] == V_AFF ? rt : rs;
				int cont = d->taken >> i & 1;

				/* Only ne-continues: the pass leaves when equal. */
				if ((op != 0x05 || !cont) && (op != 0x04 || cont))
					return 0;
				if (kind[other] == V_AFF || written >> other & 1
				    || d->nexit == RV32REC_FF_EXITS)
					return 0;
				d->exit[d->nexit].add = aff[kind[rs] == V_AFF ? rs : rt];
				d->exit[d->nexit++].reg = other;
			}
			break;
		}
		if (w) {
			kind[w] = v;
			aff[w] = a;
		}
	}
	if (d->counter == RV32REC_FF_WORD) {
		if (!have_store)
			return 0;
		d->delta = stored;
	} else if (d->counter == RV32REC_FF_REG) {
		if (kind[d->reg] != V_AFF || !aff[d->reg])
			return 0;
		d->delta = aff[d->reg];
	}
	return 1;
}

/* Passes that must fit the budget before a call */
#ifndef RV32REC_FF_MIN
#define RV32REC_FF_MIN	2
#endif

#define FF_DESC_MAX (sizeof(struct rv32rec_ff) + 4 * RV32REC_FF_MAX)
/* The call sequence around the pass, without it */
#define FF_CODE_BYTES (4 * (8 + 2 * FIXED + 8) + 4)

union ff_desc {
	struct rv32rec_ff d;
	u8 bytes[FF_DESC_MAX];
};

/* The pass and descriptor of the last ff_plan() */
static struct ff_path ff_p;
static union ff_desc ff_u;

/* Whether emit_ff() may call env->ff at the back edge at pc to target;
   fills ff_p and ff_u */
static int ff_plan(const struct gen *g, const struct block *b, u32 pc,
	u32 target)
{
	struct ff_ctx c = { b, target, pc, g->env->bios_check };

	ff_p.n = 0;
	ff_p.taken = 0;
	return g->env->ff && !g->step && target <= pc && g->end
		&& ff_walk(&c, &ff_p, target) && ff_flow(&ff_p, &ff_u.d);
}

/* At the taken side of a back edge, with the pass of ff_plan(): when two
   passes fit the budget, calls env->ff and sets s3 to what it returns.
   Uses only fixed registers afterwards; the pool is clobbered on this
   path only. */
static void emit_ff(struct gen *g)
{
	const struct ff_path *p = &ff_p;
	union ff_desc *u = &ff_u;
	u8 *check, *skip, *ai, *j, *data;
	s8 cached[POOL];
	unsigned pinned;
	u8 hp_mask;
	size_t size;

	size = sizeof(u->d) + 4 * p->n;
	if (g->end - g->p < (ptrdiff_t)(FF_CODE_BYTES + size + 2 * RV32REC_INSN_ROOM)) {
		br_choice = br_choice * 33 + 3;
		rv32rec_room_short = 1;
		return;
	}
	br_choice = br_choice * 33 + 4;
	for (unsigned i = 0; i < p->n; i++) {
		if (!rv32rec_ff_hi || p->pc[i] < rv32rec_ff_lo)
			rv32rec_ff_lo = p->pc[i];
		if (p->pc[i] + 4 > rv32rec_ff_hi)
			rv32rec_ff_hi = p->pc[i] + 4;
	}
	/* Worth a call when RV32REC_FF_MIN passes fit before the event. */
	check = g->p;
	/* rv32rec_ff_off() writes a jump here. */
	emit32(g, SUB(T0, S4, S3));
	li(g, T1, tk(g, RV32REC_FF_MIN * p->n) + 1);
	skip = g->p;
	emit(g, BLT(T0, T1, 0));
	call_pre(g, RV32_CALL_FF);
	ai = g->p;
	emit(g, AUIPC(A1, 0));
	emit32(g, ADDI(A1, A1, 0));
	emit(g, ADDI(C2, S3, 0));
	emit(g, ADDI(C3, S4, 0));
	/* The call is on the taken path only; the cache stays for the
	   other one. */
	memcpy(cached, g->cached, sizeof(cached));
	pinned = g->pinned;
	hp_mask = g->hp_mask;
	call_to(g, RV32_CALL_FF, g->env->ff);
	memcpy(g->cached, cached, sizeof(cached));
	g->pinned = pinned;
	g->hp_mask = hp_mask;
	j = g->p;
	emit(g, JAL(X0, 0));
	if ((uintptr_t)g->p & 2)
		emit16(g, C_NOP);
	data = g->p;
	u->d.site = data - check;
	if (emit_room(g, size))
		memcpy(g->p, u->bytes, size);
	g->p += size;
	if (!emit_over)
		write32(ai + 4, ADDI(A1, A1, data - ai));
	patch(skip, g->p);
	patch(j, g->p);
}

void *rv32rec_ff_off(struct rv32rec_ff *d)
{
	u8 *check = (u8 *)d - d->site;

	write32(check, JAL(X0, (u8 *)d + sizeof(*d) + 4 * d->n - check));
	return check;
}

/* Forward guest-word distance for starting with a 32-bit comparison. */
#define FUSED_NEAR_WORDS	4

/* Translates the branch at index i and its delay slot. The condition and
   link use the registers before the delay slot. Event checks follow the
   delay slot, as in the interpreter. */
/* F3: a forward branch to in-block word to; the T1 pool tags it holds */
static void jk_arrive(const struct gen *g, int to)
{
	for (unsigned k = 0; k < POOL; k++) {
		s8 tag = g->hp_mask >> k & 1 ? g->cached[k] : -1;

		if (!jk_n[to] || jk_tag[to][k] != tag)
			jk_tag[to][k] = jk_n[to] ? -1 : tag;
	}
	jk_n[to]++;
}

/* 4b-join: per word, the guest registers each pool slot holds on all forward
   branch arrivals seen (-1 none), their count and the count expected; a
   backward branch to the word keeps nothing */
static EXT_RAM_BSS_ATTR s8 pj_tag[RV32REC_BLOCK_INSNS][RV32REC_POOL];
static u8 pj_n[RV32REC_BLOCK_INSNS], pj_need[RV32REC_BLOCK_INSNS], pj_back[RV32REC_BLOCK_INSNS];

/* 4b-join: words i on, up to the next branch, jump or label, have no
   slow path: ALU, shifts, LUI, MULT/DIV and HI/LO moves only */
static int pj_plain(const struct block *b, unsigned i)
{
	for (unsigned k = i; k < b->count; k++) {
		u32 c = b->src[k], op = c >> 26, fn = c & 63;

		if (k > i && b->is_target[k])
			return 1;
		if ((op >= 0x01 && op <= 0x07) || (op == 0 && (fn == 0x08 || fn == 0x09))) {
			/* The branch or jump flushes; its slot must be plain too */
			u32 d = k + 1 < b->count ? b->src[k + 1] : 0xffffffff;

			return (d >> 26 == 0 && (d & 63) != 0x08 && (d & 63) != 0x09
				&& (d & 63) != 0x0c && (d & 63) != 0x0d)
				|| (d >> 26 >= 0x08 && d >> 26 <= 0x0f);
		}
		if (op == 0) {
			if (fn == 0x0c || fn == 0x0d)
				return 0;
			continue;
		}
		if (op >= 0x08 && op <= 0x0f)
			continue;
		return 0;
	}
	return 0;
}

/* A forward branch to in-block word to jumps there with the pool as now
   (clean) */
static void pj_arrive(const struct gen *g, int to)
{
	assert(!g->dirty);
	for (unsigned k = 0; k < POOL; k++) {
		s8 r = g->cached[k] > 0 && g->cached[k] < 32 ? g->cached[k] : -1;

		if (!pj_n[to] || pj_tag[to][k] != r)
			pj_tag[to][k] = pj_n[to] ? -1 : r;
	}
	pj_n[to]++;
}

/* Notes the timing state the edge from the branch at index i (after its
   slot) brings to the block word to. */
static void edge_note(const struct gen *g, const struct block *b, unsigned i, int to)
{
	u32 d = 4 * (u32)to - 4 * i - 8;
	u32 gp = g->gte_pc + d, mp = g->md_pc + d;

	if ((unsigned)to > i) {
		if (!lab_has[to]) {
			lab_gte[to] = (struct jstate){ g->gte, g->gte_lat, gp };
			lab_md[to] = (struct jstate){ g->md, g->md_lat, mp };
			lab_has[to] = 1;
		} else {
			js_merge(&lab_gte[to], g->gte, g->gte_lat, gp);
			js_merge(&lab_md[to], g->md, g->md_lat, mp);
		}
	} else if (!lab_unknown[to]
		   && (!js_covered(g->gte, g->gte_lat, gp, &lab_gte[to])
		       || !js_covered(g->md, g->md_lat, mp, &lab_md[to]))) {
		lab_unknown[to] = 1;
		lab_again = 1;
	}
}

static void emit_branch(struct gen *g, struct block *b, unsigned i,
	u32 code, u32 slot, unsigned pending)
{
	u32 op = code >> 26, rs = code >> 21 & 31, rt = code >> 16 & 31;
	u32 pc = b->pc + 4 * i, target = 0, next = pc + 8;
	struct rv32_op sbuf;
	const struct rv32_op *so = slot_op(g, b, i, slot, &sbuf);
	int always = branch_always(code), kind = slot_kind_op(g->env, slot, so);
	int to, load, x = X0, y = X0, direct = 0, fused, late = 0;
	struct slot_branch br;
	struct pool_state ps;
	u8 *nt = NULL, *j;
	int ff;

	branch_target(code, pc, &target);
	to = block_index(b, target);
	load = slot_load_reg(kind, slot) != 0;
	/* One walk for the branch form and the ff call */
	ff = !load && ff_plan(g, b, pc, target);
	/* Direct: the condition is one RV32 branch after the slot. Not with
	   a slot load, a slot that writes rs or rt (other than native, which
	   uses copies unless late) or an ff call. Fused, for a target in the
	   block: the branch is behind one due check. */
	if (!always && !load && !tail_far && !g->step
	    && target != g->env->bios_check && next != g->env->bios_check
	    && !ff) {
		/* The values before the slot: no load lands in rs or rt and
		   no link writes rs before the test. */
		direct = kind == SLOT_NATIVE
			|| (!((so->writes >> rs | so->writes >> rt) & 1)
			    && !g->dyn && (!g->cur.reg || (g->cur.reg != rs
				&& (g->cur.reg != rt || (op != 0x04 && op != 0x05))))
			    && !(op == 0x01 && (rt & 0x1e) == 0x10 && rs == 31));
		/* Late: a native slot that cannot trap (the trap path reads the
		   copies) and writes neither operand; the test reads them after
		   it. */
		late = kind == SLOT_NATIVE && slot >> 26 != 0x08
			&& !(slot >> 26 == 0 && (slot & 0x3d) == 0x20)
			&& !((so->writes >> rs | so->writes >> rt) & 1) && !g->dyn
			&& (!g->cur.reg || (g->cur.reg != rs && g->cur.reg != rt))
			&& !(op == 0x01 && (rt & 0x1e) == 0x10 && rs == 31);
	}
	fused = direct && to >= 0;
	cache_begin(g);
	/* A direct test after another slot reads rs and rt after it. */
	if (!always && ((kind == SLOT_NATIVE && !late) || !direct)) {
		/* A native slot may change cached registers before the test. */
		x = kind == SLOT_NATIVE ? get_copy(g, rs, A1) : get(g, rs, A1);
		if (op == 0x04 || op == 0x05)
			y = kind == SLOT_NATIVE ? get_copy(g, rt, A2) : get(g, rt, A2);
		/* Helpers keep s2. */
		if (kind != SLOT_NATIVE)
			branch_cond(g, code, x, y);
	}
	/* The load before the branch: flushed before the link, or applied
	   by the slot's step. */
	pend_commit(g, &g->cur);
	g->cur.reg = 0;
	if (g->dyn) {
		dyn_slot_step(g);
		g->dyn = rv32rec_dyn = 0;
	}
	if (op == 0x03 || (op == 0x01 && (rt & 0x1e) == 0x10)) {
		put_const(g, 31, next);
	}
	br.code = always ? 0x10000000 : code;	/* BEQ zero, zero when always */
	br.pc = pc;
	br.target = target;
	br.x = x;
	br.y = y;
	br.reg = 0;
	t1_slot_store = 0;
	pending = emit_slot(g, pc + 4, slot, kind, pending + 1, &br);
	if (direct && (kind != SLOT_NATIVE || late)) {
		/* The slot left rs and rt as they were. */
		cache_begin(g);
		x = get(g, rs, A1);
		if (op == 0x04 || op == 0x05)
			y = get(g, rt, A2);
	}
	flush_cycles(g, pending);
	/* Both ways of the branch leave or join with nothing dirty; the way
	   on keeps the pool as it is here */
	flush_main(g);
	pool_save(g, &ps);
	fall_ps = ps;
	if (kind == SLOT_STORE && !t1_slot_store)
		slot_store_exit(g, always, target, next, 0, RET(DIRTY, 1),
			direct ? code : 0, x, y);
	if (fused) {
		struct due *d;

		assert(g->ndue < DUES_MAX);
		d = &g->due[g->ndue++];
		g->nsel++;
		d->site = g->p;
		d->target = target;
		d->back = NULL;
		d->code = code;
		d->next = next;
		d->fix = b->nfix;
		d->sel = 1;
		d->x = x;
		d->y = y;
		emit(g, BGE(S3, S4, 0));
		leave_note(RV32_PC_CONST, target, 0, RV32_FX_HOST, 0, RET(DUE, 1), 0);
		leave_note(RV32_PC_CONST, next, 0, RV32_FX_HOST, 0, RET(DUE, 1), 0);
		/* A compressed compare reaches 256 bytes. */
		rel.far = b->label[to] ? g->p - b->label[to] > 240
			: to - (int)i > FUSED_NEAR_WORDS;
		if (RV32REC_F3 && to > (int)i + 1)
			jk_arrive(g, to);
		if (to > (int)i + 1)
			pj_arrive(g, to);
		d->back = cond_branch(g, code, x, y, 1);
		rel.far = 0;
		d->nt = g->p;
		b->fix[b->nfix].site = d->back;
		b->fix[b->nfix++].to = to;
		edge_note(g, b, i, to);
		plan_note_t(i, PN_NONE);
		plan_note_nt(i, PN_NONE);
		pool_restore(g, &ps);
		pool_save(g, &fall_ps);
		return;
	}

	if (!always) {
		nt = g->p;
		if (kind != SLOT_NATIVE && !direct)
			emit(g, BEQ(S2, X0, 0));
		else
			cond_branch(g, code, x, y, 0);
	}
	if (ff)
		emit_ff(g);
	if (to >= 0 || load) {
		if (RV32REC_F3 && !load && to > (int)i + 1)
			jk_arrive(g, to);
		j = load ? slot_load_next(g, b, slot, target) : exit_if_due(g, target, 0);
		if (j) {
			b->fix[b->nfix].site = j;
			b->fix[b->nfix++].to = to;
			edge_note(g, b, i, to);
			if (!load && to > (int)i + 1)
				pj_arrive(g, to);
		}
		plan_note_t(i, !load ? PN_NONE : j ? PN_EARLY : PN_EXIT);
	} else
		exit_slot(g, target, 1);
	if (nt) {
		patch(nt, g->p);
		pool_restore(g, &ps);
		j = load ? slot_load_next(g, b, slot, next) : exit_if_due(g, next, 1);
		if (j)
			patch(j, g->p);
		plan_note_nt(i, !load ? PN_NONE : j ? PN_EARLY : PN_EXIT);
	}
	pool_save(g, &fall_ps);
}

/* The block lookup of JR and JALR: s2 = the target; t1 = its block's
   check entry. The branches that leave go in miss[]; returns how many.
   RAM segments 0, 4 and 5 below 8 MiB: KSEG0 (0x80000000 up to
   0x80800000) is one signed test; the others take the full one. Uses t0
   and t1. live: the HLE vsync check from psxRegs (the shared routine,
   which a new check address does not rebuild), else env->bios_check (in
   blocks, which it flushes). */
static unsigned jlook_body(struct gen *g, const struct rv32rec_env *env, u8 **miss, int live)
{
	unsigned n = 0;
	u8 *seg, *kseg0;

	emit(g, LUI(T1, 0x80800000));
	kseg0 = g->p;
	emit(g, BLT(S2, T1, 0));
	emit(g, SRLI(T0, S2, 29));
	seg = g->p;
	emit(g, BEQ(T0, X0, 0));
	emit(g, SRLI(T0, T0, 1));
	emit(g, ADDI(T1, X0, 2));
	miss[n++] = g->p;
	emit(g, BNE(T0, T1, 0));
	patch(seg, g->p);
	emit(g, SLLI(T0, S2, 3));
	emit(g, SRLI(T0, T0, 3));
	emit(g, LUI(T1, 0x800000));
	miss[n++] = g->p;
	emit(g, BGEU(T0, T1, 0));
	patch(kseg0, g->p);
	/* t0 = RAM word; the low words hold the BIOS call vectors. */
	emit(g, SLLI(T0, S2, 11));
	emit(g, SRLI(T0, T0, 13));
	emit(g, ADDI(T1, X0, 0xc0 / 4));
	miss[n++] = g->p;
	emit(g, BGEU(T1, T0, 0));
	/* The dispatcher runs the HLE vsync check. */
	if (live)
		emit(g, LW(T1, S0, OFF(biosBranchCheck)));
	else
		li(g, T1, env->bios_check);
	miss[n++] = g->p;
	emit(g, BEQ(S2, T1, 0));
	li(g, T1, env->blocks);
	/* The word index is dead after this lookup. */
	emit(g, SLLI(T0, T0, 2));
	emit(g, ADD(T1, T0, T1));
	emit(g, LW(T1, T1, 0));
	miss[n++] = g->p;
	emit(g, BEQ(T1, X0, 0));
	emit(g, LW(T0, T1, -RV32REC_BODY));
	miss[n++] = g->p;
	emit(g, BNE(T0, S2, 0));
	emit(g, ADDI(T1, T1, RV32REC_CHECK - RV32REC_BODY));
	return n;
}

/* Translates JR or JALR at index i and its delay slot. The target block
   is found in env->blocks and entered at its event check. Low targets,
   where HLE BIOS calls are, and the HLE vsync check return to the
   dispatcher. */
static void emit_jump_reg(struct gen *g, struct block *b, unsigned i,
	u32 code, u32 slot, unsigned pending)
{
	u32 rd = code >> 11 & 31, pc = b->pc + 4 * i, rt;
	int kind = slot_kind(g->env, slot), ret;
	struct slot_branch br;
	u8 *miss[6], *way[2], *way_j[2], *gate = NULL;
	unsigned n = 0, ways = 0;

	ret = (code & 0x3f) == 0x08 ? RET(JUMP, 1) : RET(JUMPL, 1);
	cache_begin(g);
	emit(g, ANDI(S2, get(g, code >> 21 & 31, S2), -4));
	pend_commit(g, &g->cur);
	g->cur.reg = 0;
	if (g->dyn) {
		dyn_slot_step(g);
		g->dyn = rv32rec_dyn = 0;
	}
	if ((code & 0x3f) == 0x09 && rd) {
		put_const(g, rd, pc + 8);
	}
	br.code = code;
	br.pc = pc;
	br.target = 0;
	br.x = br.y = X0;
	br.reg = 1;
	t1_slot_store = 0;
	pending = emit_slot(g, pc + 4, slot, kind, pending + 1, &br);
	flush_cycles(g, pending);
	flush_main(g);
	/* Keep the JR return reason for the BIOS hook after a store exit. */
	if (kind == SLOT_STORE && !t1_slot_store)
		slot_store_exit(g, 1, 0, 0, 1, ret, 0, X0, X0);
	emit(g, SW(S2, S0, OFF(pc)));
	if ((rt = slot_load_reg(kind, slot))) {
		slot_load_pending(g, rt);
		leave_note(RV32_PC_SET, 0, 0, RV32_FX_HOST, rt, ret, 0);
		exit_now(g, ret);
		return;
	}
	/* Step blocks leave without the block lookup. */
	if (g->step) {
		leave_note(RV32_PC_SET, 0, 0, RV32_FX_HOST, 0, ret, 0);
		exit_now(g, ret);
		return;
	}

	/* JR ra, and with env->jrc_any every JR and JALR: the code cache
	   ways, each a guest pc that never matches (1) and an empty link slot
	   until the dispatcher fills it */
	if (g->env->jrc_any || ((code & 0x3f) == 0x08 && (code >> 21 & 31) == 31))
		ways = g->env->jrc_ways < 2 ? g->env->jrc_ways : 2;
	/* Beyond the instruction's room: the ways, the gate, the training
	   exit and its descriptor, with the block's tails still to come */
	if (ways && (!g->end || g->end - g->p < RV32REC_INSN_ROOM + JRC_BYTES(ways)
	    + EXIT_BYTES * b->nfix + TRAP_BYTES * g->ntrap + SLOW_BYTES * g->nslow
	    + DUE_BYTES * g->ndue + SEL_BYTES * g->nsel)) {
		rv32rec_room_short |= ways && g->end;
		ways = 0;
	}
	for (unsigned k = 0; k < ways; k++) {
		u8 *br;

		way[k] = g->p;
		emit32(g, LUI(T0, 0));
		emit32(g, ADDI(T0, T0, 1));
		br = g->p;
		emit32(g, BNE(S2, T0, 0));
		emit32(g, NOP);
		emit32(g, NOP);
		way_j[k] = g->p;
		emit(g, JAL(X0, 0));
		patch(br, g->p);
	}
	for (unsigned k = 0; k < ways; k++)
		patch(way_j[k], g->p);
	/* The lookup: in the shared routine, or here before it exists */
	if (g->env->jlook) {
		/* The routine reads psxRegs at sp */
		assert(!sp_push);
		call_to(g, RV32_CALL_JLOOK, g->env->jlook);
		miss[n++] = g->p;
		emit(g, BEQ(T1, X0, 0));
	} else
		n = jlook_body(g, g->env, miss, 0);
	leave_note(RV32_PC_SET, 0, 0, RV32_FX_HOST, 0, ret, 1);
	if (ways) {
		gate = g->p;
		emit32(g, JAL(X0, 0));
	}
	emit(g, JALR(X0, T1, 0));
	while (n)
		patch(miss[--n], g->p);
	leave_note(RV32_PC_SET, 0, 0, RV32_FX_HOST, 0, ret, 0);
	exit_now(g, ret);
	if (ways) {
		/* The training exit: the descriptor's address to env->jrc_site,
		   then the ordinary JR exit (pc is stored) */
		const struct rv32rec_env *e = g->env;
		struct rv32rec_jrc d = { .pc = b->pc, .ways = ways };
		u8 *at, *desc;
		u32 addr;
		s32 lo;

		if (!emit_over)
			write32(gate, JAL(X0, g->p - gate));
		li(g, T0, e->jrc_site);
		at = g->p;
		emit32(g, LUI(T1, 0));
		emit32(g, ADDI(T1, T1, 0));
		emit(g, SW(T1, T0, 0));
		leave_note(RV32_PC_SET, 0, 0, RV32_FX_HOST, 0, ret, 0);
		exit_now(g, ret);
		if ((uintptr_t)g->p & 2)
			emit16(g, C_NOP);
		desc = g->p;
		for (unsigned k = 0; k < ways; k++)
			d.way[k] = desc - way[k];
		d.gate = desc - gate;
		if (emit_room(g, (sizeof(d) + 3) & ~3u))
			memcpy(desc, &d, sizeof(d));
		g->p += (sizeof(d) + 3) & ~3u;
		addr = e->code_seen + (u32)((uintptr_t)desc - e->code_host);
		lo = (s32)(addr << 20) >> 20;
		if (!emit_over) {
			write32(at, LUI(T1, addr - (u32)lo));
			write32(at + 4, ADDI(T1, T1, lo));
		}
	}
}

/* Returns the register that the native instruction writes, or 0. */
static u32 native_dest(u32 code)
{
	struct rv32_op op;

	rv32rec_decode(code, &op);
	op.writes &= RV32_GPRS;
	return op.writes ? __builtin_ctzll(op.writes) : 0;
}

/* Ends a load to rt with its value in a0: written at once, or pending for
   the next instruction with dep. Either way a load to cur's register
   cancels cur, as doLoad() does. */
static void load_done(struct gen *g, u32 rt, int dep)
{
	if (dep)
		pend_new(g, rt);
	else if (rt && g->ld_in)
		put(g, rt, g->ld_in);
	else if (rt)
		put_new(g, rt, A0);
	g->ld_to = g->ld_in = 0;
	pend_done(g, rt);
}

/* Exits with pc = target before its instruction runs, with the pending
   loads in the interpreter slots. */
static void leave_pending(struct gen *g, u32 target, int ret)
{
	pend_publish(g, &g->ready, 0);
	pend_publish(g, &g->delayed, 1);
	exit_pc(g, target, ret, g->delayed.reg);
	leave_ready(g->ready.reg);
	g->ready.reg = g->delayed.reg = 0;
}

/* Translates the instruction at pc in a step block, with the runtime load
   in slot dloadSel pending; a branch also translates its slot. Sets
   *words. Returns 0 when a step block cannot run it. */
static int step_insn(struct gen *g, struct block *b, u32 pc, const u32 *src,
	unsigned count, unsigned *words)
{
	const struct rv32rec_env *env = g->env;
	u32 code = src[0], rt = code >> 16 & 31, target;
	struct rv32_site st;
	int n, load = 0;

	g->at.pc = pc;
	g->at.bd = 0;
	*words = 1;
	if (classify(code) == K_NATIVE) {
		site_here(g, &st, 0, RV32_PH_DURING);
		emit_native(g, code, &st, NULL);
		dyn_cancel(g, native_dest(code));
	} else if (!env->precise && load_index(code) >= 0) {
		emit_load(g, code, 1);
		dyn_load(g, rt);
		load = rt != 0;
	} else if (!env->precise && is_partial(code)) {
		emit_partial(g, code, 1);
		dyn_load(g, rt);
		load = rt != 0;
	} else if (!env->precise && env->cu2 && (n = cop2_index(code) + 1)) {
		emit_cop2(g, code, 1);
		if (n <= 2) {
			dyn_load(g, rt);
			load = rt != 0;
		}
	} else if (!env->precise && env->cu2 && is_gte(code)) {
		emit_gte(g, code, 1, 0);
	} else if (!env->precise && cop2_mem_index(code) >= 0) {
		emit_cop2_mem(g, code, 1, 0, pc + 4);
	} else if (is_mthilo(code)) {
		emit_mthilo(g, code);
	} else if ((n = muldiv_index(code) + 1)) {
		emit_muldiv(g, code, 1);
		rt = code >> 11 & 31;	/* rd of MFHI and MFLO */
		if (n <= 2 && rt) {
			put(g, rt, A0);
			dyn_cancel(g, rt);
		}
	} else if (!env->precise && store_index(code) >= 0) {
		emit_store(g, code, 1, 0, pc + 4);
	} else if (!env->precise && store_partial_index(code) >= 0) {
		emit_store_partial(g, code, 1, 0, pc + 4);
	} else if (count >= 2 && branch_target(code, pc, &target)
	    && slot_kind(env, src[1]) != SLOT_NONE) {
		emit_branch(g, b, 0, code, src[1], 0);
		/* Not taken */
		exit_slot(g, pc + 8, 1);
		*words = 2;
		return 1;
	} else if (count >= 2 && !env->precise && code >> 26 == 0
	    && (code & 0x3e) == 0x08 && slot_kind(env, src[1]) != SLOT_NONE) {
		emit_jump_reg(g, b, 0, code, src[1], 0);
		*words = 2;
		return 1;
	} else
		return 0;
	/* The next instruction applies the load left in slot dloadSel. */
	flush_cycles(g, 1);
	if (g->exits && !load && pc + 4 != env->bios_check)
		step_link(g, pc + 4);
	exit_pc(g, pc + 4, RET(CUT, 0), 0);
	return 1;
}

/* Calls the resident routine for the SYSCALL at pc: on success, continues
   at pc + 4 through a link slot, entering its block's body as the
   dispatcher would; otherwise falls through to the request exit. */
static void emit_resident(struct gen *g, u32 pc)
{
	u8 *slow;

	li(g, A1, pc);
	call_to(g, RV32_CALL_RESIDENT, g->env->resident);
	slow = g->p;
	emit(g, BEQ(A0, X0, 0));
	exit_slot(g, pc + 4, 0);
	patch(slow, g->p);
}

/* How the generator translates a guest word; see plan_build(). */
enum plan_op {
	PO_NATIVE, PO_LOAD, PO_PARTIAL, PO_COP2, PO_GTE, PO_COP2_MEM,
	PO_MTHILO, PO_MULDIV, PO_STORE, PO_STORE_PARTIAL, PO_BRANCH,
	PO_JUMP_REG, PO_REQUEST,
};

/* Memory access class of a load or store in the plan */
enum { MC_NONE, MC_CONST, MC_SP, MC_OTHER };

/* The block plan: per guest word, the decisions that do not depend on the
   output room. The emitter adds the room tests. */
struct plan_insn {
	u8 op;		/* enum plan_op */
	u8 kind;	/* enum kind */
	u8 target;	/* a branch in the block goes here */
	/* A load to a nonzero rt: early when the next word does not read rt
	   and allows the write at once (early_ok()); dep when the next two
	   words are not joins. seen: words read by that test, 0 when the
	   word is no such load. */
	u8 early, dep, seen;
	/* A load or store whose base register holds a constant here: kconst,
	   with the address base + offset in kaddr */
	u8 kconst;
	u32 kaddr;
	/* Low bits of the base register that are 0 here (0 to 2), from
	   writes in the block since the last join (plan_low()) */
	u8 klow;
#ifdef RV32REC_TEST
	/* Facts (plan_facts()), as the interpreter runs the block from its
	   start: the register written and its new version (a delayed load's
	   version starts at its commit); the access class, width and store
	   flag; the address (MC_CONST) or the sp offset from the block entry
	   (MC_SP). */
	u8 def, ver, mem, width, store;
	u32 addr;
	/* Set by the emitter: the load was written at once (no pending load
	   after it); see plan_facts(final). */
	u8 fin_early;
	/* Set by the emitter for a branch: how the not-taken and the taken
	   paths left its delay slot load (PN_*). */
	u8 fin_nt, fin_t;
#endif
};

static EXT_RAM_BSS_ATTR struct plan_insn plan[RV32REC_BLOCK_INSNS];
/* Each word of the plan decoded once, in order: plan_op[0, plan_dn) */
static EXT_RAM_BSS_ATTR struct rv32_op plan_op[RV32REC_BLOCK_INSNS];
static unsigned plan_dn;

static const struct rv32_op *plan_op_at(const u32 *src, unsigned i)
{
	for (; plan_dn <= i; plan_dn++)
		rv32rec_decode(src[plan_dn], &plan_op[plan_dn]);
	return &plan_op[i];
}

/* The decoded delay slot of the branch at word i: the plan's when the
   block is planned, else decoded into *op */
static const struct rv32_op *slot_op(const struct gen *g, const struct block *b,
	unsigned i, u32 slot, struct rv32_op *op)
{
	if (!g->step && plan_pc == b->pc && i + 1 < plan_n && b->src[i + 1] == slot)
		return plan_op_at(b->src, i + 1);
	rv32rec_decode(slot, op);
	return op;
}

/* The pc and word count of the block that plan[] holds */
static u32 plan_pc;
static unsigned plan_n;

/* The address of the load or store at g->at.pc when its base register
   is a constant there (plan_build()) */
static int const_addr(const struct gen *g, u32 *addr)
{
	u32 i = (g->at.pc - plan_pc) / 4;

	if (i >= plan_n || !plan[i].kconst)
		return 0;
	*addr = plan[i].kaddr;
	return 1;
}

/* Low zero bits of x, at most 2 */
static unsigned low_zeros(u32 x)
{
	return x & 1 ? 0 : x & 2 ? 1 : 2;
}

/* Low bits of the base register of the load or store at g->at.pc that
   are 0 (0 to 2) */
static unsigned base_low(const struct gen *g)
{
	u32 i = (g->at.pc - plan_pc) / 4;

	return i < plan_n ? plan[i].klow : 0;
}

/* Low bits of the address of the load or store code at g->at.pc that
   are 0 (0 to 2) */
static unsigned addr_low(const struct gen *g, u32 code)
{
	unsigned b = base_low(g), d = low_zeros(code);

	return b < d ? b : d;
}
#ifdef RV32REC_TEST
#define PLAN_EARLY(i, v)	(plan[i].fin_early = (v))
#else
#define PLAN_EARLY(i, v)	((void)0)
#endif

static void plan_note_nt(unsigned i, int how)
{
#ifdef RV32REC_TEST
	if (i < RV32REC_BLOCK_INSNS)
		plan[i].fin_nt = how;
#else
	(void)i;
	(void)how;
#endif
}

static void plan_note_t(unsigned i, int how)
{
#ifdef RV32REC_TEST
	if (i < RV32REC_BLOCK_INSNS)
		plan[i].fin_t = how;
#else
	(void)i;
	(void)how;
#endif
}
/* The value an ALU instruction writes when its operands are known, as
   the interpreter computes it; returns 0 when it cannot be known here. */
static int plan_alu(u32 code, u32 pc, const u8 *known, const u32 *val, u32 *out)
{
	u32 rs = code >> 21 & 31, rt = code >> 16 & 31, a = val[rs], b = val[rt];
	u32 imm = (u32)(s32)(s16)code, sh = code >> 6 & 31;

	switch (code >> 26) {
	case 0x00:
		switch (code & 63) {
		case 0x00: if (!known[rt]) return 0; *out = b << sh; return 1;
		case 0x02: if (!known[rt]) return 0; *out = b >> sh; return 1;
		case 0x03: if (!known[rt]) return 0; *out = (u32)((s32)b >> sh); return 1;
		case 0x09: *out = pc + 8; return 1;	/* JALR link */
		}
		if (!known[rs] || !known[rt])
			return 0;
		switch (code & 63) {
		case 0x04: *out = b << (a & 31); return 1;
		case 0x06: *out = b >> (a & 31); return 1;
		case 0x07: *out = (u32)((s32)b >> (a & 31)); return 1;
		case 0x21: *out = a + b; return 1;
		case 0x23: *out = a - b; return 1;
		case 0x24: *out = a & b; return 1;
		case 0x25: *out = a | b; return 1;
		case 0x26: *out = a ^ b; return 1;
		case 0x27: *out = ~(a | b); return 1;
		case 0x2a: *out = (s32)a < (s32)b; return 1;
		case 0x2b: *out = a < b; return 1;
		}
		return 0;
	case 0x01:
	case 0x03:
		*out = pc + 8;	/* BLTZAL, BGEZAL, JAL link */
		return 1;
	case 0x0f:
		*out = code << 16;
		return 1;
	}
	if (!known[rs])
		return 0;
	switch (code >> 26) {
	case 0x09: *out = a + imm; return 1;
	case 0x0a: *out = (s32)a < (s32)imm; return 1;
	case 0x0b: *out = a < imm; return 1;
	case 0x0c: *out = a & (code & 0xffff); return 1;
	case 0x0d: *out = a | (code & 0xffff); return 1;
	case 0x0e: *out = a ^ (code & 0xffff); return 1;
	}
	return 0;	/* ADDI may raise overflow; others are not ALU */
}

/* Access width in bytes of a load or store, or 0 */
static unsigned plan_width(u32 code, int *store)
{
	*store = 0;
	switch (code >> 26) {
	case 0x20: case 0x24: return 1;
	case 0x21: case 0x25: return 2;
	case 0x22: case 0x23: case 0x26: case 0x32: return 4;
	case 0x28: *store = 1; return 1;
	case 0x29: *store = 1; return 2;
	case 0x2a: case 0x2b: case 0x2e: case 0x3a: *store = 1; return 4;
	}
	return 0;
}

/* Low bits that are 0 (0 to 2) of the value an ALU instruction writes,
   from those of its operands (low) */
static unsigned plan_low(u32 code, const u8 *low)
{
	unsigned a = low[code >> 21 & 31], b = low[code >> 16 & 31];
	unsigned imm = low_zeros(code), sh = code >> 6 & 31;

	switch (code >> 26) {
	case 0x00:
		switch (code & 63) {
		case 0x00: return b + sh < 2 ? b + sh : 2;	/* SLL */
		case 0x21: case 0x23: case 0x25: case 0x26:	/* ADDU, SUBU, OR, XOR */
			return a < b ? a : b;
		case 0x24: return a > b ? a : b;	/* AND */
		}
		return 0;
	case 0x09: case 0x0d: case 0x0e:	/* ADDIU, ORI, XORI */
		return a < imm ? a : imm;
	case 0x0c: return a > imm ? a : imm;	/* ANDI */
	}
	return 0;
}

/* Sets kconst, kaddr and klow of pi, the word code at pc, from the
   constant registers (known, val) and the low zero bits (low), then
   applies its write to them: an ALU result when known, else unknown. A
   load is unknown from its own word, before its delay ends. */
static void plan_const(struct plan_insn *pi, u32 code, const struct rv32_op *op, u32 pc,
	u8 *known, u32 *val, u8 *low)
{
	u32 base = code >> 21 & 31, w, v = 0;
	int store;

	pi->kconst = plan_width(code, &store) && known[base];
	pi->kaddr = val[base] + (u32)(s32)(s16)code;
	pi->klow = low[base];
	w = op->writes & RV32_GPRS ? __builtin_ctzll(op->writes & RV32_GPRS) : 0;
	if (w) {
		known[w] = plan_alu(code, pc, known, val, &v);
		low[w] = known[w] ? low_zeros(v) : plan_low(code, low);
		val[w] = v;
	}
}

#ifdef RV32REC_TEST
/* The plan facts below are checked by the plan tests; the emitter does
   not use them yet (S1). */

/* Loads pending at the boundary before word b (b = count: after the
   last), as the interpreter's slots: ready is applied by word b's step,
   delay by the next one. 0 for none. */
static u8 plan_ready[RV32REC_BLOCK_INSNS + 1], plan_delay[RV32REC_BLOCK_INSNS + 1];
/* The same by the interpreter's rules alone, before the emitter's choices
   (early writes, paths that leave): the state at branch exits */
static u8 plan_sready[RV32REC_BLOCK_INSNS + 1], plan_sdelay[RV32REC_BLOCK_INSNS + 1];
/* Words in the last plan */
static unsigned plan_count;

/* Fills the facts of plan[] for b, as the interpreter would run it from
   the block start: register versions with the load delay (a load is seen
   by the second next instruction; a write by the next one cancels it),
   known values, the sp offset from the block entry, and the class of
   each access. A join drops every fact. */
static void plan_facts(const struct block *b, int final)
{
	u8 known[32] = {1}, ver[32] = {0}, sp_ok = 1, dead = 0;
	/* Loads pending, as the interpreter's two load slots: register and
	   the index whose instruction first sees the value */
	struct { u8 reg; unsigned at; } pend[2] = {{0}};
	u32 val[32] = {0};
	s32 spd = 0;
	unsigned i, k;

	plan_count = b->count;
	for (i = 0; i <= b->count; i++) {
		struct plan_insn *pi = &plan[i];

		/* Only joins reach the words after a not-taken path that left the
		   block; joins have no pending load. */
		if (i < b->count && pi->target && dead) {
			dead = 0;
			pend[0].reg = pend[1].reg = 0;
		}
		plan_ready[i] = plan_delay[i] = dead ? 0xff : 0;
		for (k = 0; !dead && k < 2; k++) {
			if (pend[k].reg && pend[k].at == i)
				plan_ready[i] = pend[k].reg;
			if (pend[k].reg && pend[k].at == i + 1)
				plan_delay[i] = pend[k].reg;
		}
		if (final && i >= 2 && plan[i - 2].fin_nt == PN_EXIT && plan[i - 2].op == PO_BRANCH)
			dead = 1, plan_ready[i] = plan_delay[i] = 0xff;
		if (!final) {
			plan_sready[i] = plan_ready[i];
			plan_sdelay[i] = plan_delay[i];
		}
		if (i == b->count)
			break;
		u32 code = b->src[i], pc = b->pc + 4 * i, base = code >> 21 & 31, v;
		struct rv32_op op;
		u32 w;
		int store;

		if (pi->target) {
			memset(known + 1, 0, 31);
			sp_ok = 0;
		}
		for (k = 0; k < 2; k++)
			if (pend[k].reg && pend[k].at == i) {
				known[pend[k].reg] = 0;
				ver[pend[k].reg]++;
				if (pend[k].reg == 29)
					sp_ok = 0;
				pend[k].reg = 0;
			}
		pi->mem = MC_NONE;
		pi->addr = 0;
		pi->width = plan_width(code, &store);
		pi->store = store;
		if (pi->width) {
			if (known[base]) {
				pi->mem = MC_CONST;
				pi->addr = val[base] + (u32)(s32)(s16)code;
			} else if (base == 29 && sp_ok) {
				pi->mem = MC_SP;
				pi->addr = (u32)(spd + (s16)code);
			} else
				pi->mem = MC_OTHER;
		}
		rv32rec_decode(code, &op);
		w = op.writes & RV32_GPRS ? __builtin_ctzll(op.writes & RV32_GPRS) : 0;
		pi->def = w;
		pi->ver = 0;
		if (!final)
			pi->fin_early = pi->fin_nt = pi->fin_t = 0;
		if (!w)
			continue;
		/* A write or a load to a register with a load pending cancels
		   that load, as dloadRt() and doLoad() do. */
		for (k = 0; k < 2; k++)
			if (pend[k].reg == w)
				pend[k].reg = 0;
		if (op.effect & RV32_E_DELAY) {
			/* The emitter wrote it at once: same value, nothing pending.
			   A delay slot load counts so on the not-taken path. */
			if (final && (pi->fin_early || (i >= 1 && plan[i - 1].op == PO_BRANCH
			    && plan[i - 1].fin_nt == PN_EARLY))) {
				ver[w]++;
				pi->ver = ver[w];
				known[w] = 0;
				if (w == 29)
					sp_ok = 0;
				continue;
			}
			k = pend[0].reg ? 1 : 0;
			pend[k].reg = w;
			pend[k].at = i + 2;
			pi->ver = ver[w] + 1;
			continue;
		}
		ver[w]++;
		pi->ver = ver[w];
		if (w == 29 && sp_ok && (code >> 26 == 0x09 || code >> 26 == 0x08)
		    && base == 29) {
			spd += (s16)code;
			known[29] = 0;
			continue;
		}
		if (w == 29)
			sp_ok = 0;
		known[w] = plan_alu(code, pc, known, val, &v);
		val[w] = v;
	}
}
#endif

#ifdef RV32REC_TEST
/* Access counts of the translated words by class, width and direction,
   for the access distribution (design.txt 2.4) */
unsigned rv32rec_plan_access[4][5][2];

int rv32rec_plan_taken_early(unsigned i)
{
	return i < plan_count && plan[i].fin_t == PN_EARLY;
}

void rv32rec_plan_pending(unsigned b, int branch, int *ready, int *delay)
{
	*ready = b > plan_count ? -1 : branch ? plan_sready[b] : plan_ready[b];
	*delay = b > plan_count ? -1 : branch ? plan_sdelay[b] : plan_delay[b];
}

unsigned rv32rec_plan_facts(struct rv32_fact *out, unsigned max)
{
	unsigned n = plan_count < max ? plan_count : max;

	for (unsigned i = 0; i < n; i++) {
		out[i].def = plan[i].def;
		out[i].ver = plan[i].ver;
		out[i].mem = plan[i].mem;
		out[i].width = plan[i].width;
		out[i].store = plan[i].store;
		out[i].addr = plan[i].addr;
	}
	return n;
}
#endif

static inline __attribute__((always_inline)) int cop2_inline(int k, int rd);

/* A guard of the block failed at at, or every guard (RV32REC_T1_ALL) */
static int t1_failed(const struct rv32rec_env *env, u32 block, u32 at)
{
	const struct rv32rec_t1_no *e;

	if (!env->t1_no)
		return 0;
	e = (const struct rv32rec_t1_no *)env->t1_no + RV32REC_T1_SLOT(block, at);
	return e->block == block && e->at == at;
}

#ifdef RV32REC_T1_TEST
/* Test hook: covered loads planned in the last block at rv32rec_t1_watch */
u32 rv32rec_t1_watch;
unsigned rv32rec_t1_watch_covered;
#endif

/* The base of the fact of guard a */
static u32 t1_base(const struct block *b, unsigned a)
{
	return t1_pre[a] ? t1_pre[a] - 1u : b->src[a] >> 21 & 31;
}

/* The delay slot at i of a branch, before the branch ends its facts (it
   runs on both paths): a load or store through a base with a fact is
   covered and widens the guard's interval. No guard goes in a slot; with
   t1_f3, a base without a fact gets one at the branch word, unless a
   load is pending there, the branch writes the base, or a guard failed
   there. */
static void t1_slot(const struct rv32rec_env *env, const struct block *b, unsigned i,
	u32 *live, s16 *alive, u32 written)
{
	const struct plan_insn *pi = &plan[i];
	u32 code = b->src[i], base = code >> 21 & 31;
	int st = pi->op == PO_STORE, k = load_index(code), a;
	unsigned w = st ? 1u << store_index(code) : k < 2 ? 1 : k < 4 ? 2 : 4;
	s32 d = (s16)code;

	if ((pi->op != PO_LOAD && !st) || pi->kconst || !base
	    || (st && (env->ram & 0xfff))
	    || d < -2048 || d + 4 > 2047 || (d & (w - 1)))
		return;
	a = *live >> base & 1 ? alive[base] : -1;
	if (a == -1 && t1_f3 && i >= 1) {
		u32 lc = i >= 2 ? b->src[i - 2] : 0;

		if ((i >= 2 && lc >> 26 >= 32 && lc >> 26 <= 38)
		    || ((u32)plan_op_at(b->src, i - 1)->writes >> base & 1))
			return;
		if (t1_failed(env, b->pc, b->pc + 4 * (i - 1))
		    || (!(written >> base & 1)
		    && t1_failed(env, b->pc, RV32REC_T1_BASE(base))))
			return;
		a = i - 1;
		*live |= 1u << base;
		alive[base] = a;
		t1_pre[a] = base + 1;
		t1_cnt[a] = 0;
		t1_st[a] = st;
		t1_lo[a] = d;
		t1_hi[a] = d + w;
		t1_wmax[a] = w;
	}
	if (a < 0)
		return;
	t1_role[i] = 2;
	t1_of[i] = a;
	t1_cnt[a]++;
	t1_st[a] |= st;
	if (d < t1_lo[a])
		t1_lo[a] = d;
	if (d + (s32)w > t1_hi[a])
		t1_hi[a] = d + w;
	if (w > t1_wmax[a])
		t1_wmax[a] = w;
}

/* keep: facts go on after branches (F1a) */
static void t1_scan(const struct rv32rec_env *env, const struct block *b, int keep)
{
	s16 alive[32];
	u32 live = 0;	/* bases whose alive[] entry holds */
	u32 written = 0;	/* bases written so far in the block */
	unsigned i;
	/* F3 at each in-block target: the bases live on every forward
	   arrival with the same guard, the branch arrivals seen and needed
	   (only branches with a translated slot are seen), and whether a backward
	   branch arrives */
	static u32 tl[RV32REC_BLOCK_INSNS];
	static EXT_RAM_BSS_ATTR s8 ta[RV32REC_BLOCK_INSNS][32];
	_Static_assert(RV32REC_BLOCK_INSNS <= 128, "guard indexes fit s8");
	static u8 tn[RV32REC_BLOCK_INSNS], tneed[RV32REC_BLOCK_INSNS], tback[RV32REC_BLOCK_INSNS];
	u32 tg;
	int to;

	for (i = 0; i < 32; i++)
		alive[i] = -1;
	for (i = 0; t1_f3 && i < plan_n; i++)
		tn[i] = tneed[i] = tback[i] = 0;
	for (i = 0; t1_f3 && i < plan_n; i++)
		if (branch_target(b->src[i], b->pc + 4 * i, &tg)
		    && (to = block_index(b, tg)) >= 0) {
			if ((unsigned)to > i + 1)
				tneed[to]++;
			else
				tback[to] = 1;
		}
	for (i = 0; i < plan_n; i++) {
		const struct plan_insn *pi = &plan[i];
		u32 code = b->src[i], base = code >> 21 & 31;
		/* LWC2 and SWC2 of CP2 registers that run inline */
		int c2 = pi->op == PO_COP2_MEM, st = pi->op == PO_STORE
			|| (c2 && cop2_mem_index(code));

		t1_role[i] = 0;
		if (pi->target) {
			if (t1_f3 && keep && !tback[i] && tn[i] && tn[i] == tneed[i]) {
				live &= tl[i];
				for (u32 m = live; m; m &= m - 1)
					if (alive[__builtin_ctz(m)] != ta[i][__builtin_ctz(m)])
						live &= ~(m & -m);
			} else
				live = 0;
		}
		if (c2 && !cop2_inline(st ? 0 : 2, code >> 16 & 31))
			c2 = 0;
		if ((pi->op == PO_LOAD || pi->op == PO_STORE || c2)
		    && (!st || !(env->ram & 0xfff)) && base && !pi->kconst) {
			s32 d = (s16)code;
			int k = load_index(code), a = live >> base & 1 ? alive[base] : -1;
			unsigned w = c2 ? 4 : st ? 1u << store_index(code)
				: k < 2 ? 1 : k < 4 ? 2 : 4;

			if (d < -2048 || d + 4 > 2047 || (d & (w - 1)))
				;
			else if (a >= 0) {
				t1_role[i] = 2;
				t1_of[i] = a;
				t1_cnt[a]++;
				t1_st[a] |= st;
				if (d < t1_lo[a])
					t1_lo[a] = d;
				if (d + (s32)w > t1_hi[a])
					t1_hi[a] = d + w;
				if (w > t1_wmax[a])
					t1_wmax[a] = w;
			} else if (a == -1) {
				live |= 1u << base;
				/* A guard failed here, or the block follows a failed
				   access through the same base: the base stays
				   uncovered until its fact would end. */
				if (t1_failed(env, b->pc, b->pc + 4 * i)
				    || (!(written >> base & 1)
				    && t1_failed(env, b->pc, RV32REC_T1_BASE(base))))
					alive[base] = -2;
				else {
					alive[base] = i;
					t1_role[i] = 1;
					t1_cnt[i] = 0;
					t1_st[i] = st;
					t1_lo[i] = d;
					t1_hi[i] = d + w;
					t1_wmax[i] = w;
				}
			}
		}
		{
			u32 wr = (u32)plan_op_at(b->src, i)->writes;

			written |= wr;
			live &= ~wr;
		}
		if (pi->op == PO_BRANCH && keep) {
			/* The facts go on after the branch (a join, a target,
			   ends them); what its delay slot writes ends the facts
			   of those bases */
			unsigned bi = i;

			if (i + 1 < plan_n) {
				u32 wr = (u32)plan_op_at(b->src, ++i)->writes;

				t1_role[i] = 0;
				t1_slot(env, b, i, &live, alive, written);
				written |= wr;
				live &= ~wr;
			}
			/* F3: the facts the taken way brings to a forward
			   target */
			if (t1_f3 && branch_target(b->src[bi], b->pc + 4 * bi, &tg)
			    && (to = block_index(b, tg)) > (int)bi + 1) {
				if (!tn[to]) {
					tl[to] = live;
					for (u32 m = live; m; m &= m - 1)
						ta[to][__builtin_ctz(m)] = alive[__builtin_ctz(m)];
				} else {
					tl[to] &= live;
					for (u32 m = tl[to]; m; m &= m - 1)
						if (ta[to][__builtin_ctz(m)] != alive[__builtin_ctz(m)])
							tl[to] &= ~(m & -m);
				}
				tn[to]++;
			}
		} else if (pi->op == PO_BRANCH || pi->op == PO_JUMP_REG
		    || pi->op == PO_REQUEST || (!RV32REC_F2 && (pi->op == PO_GTE
		    || (pi->op == PO_COP2
		    && !cop2_inline(cop2_index(code), code >> 11 & 31))))) {
			if ((pi->op == PO_BRANCH || pi->op == PO_JUMP_REG) && i + 1 < plan_n) {
				t1_role[++i] = 0;
				t1_slot(env, b, i, &live, alive, written);
			}
			live = 0;
		}
	}
	for (i = 0; i < plan_n; i++)
		if (t1_role[i] == 1 && !t1_cnt[i])
			t1_role[i] = 0;
}

/* The value of R-type ALU code from rs = a and rt = b in *v: shifts,
   ADD(U), SUB(U), AND, OR, XOR, NOR (ADD and SUB as if no overflow: a
   trap leaves the block). Returns 0 for others. */
static int alu_fold(u32 code, u32 a, u32 b, u32 *v)
{
	switch (code & 63) {
	case 0: *v = b << (code >> 6 & 31); return 1;
	case 2: *v = b >> (code >> 6 & 31); return 1;
	case 3: *v = (u32)((s32)b >> (code >> 6 & 31)); return 1;
	case 32: case 33: *v = a + b; return 1;
	case 34: case 35: *v = a - b; return 1;
	case 36: *v = a & b; return 1;
	case 37: *v = a | b; return 1;
	case 38: *v = a ^ b; return 1;
	case 39: *v = ~(a | b); return 1;
	}
	return 0;
}

/* The value that load op (LB, LH, LW, LBU, LHU) reads at guest address
   a now, in *v: RAM (its 8 MiB of mirrors in KUSEG, KSEG0 and KSEG1) and
   the scratchpad (the same segments) only, never I/O. Returns 0 for others
   and unaligned a. */
static int sp_peek(const struct rv32rec_env *env, u32 op, u32 a, u32 *v)
{
	u32 n = op == 0x23 ? 4 : op == 0x21 || op == 0x25 ? 2 : 1, seg = a >> 29;
	u32 l = a & 0x1fffffff;
	const u8 *p;

	if ((a & (n - 1)) || (seg != 0 && seg != 4 && seg != 5))
		return 0;
	if (env->peek_ram && l < 0x800000)
		p = (const u8 *)env->peek_ram + (l & 0x1fffff);
	else if (env->peek_spad && l >> 10 == 0x1f800000 >> 10)
		p = (const u8 *)env->peek_spad + (l & 0x3ff);
	else
		return 0;
	*v = n == 4 ? (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24
		: n == 2 ? (u32)p[0] | (u32)p[1] << 8 : p[0];
	if (op == 0x20)
		*v = (u32)(s32)(s8)*v;
	else if (op == 0x21)
		*v = (u32)(s32)(s16)*v;
	return 1;
}

#ifdef RV32REC_T1_TEST
/* Test hooks: loads whose value sp_predict() took; sp_peek() itself */
unsigned rv32rec_sp_peeks;
int rv32rec_sp_peek(const struct rv32rec_env *env, u32 op, u32 a, u32 *v)
{
	return sp_peek(env, op, a, v);
}
#endif

/* Fills sp_val, sp_ok and sp_ld for the planned words. A load's value
   is the base's expected value from the word after its delay slot on
   (the slot sees the old register; a slot that writes it drops the
   value). Values from loads and what is computed from them only order
   the scratchpad test (sp_ld). */
static void sp_predict(const struct rv32rec_env *env, const struct block *b)
{
	const u32 *gpr = (const u32 *)env->gpr;
	u32 val[32], ok = gpr ? ~1u : 0, ld = 0, pend_r = 0, pend_v = 0;

	for (unsigned r = 0; r < 32; r++)
		val[r] = r && gpr ? gpr[r] : 0;
	for (unsigned i = 0; i < plan_n; i++) {
		u32 code = b->src[i], op = code >> 26, rs = code >> 21 & 31, rt = code >> 16 & 31;
		u32 rd = code >> 11 & 31, w = (u32)plan_op_at(b->src, i)->writes, from = ld;
		u32 r = pend_r, v = pend_v;

		sp_ok[i] = rs && (ok >> rs & 1);
		sp_val[i] = val[rs];
		sp_ld[i] = ld >> rs & 1;
		pend_r = 0;
		ld &= ~w;
		if (rt && w == 1u << rt && (op == 9 || op == 13) && (!rs || (ok >> rs & 1))) {
			val[rt] = op == 9 ? val[rs] + (u32)(s32)(s16)code : val[rs] | (code & 0xffff);
			ok |= 1u << rt;
			ld |= (from >> rs & 1) << rt;
		} else if (rt && w == 1u << rt && (op == 12 || op == 14) && (!rs || (ok >> rs & 1))) {
			val[rt] = op == 12 ? val[rs] & (code & 0xffff) : val[rs] ^ (code & 0xffff);
			ok |= 1u << rt;
			ld |= (from >> rs & 1) << rt;
		} else if (rt && w == 1u << rt && op == 15) {
			val[rt] = code << 16;
			ok |= 1u << rt;
		} else if (env->img && op == 0 && rd && w == 1u << rd
		    && (!rs || (ok >> rs & 1)) && (!rt || (ok >> rt & 1))
		    && alu_fold(code, val[rs], val[rt], &val[rd])) {
			ok |= w;
			ld |= ((from >> rs | from >> rt) & 1) << rd;
		} else {
			ok &= ~w;
			if (rt && w == 1u << rt && (op == 0x20 || op == 0x21 || op == 0x23
			    || op == 0x24 || op == 0x25) && rs && (ok >> rs & 1)
			    && sp_peek(env, op, val[rs] + (u32)(s32)(s16)code, &pend_v)) {
				pend_r = rt;
#ifdef RV32REC_T1_TEST
				rv32rec_sp_peeks++;
#endif
			}
		}
		/* The load of the word before lands after this one */
		if (r && !(w >> r & 1)) {
			val[r] = v;
			ok |= 1u << r;
			ld |= 1u << r;
		}
	}
}

static void t1_plan(const struct rv32rec_env *env, const struct block *b)
{
	static u8 f3_role[RV32REC_BLOCK_INSNS], f3_pre[RV32REC_BLOCK_INSNS];
	static u16 f3_of[RV32REC_BLOCK_INSNS];
	unsigned i;
	int f3 = 0;

	t1_planned = env->t1 && !t1_failed(env, b->pc, RV32REC_T1_ALL);
	if (!t1_planned)
		return;
	memset(t1_pre, 0, plan_n);
	jk_any = 0;
	/* F3: a scan with branch-word guards and join facts first, when a
	   delay slot holds a load or store */
	for (i = 0; RV32REC_F3 && !f3 && i + 1 < plan_n; i++)
		f3 = plan[i].op == PO_BRANCH
			&& (plan[i + 1].op == PO_LOAD || plan[i + 1].op == PO_STORE);
	if (f3) {
		t1_f3 = 1;
		t1_scan(env, b, 1);
		t1_f3 = 0;
		f3 = 0;
		for (i = 0; i < plan_n; i++) {
			f3_role[i] = t1_role[i];
			f3_of[i] = t1_of[i];
			f3_pre[i] = t1_pre[i];
			f3 |= t1_pre[i] != 0;
		}
		memset(t1_pre, 0, plan_n);
	}
	if (RV32REC_F1A) {
		/* F1a keeps the guards of the plan without it: a guard or a
		   lone access after a branch is covered by an earlier guard
		   of the fact when its accesses lie in that guard's interval
		   and tests */
		static u8 role[RV32REC_BLOCK_INSNS];
		static u16 of[RV32REC_BLOCK_INSNS];

		/* With no branch before the last two words, both views are
		   the same: the last branch's slot ends the block. */
		for (i = 0; i + 2 < plan_n && plan[i].op != PO_BRANCH; i++)
			;
		if (i + 2 >= plan_n) {
			t1_scan(env, b, 0);
			goto f2;
		}
		t1_scan(env, b, 1);
		memcpy(role, t1_role, plan_n);
		memcpy(of, t1_of, plan_n * sizeof(*of));
		t1_scan(env, b, 0);
		for (i = 0; i < plan_n; i++) {
			unsigned a = of[i], k;
			s32 lo, hi, w;
			int st;

			if (role[i] != 2 || t1_role[i] == 2 || t1_role[a] != 1
			    || t1_failed(env, b->pc, b->pc + 4 * i))
				continue;
			if (t1_role[i] == 1) {
				lo = t1_lo[i];
				hi = t1_hi[i];
				w = t1_wmax[i];
				st = t1_st[i];
			} else {
				u32 code = b->src[i];

				st = plan[i].op == PO_STORE || (plan[i].op == PO_COP2_MEM
					&& cop2_mem_index(code));
				k = load_index(code);
				w = plan[i].op == PO_COP2_MEM ? 4 : st
					? 1 << store_index(code) : k < 2 ? 1 : k < 4 ? 2 : 4;
				lo = (s16)code;
				hi = lo + w;
			}
			if (lo < t1_lo[a] || hi > t1_hi[a] || w > t1_wmax[a]
			    || (st && !t1_st[a]))
				continue;
			if (t1_role[i] == 1)
				for (k = i + 1; k < plan_n; k++)
					if (t1_role[k] == 2 && t1_of[k] == i)
						t1_of[k] = a;
			t1_role[i] = 2;
			t1_of[i] = a;
		}
	} else
		t1_scan(env, b, 0);
f2:
	/* F3: the fact of a branch-word guard of that scan with two or more
	   accesses the plan does not cover takes those accesses. A plan guard
	   among them hands its covered accesses over. */
	for (unsigned a = 0; f3 && a < plan_n; a++) {
		unsigned n = 0, st = 0;
		s32 lo = 0x7fff, hi = -0x8000, w = 0;

		if (!f3_pre[a])
			continue;
		for (i = a + 1; i < plan_n; i++) {
			if (f3_role[i] != 2 || f3_of[i] != a || t1_role[i] == 2)
				continue;
			n++;
			/* i and, for a plan guard, the accesses it covers */
			for (unsigned j = i; j < plan_n; j++) {
				const struct plan_insn *pj = &plan[j];
				u32 code = b->src[j];
				int k = load_index(code), c2 = pj->op == PO_COP2_MEM;
				int jst = pj->op == PO_STORE || (c2 && cop2_mem_index(code));
				s32 d = (s16)code, wj = c2 ? 4 : jst ? 1 << store_index(code)
					: k < 2 ? 1 : k < 4 ? 2 : 4;

				if (j > i && (t1_role[i] != 1 || t1_role[j] != 2 || t1_of[j] != i))
					continue;
				st |= jst;
				if (d < lo)
					lo = d;
				if (d + wj > hi)
					hi = d + wj;
				if (wj > w)
					w = wj;
			}
		}
		if (n < 2)
			continue;
		jk_any = 1;
		t1_pre[a] = f3_pre[a];
		t1_cnt[a] = n;
		t1_st[a] = st;
		t1_lo[a] = lo;
		t1_hi[a] = hi;
		t1_wmax[a] = w;
		for (i = a + 1; i < plan_n; i++)
			if (f3_role[i] == 2 && f3_of[i] == a && t1_role[i] != 2) {
				if (t1_role[i] == 1)
					for (unsigned j = i + 1; j < plan_n; j++)
						if (t1_role[j] == 2 && t1_of[j] == i)
							t1_of[j] = a;
				t1_role[i] = 2;
				t1_of[i] = a;
			}
	}
	/* F3: joins keep the T1 pointers that covered accesses of a
	   branch-word guard past them use */
	for (i = 0; jk_any && i < plan_n; i++)
		jk_want[i] = 0;
	for (i = 0; jk_any && i < plan_n; i++)
		if (t1_role[i] == 2 && t1_pre[t1_of[i]])
			for (unsigned j = t1_of[i] + 1; j <= i; j++)
				if (plan[j].target)
					jk_want[j] |= 1u << (t1_pre[t1_of[i]] - 1u);
	/* F2: a call keeps the facts of guards before it with covered
	   accesses after it */
	/* The scan counts now hold each guard's last access. */
	for (i = 0; i < plan_n; i++) {
		t1_keep_at[i] = 0;
		t1_cnt[i] = 0;
	}
	for (i = 0; RV32REC_F2 && i < plan_n; i++)
		if (t1_role[i] == 2)
			t1_cnt[t1_of[i]] = i;
	for (i = 0; RV32REC_F2 && i < plan_n; i++)
		if (t1_cnt[i]) {
			u32 mask = 1u << t1_base(b, i);

			for (unsigned j = i + 1; j < t1_cnt[i]; j++)
				t1_keep_at[j] |= mask;
		}
#ifdef RV32REC_T1_TEST
	if (b->pc == rv32rec_t1_watch) {
		rv32rec_t1_watch_covered = 0;
		for (i = 0; i < plan_n; i++)
			rv32rec_t1_watch_covered += t1_role[i] == 2;
	}
#endif
}

/* Fills plan for the block. b->is_target is set. */
static void plan_build(const struct rv32rec_env *env, const struct block *b)
{
	const u32 *src = b->src;
	unsigned i, count = b->count, seen;
	u32 code, rt, target;
	int n;
	/* Constant registers (plan_const()), dropped at joins. Translation
	   stops before word end; later words get no constants. */
	u8 known[32] = {1}, low[32] = {2};
	u32 val[32] = {0};
	unsigned end = count;

	plan_pc = b->pc;
	plan_n = count;
	plan_dn = 0;
	for (i = 0; i < count; i++) {
		struct plan_insn *pi = &plan[i];

#ifndef RV32REC_TEST
		/* Translation stops at end; the plan tests read every word. */
		if (i >= end)
			break;
#endif
		code = src[i];
		rt = code >> 16 & 31;
		pi->kind = plan_op_at(src, i)->kind;
		pi->target = b->is_target[i];
		pi->early = pi->dep = pi->seen = 0;
		if (pi->target) {
			memset(known + 1, 0, sizeof(known) - 1);
			memset(low + 1, 0, sizeof(low) - 1);
		}
		pi->kconst = pi->klow = 0;
		if (i < end)
			plan_const(pi, code, plan_op_at(src, i), b->pc + 4 * i, known, val, low);
		if (pi->kind == K_NATIVE) {
			pi->op = PO_NATIVE;
			continue;
		}
		if (rt && i + 1 < count && !env->precise
		    && (load_index(code) >= 0 || is_partial(code)
			|| (env->cu2 && (unsigned)cop2_index(code) < 2))) {
			seen = i + 2;
			pi->early = !(plan_op_at(src, i + 1)->legacy_uses >> rt & 1)
				&& early_ok(env, src, b->pc, b->count, i + 1, &seen, 1);
			pi->seen = seen;
		}
		pi->dep = rt && i + 1 < count && !b->is_target[i + 1]
			&& (i + 2 >= count || !b->is_target[i + 2]);
		if (!env->precise && load_index(code) >= 0)
			pi->op = PO_LOAD;
		else if (!env->precise && is_partial(code))
			pi->op = PO_PARTIAL;
		else if (!env->precise && env->cu2 && cop2_index(code) >= 0)
			pi->op = PO_COP2;
		else if (!env->precise && env->cu2 && is_gte(code))
			pi->op = PO_GTE;
		else if (!env->precise && cop2_mem_index(code) >= 0)
			pi->op = PO_COP2_MEM;
		else if (is_mthilo(code))
			pi->op = PO_MTHILO;
		else if ((n = muldiv_index(code) + 1))
			pi->op = PO_MULDIV;
		else if (!env->precise && store_index(code) >= 0)
			pi->op = PO_STORE;
		else if (!env->precise && store_partial_index(code) >= 0)
			pi->op = PO_STORE_PARTIAL;
		else if (i + 1 < count && branch_target(code, b->pc + 4 * i, &target)
		    && slot_kind_op(env, src[i + 1], plan_op_at(src, i + 1)) != SLOT_NONE)
			pi->op = PO_BRANCH;
		else if (i + 1 < count && !env->precise && code >> 26 == 0
		    && (code & 0x3e) == 0x08
		    && slot_kind_op(env, src[i + 1], plan_op_at(src, i + 1)) != SLOT_NONE)
			pi->op = PO_JUMP_REG;
		else
			pi->op = PO_REQUEST;
		/* The block ends here, after a delay slot. */
		if (end == count && (pi->op == PO_REQUEST || pi->op == PO_JUMP_REG
		    || (pi->op == PO_BRANCH && branch_always(code))))
			end = i + 2;
	}
	if (end < plan_n)
		plan_n = end;
}

/* Jumps back to target in the block. A built slow path may be far from
   it and takes the same size anywhere; t0 is dead there. */
static void jump_back(struct gen *g, const u8 *target)
{
	if (!g->build) {
		emit_back(g, target);
		return;
	}
	li(g, T0, g->env->code_seen + (u32)((uintptr_t)target - g->env->code_host));
	emit(g, JALR(X0, T0, 0));
}

/* The helper call of a slow path: its arguments, the call, the pool
   reloads and the exit that a store asks for, then back to sl->cont. t0
   is dead on entry. g has the registers of the site (piece_state()). */
static void slow_call(struct gen *g, const struct slow *sl)
{
	u8 *br, *hit = NULL;
	unsigned nhp, hpk[POOL];

	assert(sl->regs);
	rv32rec_dyn = sl->st.ddyn;
	/* stall_add takes its cycles in t1; ra is set by the call */
	if (sl->st.busy)
		emit(g, ADDI(RA, T1, 0));
	busy_store_site(g, &sl->st, 0);
	if (sl->st.busy)
		emit(g, ADDI(T1, RA, 0));
	if (sl->addr_known)
		li(g, A1, sl->addr);
	if (sl->value != A2 && sl->call != RV32_CALL_LWC2 && sl->call != RV32_CALL_SWC2)
		emit(g, ADDI(A2, sl->value, 0));
	if (sl->spad) {
		/* Returns here at a hit, after this jump otherwise */
		if (sl->call == RV32_CALL_LOAD)
			call_count(g, RV32_CALL_SPAD_LOAD, sl->st.pending + 1);
		call_to(g, sl->call == RV32_CALL_LOAD ? RV32_CALL_SPAD_LOAD
			: RV32_CALL_SPAD_STORE, sl->spad);
		/* 4 bytes: a miss returns past it */
		br = g->p;
		emit32(g, JAL(X0, 0));
		if (!g->build && !sl->ld)
			patch(br, sl->cont);
		else
			hit = br;
	}
	/* A C helper: psxRegs keeps the dirty registers (after the scratchpad
	   hit's return jump, before the call) */
	if (rv32_contract[sl->call].clobber & POOL_REGS)
		flush_main(g);
	/* T1 pointers live here: saved in FRAME_SLA (dense order). The pool
	   tags decide; env->t1 may have changed since the block was built. */
	nhp = 0;
	for (unsigned k = 0; k < POOL; k++)
		if (sl->st.cached[k] >= 32 && rv32_contract[sl->call].clobber & POOL_REGS)
			hpk[nhp++] = k;
	assert(nhp <= HP_MAX);
#ifdef RV32REC_T1_TEST
	if (nhp > rv32rec_t1_saved)
		rv32rec_t1_saved = nhp;
#endif
	for (unsigned j = 0; j < nhp; j++)
		emit(g, SW(pool[hpk[j]], SP, FRAME_SLA + 4 * j));
	if (sl->call == RV32_CALL_STORE || sl->call == RV32_CALL_PARTIAL)
		emit(g, ADDI(C2, A2, 0));
	else if (sl->call == RV32_CALL_LWC2 || sl->call == RV32_CALL_SWC2)
		emit(g, ADDI(C2, X0, sl->value));
	call_count(g, sl->call, sl->st.pending + 1);
	call_to(g, sl->call, sl->fn);
	/* The code after the access uses the registers cached there. */
	for (unsigned k = 0; k < POOL; k++) {
		int t = sl->st.cached[k];

		if (t >= 0 && t < 32 && rv32_contract[sl->call].clobber & POOL_REGS)
			emit(g, LW(pool[k], S0, GPR(t)));
	}
	for (unsigned j = 0; j < nhp; j++)
		emit(g, LW(pool[hpk[j]], SP, FRAME_SLA + 4 * j));
	if (sl->exit) {
		assert(rv32_contract[sl->call].result == RV32_RES_EXIT);
		br = g->p;
		emit(g, BEQ(A0, X0, 0));
		flush_cycles(g, sl->st.pending + 1);
		/* After the store, the next step applies the pending
		   load. */
		if (sl->st.dload) {
			struct pend p = { sl->st.dload, sl->st.dword };

			pend_publish(g, &p, 0);
		}
		exit_pc(g, sl->next, RET(DIRTY, 0), 0);
		leave_ready(sl->st.dload);
		patch(br, g->p);
	}
	/* A hit in a built path, or of a load with its own register, goes
	   through the jump back; the value moves to that register first */
	if (hit)
		patch(hit, g->p);
	if (sl->ld)
		emit(g, ADDI(sl->ld, A0, 0));
	jump_back(g, sl->cont);
}

/* Stub descriptor bytes, after the stub:
   0: call | helper << 4
   1: scratchpad routine + 1 | all tags << 6 | next << 7
   2: value | exit << 5 | addr_known << 6 | dword << 7
   3: dload | ddyn << 5 | busy << 6 | 4-byte pc << 7
   4: pending
   with busy, the pending GTE busy cycle: busy_n, busy_lat | busy_chk << 7;
   then the dirty pool registers (a bit each), cont as a signed halfword
   offset from the stub entry, pc ((pc - 0x80000000) >> 2 in 3 bytes for
   aligned KSEG0 RAM), the pool tags, addr with addr_known, next with the
   next bit (else next = pc + 4); a zero byte to an even length.
   Pool tags + 1 in 6 bits each from bit 0: all 8 slots, or a byte with a
   bit per slot in use and the tags of those slots. */
#define DESC_BUSY	5
#define DESC_MAX	28
#define DESC_RAM_END	0x200000u

/* Writes the descriptor of sl to d; returns its length */
static unsigned desc_encode(u8 *d, const struct slow *sl, int fk, int sk, ptrdiff_t back)
{
	const struct rv32_site *st = &sl->st;
	u32 pc = st->pc, ram = pc - 0x80000000u, acc = 0;
	int pc3 = ram < DESC_RAM_END && !(pc & 3), next = sl->exit && sl->next != pc + 4;
	unsigned nd = 5, used = 0, bits = 0, all;

	for (unsigned k = 0; k < POOL; k++) {
		assert(st->cached[k] >= -1 && st->cached[k] < 63);
		used |= (st->cached[k] >= 0) << k;
	}
	all = __builtin_popcount(used) > 5;
	d[0] = sl->call | fk << 4;
	d[1] = (sk + 1) | all << 6 | next << 7;
	/* A load has no value register: the field holds its own register;
	   LWC2 and SWC2 hold rt */
	d[2] = (sl->call == RV32_CALL_LOAD ? sl->ld : sl->value) | sl->exit << 5
		| sl->addr_known << 6 | st->dword << 7;
	d[3] = st->dload | st->ddyn << 5 | st->busy << 6 | !pc3 << 7;
	d[4] = st->pending;
	if (st->busy) {
		assert(st->busy_lat < 128);
		d[nd++] = st->busy_n;
		d[nd++] = st->busy_lat | st->busy_chk << 7;
	}
	d[nd++] = st->dirty;
	d[nd++] = back;
	d[nd++] = back >> 8;
	if (pc3) {
		ram >>= 2;
		d[nd++] = ram;
		d[nd++] = ram >> 8;
		d[nd++] = ram >> 16;
	} else {
		memcpy(d + nd, &pc, 4);
		nd += 4;
	}
	if (!all)
		d[nd++] = used;
	for (unsigned k = 0; k < POOL; k++) {
		if (!all && !(used >> k & 1))
			continue;
		acc |= (u32)(st->cached[k] + 1) << bits;
		bits += 6;
		if (bits >= 8) {
			d[nd++] = acc;
			acc >>= 8;
			bits -= 8;
		}
	}
	if (bits)
		d[nd++] = acc;
	if (sl->addr_known) {
		memcpy(d + nd, &sl->addr, 4);
		nd += 4;
	}
	if (next) {
		memcpy(d + nd, &sl->next, 4);
		nd += 4;
	}
	if (nd & 1)
		d[nd++] = 0;
	assert(nd <= DESC_MAX);
	return nd;
}

/* Writes the descriptor of sl at g->p when it fits, else marks the
   emission */
static void desc_emit(struct gen *g, const struct slow *sl, int fk, int sk, ptrdiff_t back)
{
	u8 desc[DESC_MAX];
	unsigned nd = desc_encode(desc, sl, fk, sk, back);

	if (emit_room(g, nd))
		memcpy(g->p, desc, nd);
	g->p += nd;
}

/* Reads the descriptor after stub into sl (helper and scratchpad
   indexes in *fk, *sk); returns its length */
static unsigned desc_decode(const void *stub, struct slow *sl, unsigned *fk, unsigned *sk)
{
	const u8 *d = (const u8 *)stub + RV32REC_STUB_BYTES;
	struct rv32_site *st = &sl->st;
	unsigned nd = 5, used, bits = 0;
	u32 acc = 0;

	sl->call = d[0] & 15;
	*fk = d[0] >> 4;
	*sk = d[1] & 15;
	sl->value = d[2] & 31;
	sl->exit = d[2] >> 5 & 1;
	sl->addr_known = d[2] >> 6 & 1;
	st->dword = d[2] >> 7;
	st->dload = d[3] & 31;
	st->ddyn = d[3] >> 5 & 1;
	st->busy = d[3] >> 6 & 1;
	st->pending = d[4];
	if (st->busy) {
		st->busy_n = d[nd];
		st->busy_lat = d[nd + 1] & 127;
		st->busy_chk = d[nd + 1] >> 7;
		nd += 2;
	}
	st->dirty = d[nd++];
	sl->cont = (u8 *)stub + 2 * (s16)(d[nd] | d[nd + 1] << 8);
	nd += 2;
	if (d[3] >> 7) {
		memcpy(&st->pc, d + nd, 4);
		nd += 4;
	} else {
		st->pc = 0x80000000u + ((u32)(d[nd] | d[nd + 1] << 8 | d[nd + 2] << 16) << 2);
		nd += 3;
	}
	used = d[1] >> 6 & 1 ? 0xff : d[nd++];
	for (unsigned k = 0; k < POOL; k++) {
		st->cached[k] = -1;
		if (!(used >> k & 1))
			continue;
		if (bits < 6) {
			acc |= (u32)d[nd++] << bits;
			bits += 8;
		}
		st->cached[k] = (s8)((acc & 63) - 1);
		acc >>= 6;
		bits -= 6;
	}
	if (sl->addr_known) {
		memcpy(&sl->addr, d + nd, 4);
		nd += 4;
	}
	if (sl->exit) {
		if (d[1] >> 7) {
			memcpy(&sl->next, d + nd, 4);
			nd += 4;
		} else
			sl->next = st->pc + 4;
	}
	return nd + (nd & 1);
}

/* The index of fn in table t of n entries, or -1 */
static int env_index(const uintptr_t *t, unsigned n, uintptr_t fn)
{
	for (unsigned k = 0; k < n; k++)
		if (t[k] == fn)
			return k;
	return -1;
}

/* The env table of a slow path's helper (and its scratchpad routines) */
static const uintptr_t *slow_table(const struct rv32rec_env *env, int call,
	unsigned *n, const uintptr_t **spad, unsigned *nspad)
{
	*spad = NULL;
	*nspad = 0;
	switch (call) {
	case RV32_CALL_LOAD:
		*n = 5;
		*spad = env->spad_load;
		*nspad = 5;
		return env->load;
	case RV32_CALL_STORE:
		*n = 3;
		*spad = env->spad_store;
		*nspad = 3;
		return env->store;
	case RV32_CALL_PARTIAL:
		*n = 2;
		return env->store_partial;
	case RV32_CALL_LWC2:
	case RV32_CALL_SWC2:
		*n = 2;
		return env->cop2_mem;
	}
	return NULL;
}

/* With env->lazy, writes the helper call of sl as a stub: a link slot
   that calls slow_build in this region's routine copy, then the
   descriptor. Returns 0 when the call is written in full instead. */
static inline __attribute__((always_inline)) int slow_stub(struct gen *g, struct slow *sl)
{
	const struct rv32rec_env *e = g->env;
	const uintptr_t *t, *spad;
	unsigned n, nspad;
	int fk, sk = -1;
	u8 *entry;
	u32 at, to;
	ptrdiff_t back;

	/* Full code in step blocks (the runtime load stays in the slots) and
	   in delay slots: the dispatcher can run a stub's access instead,
	   from its pc. */
	if (!e->lazy || !e->copy || !e->slow_build || sl->st.pending > 255
	    || g->step || sl->st.ddyn || sl->st.bd || sl->st.busy_n > 255)
		return 0;
	t = slow_table(e, sl->call, &n, &spad, &nspad);
	if (!t || (fk = env_index(t, n, sl->fn)) < 0)
		return 0;
	if (sl->spad && (sk = env_index(spad, nspad, sl->spad)) < 0)
		return 0;
	entry = g->p + ((uintptr_t)g->p & 2);
	at = e->code_seen + (u32)((uintptr_t)entry - e->code_host);
	to = e->copy + (e->slow_build - e->shared);
	back = (sl->cont - entry) / 2;
	if ((s32)(to - at) < -(1 << 20) || (s32)(to - at) >= 1 << 20
	    || back < -32768 || back > 32767)
		return 0;
	if (entry != g->p)
		emit16(g, C_NOP);
	for (unsigned k = 0; k < SLOW_SITES; k++)
		if (sl->site[k])
			patch(sl->site[k], entry);
	site_note(RV32_SITE_SLOW, &sl->st);
	rv32rec_dyn = sl->st.ddyn;
	if (sl->exit) {
		/* The notes of the exit slow_call() writes */
		leave_note(RV32_PC_CONST, sl->next, 0, RV32_FX_HOST, 0, RET(DIRTY, 0), 0);
		leave_ready(sl->st.dload);
	}
	emit32(g, JAL(T0, to - at));
	emit32(g, NOP);
	desc_emit(g, sl, fk, sk, back);
	return 1;
}

/* Set by translate_both() for the passes after the first */
static int plan_kept;

/* Words i and i + 1 of b are LWL rt, k + 3(base) and LWR rt, k(base) in
   either order, rt not base: together they load the word at base + k,
   whatever rt held. Returns the LWR word, or 0 when the pair may not be
   fused: i + 1 is a join, a load to base is pending (the second word sees
   it), runtime or step blocks, no T1 (its failure exit rebuilds the block
   without the pair), or the pair failed. Called before word i's step. */
static u32 pair_at(const struct gen *g, const struct block *b, unsigned i)
{
	u32 c0 = b->src[i], c1 = b->src[i + 1], rt = c0 >> 16 & 31;
	u32 l = c0 >> 26 == 0x22 ? c0 : c1, r = c0 >> 26 == 0x22 ? c1 : c0;

	if (!g->t1 || g->dyn || g->step || plan[i + 1].target
	    || !is_partial(c1) || c0 >> 26 == c1 >> 26)
		return 0;
	if (!rt || (c1 >> 16 & 31) != rt || (c0 >> 21 & 31) == rt
	    || (c1 >> 21 & 31) != (c0 >> 21 & 31) || (s16)l != (s16)r + 3
	    || g->delayed.reg == (c0 >> 21 & 31))
		return 0;
	if (t1_failed(g->env, g->bpc, g->bpc + 4 * i)
	    || t1_failed(g->env, g->bpc, RV32REC_T1_ALL))
		return 0;
	return r;
}

static size_t translate(void *out, size_t room,
	const struct rv32rec_env *env, u32 pc,
	const u32 *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits, int *first, int step)
{
	static EXT_RAM_BSS_ATTR struct block b;
	u8 *end = (u8 *)out + room;
	static EXT_RAM_BSS_ATTR struct trap traps[TRAPS_MAX];
	static EXT_RAM_BSS_ATTR struct slow slows[SLOWS_MAX];
	static EXT_RAM_BSS_ATTR struct due dues[DUES_MAX];
	struct gen g = { .p = out, .base = out, .env = env, .exits = exits,
		.trap = traps, .slow = slows, .due = dues, .end = (u8 *)out + room,
		.rvc = env->rvc, .relax = !tail_far };
	unsigned i = 0, pending = 0, n, f, keep, ne;
	int resident;
	enum kind k;
	struct rv32_site st;
	int to, dep, early, ret;
	u32 target, rt, lwr;
	u8 *br;

	sp_push = 0;
	if (count > RV32REC_BLOCK_INSNS)
		count = RV32REC_BLOCK_INSNS;
	if (!step && !env->precise) {
		unsigned cut = count;
		u32 branch;

		/* Start a fresh block where the bounded input ends without the
		   next instruction needed by a load or a delay slot. */
		while (cut) {
			u32 code = src[cut - 1];

			if (cut > 1 && slot_kind(env, code) != SLOT_NONE
			    && (branch_target(src[cut - 2], pc + 4 * (cut - 2), &branch)
				|| (src[cut - 2] >> 26 == 0 && (src[cut - 2] & 0x3e) == 0x08)))
				break;
			if (load_index(code) < 0 && !is_partial(code)
			    && !(env->cu2 && (unsigned)cop2_index(code) < 2)
			    && !branch_target(code, pc + 4 * (cut - 1), &branch)
			    && !(code >> 26 == 0 && (code & 0x3e) == 0x08))
				break;
			cut--;
		}
		if (cut)
			count = cut;
	}
	patch_failed = 0;
	emit_over = 0;
	emit_unit = 0;
	rv32rec_ff_lo = rv32rec_ff_hi = 0;
	b.src = src;
	b.pc = pc;
	b.count = count;
	b.nfix = 0;
	for (i = 0; i < count; i++) {
		b.label[i] = NULL;
		jk_n[i] = jk_need[i] = jk_back[i] = 0;
		pj_n[i] = pj_need[i] = pj_back[i] = 0;
	}
	for (i = 0; i < count; i++)
		if (branch_target(src[i], pc + 4 * i, &target)
		    && (to = block_index(&b, target)) >= 0) {
			if ((unsigned)to > i + 1)
				pj_need[to]++;
			else
				pj_back[to] = 1;
		}
	lab_again = 0;
	memset(lab_has, 0, count);
	/* Another emission pass of the same block keeps the plan; the plan
	   tests rebuild it with their facts. */
#ifndef RV32REC_TEST
	if (!plan_kept)
#endif
	{
		memset(b.is_target, 0, count);
		memset(lab_back, 0, count);
		for (i = 0; i < count; i++)
			if (branch_target(src[i], pc + 4 * i, &target)
			    && (to = block_index(&b, target)) >= 0) {
				b.is_target[to] = 1;
				if ((unsigned)to <= i)
					lab_back[to] = 1;
			}
		plan_build(env, &b);
	t1_plan(env, &b);
	sp_predict(env, &b);
	}
	for (i = 0; RV32REC_F3 && jk_any && i < count; i++)
		if (branch_target(src[i], pc + 4 * i, &target)
		    && (to = block_index(&b, target)) >= 0) {
			if ((unsigned)to > i + 1)
				jk_need[to]++;
			else
				jk_back[to] = 1;
		}
#ifdef RV32REC_TEST
	/* Nothing uses the facts yet outside the plan tests (S1). */
	plan_facts(&b, 0);
	/* Each constant address of the plan is one of the facts. */
	for (unsigned k = 0; k < b.count; k++)
		assert(!plan[k].kconst || (plan[k].mem == MC_CONST
			&& plan[k].addr == plan[k].kaddr));
#endif

	i = 0;
	rv32rec_dyn = 0;
	if (step && (!count || room < STEP_BYTES))
		return 0;
	if (step)
		g.end = end = (u8 *)out + STEP_BYTES;
	head(&g, pc);
	cache_reset(&g);
	g.bpc = pc;
	g.t1 = env->t1;
	if (step) {
		/* The instruction's step: apply slot dloadSel, then switch to
		   the other one. */
		g.step = 1;
		dyn_commit(&g);
		emit(&g, LBU(T0, S0, OFF(dloadSel)));
		emit(&g, XORI(T0, T0, 1));
		emit(&g, SB(T0, S0, OFF(dloadSel)));
		g.dyn = rv32rec_dyn = 1;
		/* No branch target is in the block. */
		b.count = 0;
		if (!step_insn(&g, &b, pc, src, count, &i))
			return 0;
		goto done;
	}
	/* The room test last: it marks a block ended by room alone. */
	while (i < count && g.nslow + 4 <= SLOWS_CAP && g.ntrap + 2 <= TRAPS_MAX
	       && g.ndue + 4 <= DUES_MAX
	       && (end - g.p >= RV32REC_INSN_ROOM + EXIT_BYTES * b.nfix
		   + TRAP_BYTES * g.ntrap + SLOW_BYTES * g.nslow + DUE_BYTES * g.ndue
		   + SEL_BYTES * g.nsel || (rv32rec_room_short = 1, 0))) {
		const struct plan_insn *pi = &plan[i];

#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
		if (rv32rec_nf_force_cut && g.nf_need && i == g.nf_need)
			break;
#endif
		emit_unit = i;
		/* Only GTE commands set rv32rec_gte_known: one here, on another
		   way into a join, or in a branch's delay slot */
		if (pi->target || pi->op == PO_GTE || pi->op == PO_BRANCH)
			g.gte_clr = 0;
		if (pi->target) {
			assert(!g.ready.reg && !g.delayed.reg);
			busy_store(&g);
			flush_cycles(&g, pending);
			pending = 0;
			/* The paths that join here store their dirty registers */
			flush_main(&g);
			b.label[i] = g.p;
			/* Other paths join here. F3: the T1 pointers that every
			   way holds in the same slot and the plan uses go on. */
			keep = 0;
			if (RV32REC_F3 && jk_any && !jk_back[i] && jk_need[i] && jk_n[i] == jk_need[i])
				for (unsigned m = 0; m < POOL; m++)
					if (g.hp_mask >> m & 1 && g.cached[m] == jk_tag[i][m]
					    && jk_want[i] >> (g.cached[m] - 31) & 1)
						keep |= 1u << m;
			{
				s8 jc[POOL];
				unsigned jm = 0;

				/* 4b-join: the fall arrival (clean after the flush)
				   and every forward branch arrival hold these */
				if (!pj_back[i] && pj_need[i] && pj_n[i] == pj_need[i] && pj_plain(&b, i))
					for (unsigned m = 0; m < POOL; m++)
						if (!(keep >> m & 1) && g.cached[m] > 0 && g.cached[m] < 32
						    && g.cached[m] == pj_tag[i][m])
							jm |= 1u << m;
#ifdef RV32REC_T1_TEST
				rv32rec_join_kept += __builtin_popcount(jm);
#endif
				memcpy(jc, g.cached, sizeof(jc));
				cache_reset(&g);
				for (unsigned m = 0; m < POOL; m++)
					if (jm >> m & 1)
						g.cached[m] = jc[m];
			}
			for (unsigned m = 0; m < POOL; m++)
				if (keep >> m & 1) {
					g.cached[m] = jk_tag[i][m];
					g.hp_mask |= 1u << m;
				}
#ifdef RV32REC_T1_TEST
			rv32rec_t1_join_kept += __builtin_popcount(keep);
			rv32rec_t1_join_lost += jk_any && jk_want[i] && !keep;
#endif
			{
				struct jstate sg = { g.gte, g.gte_lat, g.gte_pc };
				struct jstate sm = { g.md, g.md_lat, g.md_pc };

				if (lab_has[i]) {
					js_merge(&sg, lab_gte[i].kind, lab_gte[i].lat, lab_gte[i].pc);
					js_merge(&sm, lab_md[i].kind, lab_md[i].lat, lab_md[i].pc);
				}
				if (lab_unknown[i] || (!i && lab_back[i]))
					sg.kind = sm.kind = GS_UNKNOWN;
				lab_gte[i] = sg;
				lab_md[i] = sm;
				g.gte = sg.kind;
				g.gte_lat = sg.lat;
				g.gte_pc = sg.pc;
				g.md = sm.kind;
				g.md_lat = sm.lat;
				g.md_pc = sm.pc;
			}
		}
		g.at.pc = pc + 4 * i;
		g.at.bd = 0;
		/* F3: the guard for the delay slot's base, before the branch.
		   Not with a load pending: the guard's exit keeps only the
		   during phase. Without it the slot access takes its normal
		   path. */
		if (RV32REC_F3 && t1_pre[i] && g.env->t1 && t1_planned && !g.step && !g.dyn
		    && plan_pc == g.bpc && i < plan_n) {
			int r = t1_pre[i] - 1, hh, pp;

			if (g.cur.reg || g.ready.reg || g.delayed.reg || i + 1 >= plan_n) {
				hp_kill(&g, r);
			} else {
				busy_slow_ahead(&g);
				cache_begin(&g);
				if (!t1_guard(&g, i, r, pending + 1, plan[i + 1].klow, &hh, &pp))
					hp_kill(&g, r);
#ifdef RV32REC_T1_TEST
				else
					rv32rec_t1_pre++;
#endif
			}
		}
		k = pi->kind;
		if (pi->op == PO_NATIVE) {
			pend_step(&g);
			site_here(&g, &st, pending, RV32_PH_DURING);
			emit_native(&g, src[i], &st, NULL);
			/* Only a pending load needs the written register. */
			pend_done(&g, g.cur.reg ? native_dest(src[i]) : 0);
			i++;
			pending++;
			continue;
		}
		rt = src[i] >> 16 & 31;
		if (pi->op == PO_LOAD || pi->op == PO_PARTIAL || pi->op == PO_COP2_MEM
		    || pi->op == PO_STORE || pi->op == PO_STORE_PARTIAL
		    || pi->op == PO_MULDIV)
			busy_slow_ahead(&g);
		/* A load is written at once when the next instruction does not
		   read it and allows it, with room left for that instruction;
		   otherwise it stays pending for that instruction, see struct
		   pend. A pending load needs the next two instructions not to be
		   joins, so labels have no pending load. */
		early = 0;
		/* The check reads the next word of a load. */
		if (pi->seen) {
			see(&g, pi->seen);
			early = pi->early
				&& end - g.p >= 2 * RV32REC_INSN_ROOM + EXIT_BYTES * b.nfix
				+ TRAP_BYTES * g.ntrap + SLOW_BYTES * (g.nslow + 2)
				+ DUE_BYTES * (g.ndue + 4) + SEL_BYTES * (g.nsel + 1);
			if (pi->early)
				br_choice = br_choice * 33 + 1 + early;
			rv32rec_room_short |= pi->early && !early;
		}
		dep = pi->dep && !early;
		if (pi->op == PO_LOAD && i + 1 < count && (!rt || early || dep)) {
			pend_step(&g);
			g.ld_to = dep ? 0 : rt;
			emit_load(&g, src[i], ++pending);
			PLAN_EARLY(i, rt && !dep);
			load_done(&g, rt, dep);
			if (g.seen < i + 2)
				g.seen = i + 2;
			i++;
			continue;
		}
		/* An LWL and LWR pair as one load at its second word, which
		   needs the condition of a load; the first word cancels a load
		   pending to rt, as the interpreter. */
		if (pi->op == PO_PARTIAL && i + 2 < count && (lwr = pair_at(&g, &b, i))) {
			const struct plan_insn *p1 = &plan[i + 1];
			int early1 = 0, dep1;

			if (p1->seen) {
				see(&g, p1->seen);
				early1 = p1->early
					&& end - g.p >= 3 * RV32REC_INSN_ROOM + EXIT_BYTES * b.nfix
					+ TRAP_BYTES * g.ntrap + SLOW_BYTES * (g.nslow + 3)
					+ DUE_BYTES * (g.ndue + 4) + SEL_BYTES * (g.nsel + 1);
				if (p1->early)
					br_choice = br_choice * 33 + 1 + early1;
				rv32rec_room_short |= p1->early && !early1;
			}
			dep1 = p1->dep && !early1;
			if (early1 || dep1) {
				pend_step(&g);
				emit_pair(&g, lwr, ++pending);
				PLAN_EARLY(i, 0);
				pend_done(&g, rt);
				i++;
				emit_unit = i;
				g.at.pc = pc + 4 * i;
				pend_step(&g);
				pending++;
				PLAN_EARLY(i, !dep1);
				load_done(&g, rt, dep1);
				if (g.seen < i + 2)
					g.seen = i + 2;
				i++;
				continue;
			}
		}
		/* LWL and LWR on the same condition */
		if (pi->op == PO_PARTIAL && i + 1 < count && (!rt || early || dep)) {
			pend_step(&g);
			emit_partial(&g, src[i], ++pending);
			PLAN_EARLY(i, rt && !dep);
			load_done(&g, rt, dep);
			if (g.seen < i + 2)
				g.seen = i + 2;
			i++;
			continue;
		}
		/* MFC2 and CFC2 on the same condition; MTC2 and CTC2 */
		if (pi->op == PO_COP2 && ((n = cop2_index(src[i]) + 1) > 2
		    || (i + 1 < count && (!rt || early || dep)))) {
			pend_step(&g);
			if (n <= 2)
				g.ld_to = dep ? 0 : rt;
			emit_cop2(&g, src[i], ++pending);
			if (n <= 2) {
				PLAN_EARLY(i, rt && !dep);
			load_done(&g, rt, dep);
				if (g.seen < i + 2)
					g.seen = i + 2;
			} else
				pend_done(&g, 0);
			i++;
			continue;
		}
		if (pi->op == PO_GTE) {
			unsigned j = !nf_off && env->gte_handler_nf && !g.step
				? flag_dead_until(src, i, count) : 0;
			u32 h_nf = j ? env->gte_handler_nf(src[i]) : 0;

			if (h_nf && j > g.nf_need)
				g.nf_need = j;
			pend_step(&g);
			emit_gte(&g, src[i++], ++pending, h_nf);
			pend_done(&g, 0);
			continue;
		}
		if (pi->op == PO_COP2_MEM) {
			pend_step(&g);
			emit_cop2_mem(&g, src[i], ++pending, 0, pc + 4 * (i + 1));
			pend_done(&g, 0);
			i++;
			continue;
		}
		if (pi->op == PO_MTHILO) {
			pend_step(&g);
			emit_mthilo(&g, src[i++]);
			pend_done(&g, 0);
			pending++;
			continue;
		}
		if (pi->op == PO_MULDIV) {
			n = muldiv_index(src[i]) + 1;
			pend_step(&g);
			emit_muldiv(&g, src[i], ++pending);
			rt = src[i] >> 11 & 31;	/* rd of MFHI and MFLO */
			if (n <= 2 && rt)
				put_new(&g, rt, A0);
			pend_done(&g, n <= 2 ? rt : 0);
			i++;
			continue;
		}
		if (pi->op == PO_STORE) {
			pend_step(&g);
			emit_store(&g, src[i], ++pending, 0, pc + 4 * (i + 1));
			pend_done(&g, 0);
			i++;
			continue;
		}
		if (pi->op == PO_STORE_PARTIAL) {
			pend_step(&g);
			emit_store_partial(&g, src[i], ++pending, 0, pc + 4 * (i + 1));
			pend_done(&g, 0);
			i++;
			continue;
		}
		if (pi->op == PO_BRANCH) {
			busy_store(&g);
			pend_step(&g);
			emit_branch(&g, &b, i, src[i], src[i + 1], pending);
			cache_reset(&g);
			/* The way on keeps its registers */
			pool_restore(&g, &fall_ps);
			pending = 0;
			i += 2;
			if (branch_always(src[i - 2]))
				goto done;
			continue;
		}
		if (pi->op == PO_JUMP_REG) {
			busy_store(&g);
			pend_step(&g);
			emit_jump_reg(&g, &b, i, src[i], src[i + 1], pending);
			i += 2;
			goto done;
		}
		/* A boundary or join may prevent keeping a load in this block.
		   Execute it here and leave its value pending for a native step. */
		if (pi->op == PO_LOAD || pi->op == PO_PARTIAL
		    || (pi->op == PO_COP2 && (unsigned)cop2_index(src[i]) < 2)) {
			pend_step(&g);
			g.ld_to = 0;
			if (pi->op == PO_LOAD)
				emit_load(&g, src[i], ++pending);
			else if (pi->op == PO_PARTIAL)
				emit_partial(&g, src[i], ++pending);
			else
				emit_cop2(&g, src[i], ++pending);
			PLAN_EARLY(i, 0);
			load_done(&g, rt, rt != 0);
			i++;
			break;
		}

		/* The dispatcher runs the instruction in the interpreter with
		   its own load step, and continues at the pc that it leaves;
		   a load still pending then goes to the next step. */
		busy_store(&g);
		site_here(&g, &st, pending, RV32_PH_BEFORE);
		site_note(RV32_SITE_EXEC, &st);
		flush_cycles(&g, pending);
		pending = 0;
		ret = request(env, src[i], k);
		resident = ret == RET(SYSCALL, 0) && src[i] == 0x0000000c
			&& env->resident && env->hle && !g.ready.reg && !g.delayed.reg;
		/* The block is only this exit: no load is pending at the start.
		   A resident SYSCALL needs the block entered. */
		if (first && !i)
			*first = resident ? 0 : ret;
		if (resident)
			emit_resident(&g, pc + 4 * i);
		leave_pending(&g, pc + 4 * i, ret);
		/* The exit depends on the word at pc, and on its delay slot
		   for a branch or jump. */
		n = i + 1;
		if (i + 1 < count && (branch_target(src[i], pc + 4 * i, &target)
		    || (src[i] >> 26 == 0 && (src[i] & 0x3e) == 0x08)))
			n = i + 2;
		if (g.seen < n)
			g.seen = n;
		/* A resident SYSCALL is translated. */
		i += resident;
		goto done;
	}

	/* A block cut by its size continues without a branch test, through
	   the dispatcher when loads are pending. */
	busy_store(&g);
	flush_cycles(&g, pending);
	if (g.ready.reg || g.delayed.reg)
		leave_pending(&g, pc + 4 * i, RET(CUT, 0));
	else
		exit_slot(&g, pc + 4 * i, 0);
done:
	/* A flagless command's FLAG writer was not emitted. */
	if (g.nf_need && i <= g.nf_need) {
		nf_cut = 1;
		return 0;
	}
	/* Targets without code, such as delay slots, exit to the dispatcher.
	   Their branches stored the dirty registers. */
	piece_clean(&g);
	for (f = 0; f < b.nfix; f++) {
		if (b.label[b.fix[f].to]) {
			b.fix[f].dest = b.label[b.fix[f].to];
			patch(b.fix[f].site, b.fix[f].dest);
			continue;
		}
		b.fix[f].dest = g.p;
		patch(b.fix[f].site, g.p);
		/* Every fix site follows a passed due check (exit_if_due(),
		   slot_load_next() or a fused compare). */
		exit_checked = 1;
		ne = g.nexits;
		exit_slot(&g, pc + 4 * b.fix[f].to, 1);
		exit_checked = 0;
		/* The branch itself must jump to the slot. */
		if (g.nexits > ne && g.exits[ne].slot == (u32)(b.fix[f].dest - g.base)
#ifdef RV32REC_T1_TEST
		    && env->near
#endif
		    && b.fix[f].site + 4 <= g.end && b_dest(b.fix[f].site) == b.fix[f].dest
		    && b.fix[f].dest - b.fix[f].site < 0x10000)
			g.exits[ne].branch = b.fix[f].dest - b.fix[f].site;
	}
	for (f = 0; f < g.ntrap; f++) {
		struct trap *tr = &g.trap[f];

		patch(tr->site, g.p);
		site_note(RV32_SITE_TRAP, &tr->fault);
		/* The registers before the fault */
		piece_state(&g, &tr->fault);
		flush_main(&g);
		/* dloadFlush() commits the load pending at the fault. */
		if (tr->dyn)
			dyn_commit(&g);
		rv32rec_dyn = 0;
		if (tr->fault.dload) {
			struct pend p = { tr->fault.dload, tr->fault.dword };

			pend_commit(&g, &p);
		}
		busy_store_site(&g, &tr->fault, 1);
		/* The faulting instruction's cycles count. */
		flush_cycles(&g, tr->fault.pending + 1);
		li(&g, T0, tr->word);
		emit(&g, SW(T0, S0, OFF(code)));
		if (tr->fault.bd)
			trap_branch(&g, &tr->br);
		exit_pc(&g, tr->fault.pc, tr->fault.bd ? RET(OVBD, 0) : RET(OV, 0), 0);
		/* Due exits follow, after flushed branches */
		piece_clean(&g);
	}
	for (f = 0; f < g.ndue; f++)
		if (g.due[f].sel)
			sel_island(&g, &g.due[f], b.fix[g.due[f].fix].dest);
		else
			due_island(&g, g.due[f].site, g.due[f].target, g.due[f].back);
	for (f = 0; f < g.nslow; f++) {
		struct slow *sl = &g.slow[f];

		piece_state(&g, &sl->st);
		if (sl->guard) {
			u8 *fs[3] = { NULL, NULL, NULL }, *gfs = NULL;

			patch(sl->site[0], g.p);
			if (sl->ar)
				emit(&g, ADDI(T0, sl->ar, 0));
			else if (sl->img)
				emit(&g, ADDI(T0, sl->t1_v, sl->t1_lo));
#ifdef RV32REC_T1_TEST
			/* Test hook: a predicted image's guard missed (the tests
			   count reads of psxRegs.GPR.r[0]) */
			if (sl->img)
				emit(&g, LW(T1, S0, GPR(0)));
#endif
			if (sl->pair)
				goto guard_exit;
			if (sl->t1_span <= 0x400) {
				/* The scratchpad, KUSEG first (1f800000-1f8003ff):
				   hp = psxH + (v + lo) % 0x400 - lo. It has no page
				   tags. */
				emit(&g, SRLI(T1, T0, 10));
				br = g.p;
				emit(&g, BNE(T1, P1, 0));
				emit(&g, ANDI(T2, T0, 0x3ff));
				li(&g, T1, 0x400 - sl->t1_span);
				fs[2] = g.p;
				emit(&g, BLTU(T1, T2, 0));
				li(&g, T1, (u32)env->hw - (u32)(s32)sl->t1_lo);
				emit(&g, ADD(sl->t1_hp, T2, T1));
				emit_back(&g, sl->t1_cont);
				patch(br, g.p);
				/* KSEG0 or KSEG1: hp = psxH + (v + lo - 0x1f800000
				   in the segment) - lo */
				emit(&g, SRLI(T1, T0, 29));
				emit(&g, ADDI(T2, T1, -4));
				emit(&g, SLTIU(T2, T2, 2));
				br = g.p;
				emit(&g, BEQ(T2, X0, 0));
				emit(&g, SLLI(T2, T0, 3));
				emit(&g, SRLI(T2, T2, 3));
				li(&g, T1, 0x1f800000);
				emit(&g, SUB(T2, T2, T1));
				li(&g, T1, 0x400 - sl->t1_span);
				fs[0] = g.p;
				emit(&g, BLTU(T1, T2, 0));
				li(&g, T1, (u32)env->hw - (u32)(s32)sl->t1_lo);
				emit(&g, ADD(sl->t1_hp, T2, T1));
				emit_back(&g, sl->t1_cont);
				patch(br, g.p);
				patch(fs[0], g.p);
				fs[0] = NULL;
			}
			if (sl->img) {
				/* A predicted image missed: the shared img_find
				   routine finds the RAM image of v + lo .. v + hi - 1
				   (t2 = ram - its start) and returns past the jump to
				   the exit; the page tag test follows at cont */
				u32 at, to = env->copy + (u32)(env->img_find - env->shared);

				/* KSEG0 RAM first, as the other guards' inline form */
				li(&g, T1, 0x80200001u - sl->t1_span);
				br = g.p;
				emit(&g, BGE(T0, T1, 0));
				li(&g, T2, (u32)env->ram - 0x80000000u);
				emit(&g, ADD(sl->t1_hp, sl->t1_v, T2));
				emit_back(&g, sl->cont);
				patch(br, g.p);
				li(&g, T1, 0x200000 - sl->t1_span);
				at = env->code_seen + (u32)((uintptr_t)g.p - env->code_host);
				if (!g.build && env->copy && (s32)(to - at) >= -(1 << 20)
				    && (s32)(to - at) < (1 << 20))
					emit(&g, JAL(RA, to - at));
				else {
					li(&g, RA, env->img_find);
					emit(&g, JALR(RA, RA, 0));
				}
				gfs = g.p;
				emit32(&g, JAL(X0, 0));
				emit(&g, ADD(sl->t1_hp, sl->t1_v, T2));
				emit_back(&g, sl->cont);
				goto guard_exit;
			}
			/* KUSEG RAM: v + lo <= 0x200000 - span; the page tag
			   test follows at cont */
			li(&g, T1, 0x200000 - sl->t1_span);
			fs[1] = g.p;
			emit(&g, BLTU(T1, T0, 0));
			li(&g, T2, (u32)env->ram);
			emit(&g, ADD(sl->t1_hp, sl->t1_v, T2));
			emit_back(&g, sl->cont);
			if (sl->sp_first) {
				/* KSEG0 RAM, as the other guards' inline form */
				patch(fs[1], g.p);
				li(&g, T1, 0x80200001u - sl->t1_span);
				fs[1] = g.p;
				emit(&g, BGE(T0, T1, 0));
				li(&g, T2, (u32)env->ram - 0x80000000u);
				emit(&g, ADD(sl->t1_hp, sl->t1_v, T2));
				emit_back(&g, sl->cont);
			}
guard_exit:
			/* Before the access, as a stub without a path: the
			   dispatcher runs it and builds the block without this
			   guard. */
			for (unsigned k = 0; k < 3; k++)
				if (fs[k])
					patch(fs[k], g.p);
			if (gfs)
				patch(gfs, g.p);
			for (unsigned k = 1; k < SLOW_SITES; k++)
				if (sl->site[k])
					patch(sl->site[k], g.p);
			busy_store_site(&g, &sl->st, 1);
			flush_cycles(&g, sl->st.pending);
			if (sl->st.dload) {
				struct pend p = { sl->st.dload, sl->st.dword };

				pend_publish(&g, &p, 1);
			}
			if (env->guard_fail) {
				/* The rest in the shared guard_fail routine */
				leave_note(RV32_PC_CONST, sl->st.pc, 0, RV32_FX_HOST,
					sl->st.dload, RET(GUARD, 0), 0);
				flush_side(&g);
				li(&g, T0, sl->st.pc);
				if (fits12((s32)(pc - sl->st.pc)))
					emit(&g, ADDI(T1, T0, (s32)(pc - sl->st.pc)));
				else
					li(&g, T1, pc);
				shared_jump(&g, env->guard_fail);
				continue;
			}
			li(&g, T1, env->t1_fail);
			li(&g, T0, pc);
			emit(&g, SW(T0, T1, 0));
			li(&g, T0, sl->st.pc);
			emit(&g, SW(T0, T1, 4));
			exit_pc(&g, sl->st.pc, RET(GUARD, 0), sl->st.dload);
			continue;
		}
		if (sl->lut && sl->call == RV32_CALL_PARTIAL) {
			/* SWL or SWR to the KUSEG scratchpad (1f800000-1f8003ff):
			   back to the access's end, or on to the slow path */
			s32 hw_lo = (s32)((u32)env->hw << 20) >> 20;

			patch(sl->lut, g.p);
			emit(&g, SRLI(T0, A1, 10));
			sl->site[0] = g.p;
			emit(&g, BNE(T0, P1, 0));
			emit(&g, ANDI(T0, A1, 0x3fc));
			emit(&g, LUI(T1, (u32)env->hw - (u32)hw_lo));
			emit(&g, ADD(T0, T0, T1));
			partial_merge(&g, sl->lut_k, sl->value, hw_lo);
			if (!sl->exit)
				emit(&g, ADDI(A0, X0, 0));
			emit_back(&g, sl->cont);
		} else if (sl->lut && sl->call == RV32_CALL_STORE) {
			/* A store's KUSEG scratchpad (1f800000-1f8003ff, low bits
			   masked as psxmem.c does): back to the access's end, or on
			   to the slow path below */
			s32 hw_lo = (s32)((u32)env->hw << 20) >> 20;
			int k = sl->lut_k;

			patch(sl->lut, g.p);
			emit(&g, SRLI(T0, A1, 10));
			sl->site[0] = g.p;
			emit(&g, BNE(T0, P1, 0));
			emit(&g, ANDI(T0, A1, 0x400 - (1 << k)));
			emit(&g, LUI(T1, (u32)env->hw - (u32)hw_lo));
			emit(&g, ADD(T0, T0, T1));
			store_at(&g, k, sl->value, T0, hw_lo);
			/* In a delay slot: no exit */
			if (!sl->exit)
				emit(&g, ADDI(A0, X0, 0));
			emit_back(&g, sl->cont);
		} else if (sl->lut) {
			/* A load's scratchpad (KUSEG, 1f800000-1f8003ff) and LUT
			   paths: back to the access's end, or on to the slow path
			   below */
			s32 hw_lo = (s32)((u32)env->hw << 20) >> 20;

			patch(sl->lut, g.p);
			g.ld_host = sl->ld;
			emit(&g, SRLI(T0, sl->ar ? sl->ar : A1, 10));
			br = g.p;
			emit(&g, BNE(T0, P1, 0));
			emit(&g, ANDI(T0, sl->ar ? sl->ar : A1, 0x3ff));
			emit(&g, LUI(T1, (u32)env->hw - (u32)hw_lo));
			emit(&g, ADD(T0, T0, T1));
			load_at(&g, sl->lut_k, hw_lo);
			emit_back(&g, sl->cont);
			patch(br, g.p);
			/* Every way on to the slow path is below. */
			if (sl->ar && !sl->site[0]) {
				emit(&g, ADDI(A1, sl->ar, 0));
				sl->ar = 0;
			}
			lut_addr(&g, sl, 0, 0);
			load_at(&g, sl->lut_k, 0);
			emit_back(&g, sl->cont);
		}
		if (sl->ar) {
			/* The move ends 4-byte aligned for a stub entry; the
			   padding before it does not run. */
			if (((uintptr_t)g.p + (g.rvc ? 2 : 4)) & 2)
				emit16(&g, C_NOP);
			for (unsigned k = 0; k < SLOW_SITES; k++)
				if (sl->site[k]) {
					patch(sl->site[k], g.p);
					sl->site[k] = NULL;
				}
			emit(&g, ADDI(A1, sl->ar, 0));
		}
		if (slow_stub(&g, sl))
			continue;
		for (unsigned k = 0; k < SLOW_SITES; k++)
			if (sl->site[k])
				patch(sl->site[k], g.p);
		site_note(RV32_SITE_SLOW, &sl->st);
		slow_call(&g, sl);
	}
#ifdef RV32REC_TEST
	for (f = 0; !step && !patch_failed && !emit_over && f < i && f < count; f++)
		if (plan[f].width)
			rv32rec_plan_access[plan[f].mem][plan[f].width][plan[f].store]++;
#endif
#ifdef RV32REC_TEST
	/* The emitted prefix with its final load-delay choices */
	if (!step && !emit_over)
		plan_facts(&b, 1);
#endif
	br_choice = br_choice * 33 + i;
	*words = i;
	*covered = i > g.seen ? i : g.seen;
	*nexits = g.nexits;
	return patch_failed || emit_over ? 0 : g.p - (u8 *)out;
}

/* HLE BIOS RAM layout and cycle charges of the SYSCALL a0 = 1/2 path
   (psxbios.c): psxBiosException 2 * 46, one chain entry 2 * 14, the
   callback 2 * 30 and ReturnFromException 2 * 53. */
enum {
	B_EXCB = 0x100, B_PCB = 0x108, B_EXC_SP = 0x6cf0, B_EEXIT_PTR = 0x75d0,
	B_ENTRY = 0x6da8, B_CALLBACK = 0x1a00,
	B_TCB_SIZE = 192, B_SAVE_CYCLES = 120, B_RETURN_CYCLES = 166,
};

/* The resident routine: rejects jump to one label. */
struct rej {
	u8 *site[160];
	unsigned n;
};

static void rej_add(struct rej *rj, u8 *site)
{
	assert(rj->n < sizeof(rj->site) / sizeof(rj->site[0]));
	rj->site[rj->n++] = site;
}

/* Branches to the reject label; returns nothing to patch here. */
static void rej_branch(struct gen *g, struct rej *rj, u32 insn)
{
	rej_add(rj, g->p);
	emit(g, insn);
}

/* Loads the word at RAM offset off (a2 = RAM) into rd; uses t2. */
static void ram_lw(struct gen *g, int rd, u32 off)
{
	if (fits12(off))
		emit(g, LW(rd, A2, off));
	else {
		li(g, T2, off);
		emit(g, ADD(T2, A2, T2));
		emit(g, LW(rd, T2, 0));
	}
}

/* Rejects unless the word at RAM offset off is v. Uses t0-t2. */
static void ram_is(struct gen *g, struct rej *rj, u32 off, u32 v)
{
	ram_lw(g, T0, off);
	li(g, T1, v);
	rej_branch(g, rj, BNE(T0, T1, 0));
}

/* Sets o to the RAM offset of guest address v for n bytes, or rejects:
   aligned, RAM in segments 0, 4 or 5, the bytes inside the first 2 MiB.
   Uses t0. */
static void ram_range(struct gen *g, struct rej *rj, int o, int v, u32 n)
{
	emit(g, ANDI(T0, v, 3));
	rej_branch(g, rj, BNE(T0, X0, 0));
	li(g, T0, 0x5f800000);
	emit(g, AND(T0, v, T0));
	rej_branch(g, rj, BNE(T0, X0, 0));
	li(g, T0, 0x1fffff);
	emit(g, AND(o, v, T0));
	li(g, T0, 0x200000 - n);
	rej_branch(g, rj, BLTU(T0, o, 0));
}

/* Rejects when the TCB (offset in t3) meets [b, b + m); b is a register
   (breg) or the constant bc. Uses t0 and t1. */
static void tcb_apart(struct gen *g, struct rej *rj, int breg, u32 bc, u32 m)
{
	u8 *skip;

	if (breg)
		emit(g, ADDI(T0, breg, m));
	else
		li(g, T0, bc + m);
	skip = g->p;
	emit(g, BGEU(T3, T0, 0));
	emit(g, ADDI(T1, T3, B_TCB_SIZE));
	if (!breg) {
		li(g, T0, bc);
		breg = T0;
	}
	rej_branch(g, rj, BLTU(breg, T1, 0));
	patch(skip, g->p);
}

/* Rejects unless the u8 field at off of psxRegs is 0. */
static void regs_zero8(struct gen *g, struct rej *rj, int off)
{
	emit(g, LBU(T0, S0, off));
	rej_branch(g, rj, BNE(T0, X0, 0));
}

static void regs_zero32(struct gen *g, struct rej *rj, int off)
{
	emit(g, LW(T0, S0, off));
	rej_branch(g, rj, BNE(T0, X0, 0));
}

cold_gen size_t rv32rec_resident(void *out, size_t room, const struct rv32rec_env *env,
	const struct rv32rec_resident *rs)
{
	struct gen g = { .p = out, .base = out, .env = env };
	struct rej rj = { .n = 0 };
	u8 *exit_case, *join, *loop, *done, *next, *t_off, *t_done = NULL;
	unsigned k, i;

	sp_push = 0;
	tick_live = env->tick_live;
	/* on, q and sh share one upper part */
	assert(!(tick_live & 3));
	/* The routine is about 2 KiB. */
	if (room < 4096)
		return 0;
	patch_failed = 0;

	/* G1: interpreter and CPU state of the standard path */
	emit(&g, ADDI(T0, fixed_reg[4], -1));
	emit(&g, SLTIU(T0, T0, 2));
	rej_branch(&g, &rj, BEQ(T0, X0, 0));
	li(&g, T0, 0x80001000);
	emit(&g, LW(T1, S0, GPR(31))); /* ra is not in FIXED_MAP */
	rej_branch(&g, &rj, BEQ(T1, T0, 0));
	regs_zero8(&g, &rj, OFF(stop));
	regs_zero8(&g, &rj, OFF(branching));
	regs_zero8(&g, &rj, OFF(dloadReg[0]));
	regs_zero8(&g, &rj, OFF(dloadReg[1]));
	regs_zero32(&g, &rj, OFF(dloadVal[0]));
	regs_zero32(&g, &rj, OFF(dloadVal[1]));
	regs_zero32(&g, &rj, OFF(cpuInRecursion));
	emit(&g, LW(A0, S0, OFF(CP0.n.SR)));
	li(&g, T0, 1u << 16 | 1u << 22);
	emit(&g, AND(T0, A0, T0));
	rej_branch(&g, &rj, BNE(T0, X0, 0));
	emit(&g, LW(T0, S0, OFF(CP0.n.DCIC)));
	emit(&g, SRLI(T0, T0, 23));
	emit(&g, ANDI(T0, T0, 1));
	rej_branch(&g, &rj, BNE(T0, X0, 0));
	emit(&g, LW(T0, S0, OFF(CP0.n.Cause)));
	emit(&g, ANDI(T0, T0, 0x300));
	rej_branch(&g, &rj, BNE(T0, X0, 0));
	li(&g, T1, env->hw + 0x1070);
	emit(&g, LW(T0, T1, 0));
	emit(&g, LW(T1, T1, 4));
	emit(&g, AND(T0, T0, T1));
	rej_branch(&g, &rj, BNE(T0, X0, 0));
	emit(&g, LW(A6, S0, OFF(subCycleStep)));
	rej_branch(&g, &rj, BEQ(A6, X0, 0));
	li(&g, T0, (4u << 16) + 1);
	rej_branch(&g, &rj, BGEU(A6, T0, 0));
	emit(&g, LW(A5, S0, OFF(subCycle)));
	emit(&g, SRLI(T0, A5, 16));
	rej_branch(&g, &rj, BNE(T0, X0, 0));

	/* G2: live code: the SYSCALL, the vector, the handler and the
	   callback's HLE op */
	li(&g, A2, env->ram);
	li(&g, T0, 0x1fffff);
	emit(&g, AND(A3, A1, T0));
	emit(&g, ADD(T0, A2, A3));
	emit(&g, LW(T0, T0, 0));
	emit(&g, ADDI(T1, X0, 0x0c));
	rej_branch(&g, &rj, BNE(T0, T1, 0));
	for (k = 0; k < 4; k++)
		ram_is(&g, &rj, 0x80 + 4 * k, rs->vector[k]);
	li(&g, A0, rs->handler_pc);
	emit(&g, ADD(A0, A2, A0));
	for (k = 0; k < 45; k++) {
		emit(&g, LW(T0, A0, 4 * k));
		li(&g, T1, rs->handler[k]);
		rej_branch(&g, &rj, BNE(T0, T1, 0));
	}
	ram_is(&g, &rj, B_CALLBACK, rs->callback_op);

	/* G3: the standard chain: one entry with the callback. The exception
	   exit pointer is not read: psxBiosException returns once the
	   callback's ReturnFromException has set pc = k0. */
	ram_lw(&g, T1, B_EXCB);
	ram_range(&g, &rj, T6, T1, 32);
	emit(&g, ADD(T0, A2, T6));
	emit(&g, LW(T0, T0, 0));
	li(&g, T1, B_ENTRY);
	rej_branch(&g, &rj, BNE(T0, T1, 0));
	ram_is(&g, &rj, B_ENTRY, 0);
	ram_is(&g, &rj, B_ENTRY + 4, 0);
	ram_is(&g, &rj, B_ENTRY + 8, B_CALLBACK);

	/* G4: PCB and TCB, apart from everything the path reads */
	ram_lw(&g, T1, B_PCB);
	ram_range(&g, &rj, T5, T1, 4);
	emit(&g, ADD(T0, A2, T5));
	emit(&g, LW(T1, T0, 0));
	ram_range(&g, &rj, T3, T1, B_TCB_SIZE);
	emit(&g, ADD(T4, A2, T3));
	tcb_apart(&g, &rj, 0, 0x80, 16);
	tcb_apart(&g, &rj, 0, rs->handler_pc, 4 * 45);
	tcb_apart(&g, &rj, 0, B_PCB, 4);
	tcb_apart(&g, &rj, 0, B_EXCB, 4);
	tcb_apart(&g, &rj, 0, B_EXC_SP, 4);
	tcb_apart(&g, &rj, 0, B_EEXIT_PTR, 4);
	tcb_apart(&g, &rj, T5, 0, 4);
	tcb_apart(&g, &rj, T6, 0, 32);
	tcb_apart(&g, &rj, 0, B_ENTRY, 12);
	tcb_apart(&g, &rj, 0, B_CALLBACK, 4);
	tcb_apart(&g, &rj, A3, 0, 4);
	li(&g, T1, env->page_code);
	emit(&g, SRLI(T0, T3, 12));
	emit(&g, ADD(T0, T1, T0));
	emit(&g, LBU(T0, T0, 0));
	rej_branch(&g, &rj, BNE(T0, X0, 0));
	emit(&g, ADDI(T0, T3, B_TCB_SIZE - 1));
	emit(&g, SRLI(T0, T0, 12));
	emit(&g, ADD(T0, T1, T0));
	emit(&g, LBU(T0, T0, 0));
	rej_branch(&g, &rj, BNE(T0, X0, 0));

	/* G5: the callback runs as an HLE request: its block is built and
	   only makes that request (a missing block would be compiled). */
	li(&g, T1, env->blocks + B_CALLBACK);
	emit(&g, LW(T0, T1, 0));
	rej_branch(&g, &rj, BEQ(T0, X0, 0));
	emit(&g, LW(T1, T0, -RV32REC_BODY));
	li(&g, T2, B_CALLBACK);
	rej_branch(&g, &rj, BNE(T1, T2, 0));
	emit(&g, LW(T1, T0, -RV32REC_BODY - 4));
	emit(&g, ADDI(T2, X0, RET(HLE, 0)));
	rej_branch(&g, &rj, BNE(T1, T2, 0));

	/* G6: no event, root counter or vsync check on the way. a4/a5 are
	   cycle/subCycle with s3 added, as add_insns() would. With ticks:
	   (s3 << q) + the low q bits of subCycle (struct rv32rec_tick). */
	if (tick_live) {
		t_off = tick_test(&g, T0);
		emit(&g, LBU(T2, T2, tick_lo(offsetof(struct rv32rec_tick, q))));
		emit(&g, SLL(T0, S3, T2));
		emit(&g, ADDI(T1, X0, -1));
		emit(&g, SLL(T1, T1, T2));
		emit(&g, ANDN(T1, A5, T1));
		emit(&g, ADD(T0, T0, T1));
		emit(&g, ZEXT_H(A5, T0));
		emit(&g, SRLI(T0, T0, 16));
		t_done = g.p;
		emit(&g, JAL(X0, 0));
		patch(t_off, g.p);
	}
	emit(&g, MUL(T0, S3, A6));
	emit(&g, MULHU(T1, S3, A6));
	emit(&g, ADD(T0, T0, A5));
	emit(&g, SLTU(T2, T0, A5));
	emit(&g, ADD(T1, T1, T2));
	emit(&g, ZEXT_H(A5, T0));
	emit(&g, SRLI(T0, T0, 16));
	emit(&g, SLLI(T1, T1, 16));
	emit(&g, OR(T0, T0, T1));
	if (t_done)
		patch(t_done, g.p);
	emit(&g, LW(A4, S0, OFF(cycle)));
	emit(&g, ADD(A4, A4, T0));
	/* The vector window, as run_vector() checks it after the SYSCALL */
	emit(&g, ADDI(T0, X0, 1 + 48));
	emit(&g, MUL(T0, T0, A6));
	emit(&g, ADD(T0, T0, A5));
	emit(&g, SRLI(T0, T0, 16));
	emit(&g, LW(T1, S0, OFF(next_interupt)));
	emit(&g, SUB(T1, T1, A4));
	rej_branch(&g, &rj, BGE(T0, T1, 0));
	/* a7 = cycles up to the second branch test: SYSCALL, vector and the
	   HLE op, the BIOS charges, the callback from subCycle 0 */
	emit(&g, ADDI(T0, X0, 1 + 48 + 1));
	emit(&g, MUL(T0, T0, A6));
	emit(&g, ADD(T0, T0, A5));
	emit(&g, SRLI(A7, T0, 16));
	emit(&g, SRLI(T0, A6, 16));
	emit(&g, ADD(A7, A7, T0));
	emit(&g, ADDI(A7, A7, B_SAVE_CYCLES + B_RETURN_CYCLES));
	/* Root counter: age = cycle - start below the period now, and the
	   path shorter than the rest, so no update falls inside it. */
	emit(&g, LW(T0, S0, OFF(psxNextsCounter)));
	emit(&g, LW(T1, S0, OFF(psxNextCounter)));
	emit(&g, SUB(T2, A4, T0));
	rej_branch(&g, &rj, BGEU(T2, T1, 0));
	emit(&g, SUB(T0, T1, T2));
	rej_branch(&g, &rj, BGEU(A7, T0, 0));
	/* Every pending event after the end; no unknown bits */
	emit(&g, LW(T0, S0, OFF(interrupt)));
	emit(&g, SRLI(T1, T0, rs->events));
	rej_branch(&g, &rj, BNE(T1, X0, 0));
	emit(&g, ADDI(T2, S0, OFF(event_cycles)));
	loop = g.p;
	done = g.p;
	emit(&g, BEQ(T0, X0, 0));
	emit(&g, ANDI(T1, T0, 1));
	next = g.p;
	emit(&g, BEQ(T1, X0, 0));
	emit(&g, LW(T1, T2, 0));
	emit(&g, SUB(T1, T1, A4));
	rej_branch(&g, &rj, BGE(A7, T1, 0));
	patch(next, g.p);
	emit(&g, SRLI(T0, T0, 1));
	emit(&g, ADDI(T2, T2, 4));
	emit(&g, JAL(X0, loop - g.p));
	patch(done, g.p);
	/* The vsync check at neither branch test, the callback or the code */
	emit(&g, LW(T0, S0, OFF(biosBranchCheck)));
	rej_branch(&g, &rj, BEQ(T0, A1, 0));
	emit(&g, ADDI(T1, A1, 4));
	rej_branch(&g, &rj, BEQ(T0, T1, 0));
	li(&g, T1, B_CALLBACK);
	rej_branch(&g, &rj, BEQ(T0, T1, 0));
	li(&g, T1, 0x1fffffff);
	emit(&g, AND(T0, T0, T1));
	emit(&g, ADDI(T1, T0, -0x80));
	emit(&g, SLTIU(T1, T1, 16));
	rej_branch(&g, &rj, BNE(T1, X0, 0));
	li(&g, T1, rs->handler_pc);
	emit(&g, SUB(T1, T0, T1));
	emit(&g, SLTIU(T1, T1, 4 * 45));
	rej_branch(&g, &rj, BNE(T1, X0, 0));

	/* Effects: the final state of the path. Between the TCB save and
	   ReturnFromException no code reads the GPRs, so they end as they
	   were except k0 and, for EnterCritical, v0. */
	/* t0 = SR saved in the TCB: pushed by the exception, edited by a0 */
	emit(&g, LW(A0, S0, OFF(CP0.n.SR)));
	emit(&g, ANDI(T0, A0, -64));
	emit(&g, ANDI(T1, A0, 15));
	emit(&g, SLLI(T1, T1, 2));
	emit(&g, OR(T0, T0, T1));
	for (k = 0; k < FIXED; k++)
		emit(&g, SW(fixed_host[k], T4, 8 + 4 * fixed_guest[k]));
	for (i = 1; i < 32; i++) {
		if (fixed_reg[i] || i == 26)
			continue;
		emit(&g, LW(T1, S0, GPR(i)));
		emit(&g, SW(T1, T4, 8 + 4 * i));
	}
	emit(&g, ADDI(T1, X0, 1));
	exit_case = g.p;
	emit(&g, BNE(fixed_reg[4], T1, 0));
	/* EnterCritical: v0 = IRQs were enabled */
	emit(&g, ANDI(T1, T0, 0x404));
	emit(&g, XORI(T1, T1, 0x404));
	emit(&g, SLTIU(fixed_reg[2], T1, 1));
	emit(&g, SW(fixed_reg[2], T4, 8 + 4 * 2));
	emit(&g, ANDI(T0, T0, ~0x404));
	join = g.p;
	emit(&g, JAL(X0, 0));
	patch(exit_case, g.p);
	emit(&g, ORI(T0, T0, 0x404));
	patch(join, g.p);
	emit(&g, ADDI(T1, A1, 4));
	emit(&g, SW(T1, T4, 136));
	emit(&g, SW(T1, S0, GPR(26)));
	emit(&g, LW(T1, S0, GPR(33)));
	emit(&g, SW(T1, T4, 140));
	emit(&g, LW(T1, S0, GPR(32)));
	emit(&g, SW(T1, T4, 144));
	emit(&g, SW(T0, T4, 148));
	emit(&g, ADDI(T1, X0, R3000E_Syscall << 2));
	emit(&g, SW(T1, T4, 152));
	emit(&g, SW(T1, S0, OFF(CP0.n.Cause)));
	emit(&g, SW(A1, S0, OFF(CP0.n.EPC)));
	/* ReturnFromException's SR */
	emit(&g, ANDI(T1, T0, -16));
	emit(&g, ANDI(T2, T0, 0x3c));
	emit(&g, SRLI(T2, T2, 2));
	emit(&g, OR(T1, T1, T2));
	emit(&g, SW(T1, S0, OFF(CP0.n.SR)));
	/* Cycles: the deadline is now at the callback's notify; then the
	   callback step from subCycle 0 and the return charges. */
	emit(&g, ADDI(T0, X0, 1 + 48 + 1));
	emit(&g, MUL(T0, T0, A6));
	emit(&g, ADD(T0, T0, A5));
	emit(&g, SRLI(T0, T0, 16));
	emit(&g, ADD(A4, A4, T0));
	emit(&g, ADDI(A4, A4, B_SAVE_CYCLES));
	emit(&g, SW(A4, S0, OFF(next_interupt)));
	emit(&g, SRLI(T0, A6, 16));
	emit(&g, ADD(A4, A4, T0));
	emit(&g, ADDI(A4, A4, B_RETURN_CYCLES));
	emit(&g, SW(A4, S0, OFF(cycle)));
	emit(&g, ZEXT_H(T0, A6));
	emit(&g, SW(T0, S0, OFF(subCycle)));
	li(&g, T0, rs->callback_op);
	emit(&g, SW(T0, S0, OFF(code)));
	emit(&g, ADDI(T0, X0, 1));
	emit(&g, SB(T0, S0, OFF(dloadSel)));
	emit(&g, ADDI(T0, X0, R3000A_BRANCH_HLE_RETURN));
	emit(&g, SB(T0, S0, OFF(branchSeen)));
	/* The deadline is now, as the notify left it. With ticks, s3 holds
	   the new subCycle >> q: nothing pending. */
	emit(&g, ADDI(S3, X0, 0));
	if (tick_live) {
		t_off = tick_test(&g, T1);
		emit(&g, LBU(T1, T2, tick_lo(offsetof(struct rv32rec_tick, q))));
		emit(&g, ZEXT_H(T0, A6));
		emit(&g, SRL(S3, T0, T1));
		patch(t_off, g.p);
	}
	emit(&g, ADDI(S4, X0, 0));
	li(&g, T0, env->budget);
	emit(&g, SW(X0, T0, 0));
	if (env->cb) {
		li(&g, T0, env->cb + offsetof(struct rv32rec_cb, budget));
		emit(&g, SW(X0, T0, 0));
	}
	emit(&g, ADDI(A0, X0, 1));
	emit(&g, JALR(X0, RA, 0));

	/* Rejected before any guest effect */
	for (k = 0; k < rj.n; k++)
		patch(rj.site[k], g.p);
	emit(&g, ADDI(A0, X0, 0));
	emit(&g, JALR(X0, RA, 0));
	if (patch_failed || (size_t)(g.p - (u8 *)out) > room)
		return 0;
	return g.p - (u8 *)out;
}

#ifdef RV32REC_TEST
/* Test hook: emit() of w with compression on; returns its size */
size_t rv32rec_emit_try(void *out, u32 w)
{
	struct gen g = { .p = out, .base = out, .rvc = 1 };

	sp_push = 0;
	emit(&g, w);
	return g.p - (u8 *)out;
}

/* Test hook: emits w (a branch or jump with offset 0) at out in the form
   of mark and patches it to out + off. Returns the mark the patch asks
   for: mark itself when the form reaches, 3 when no form does. */
int rv32rec_relax_try(void *out, u32 w, int mark, long off)
{
	struct gen g = { .p = out, .base = out, .rvc = 1, .relax = 1 };
	int r;

	sp_push = 0;
	rel.base = out;
	rel.n = 0;
	rel.pc = 0;
	rel.final = 0;
	rel.mark[0] = mark;
	rel.again = rel.lost = 0;
	patch_failed = 0;
	emit(&g, w);
	patch(out, (const u8 *)out + off);
	r = rel.lost || (patch_failed && !rel.again) ? 3 : rel.mark[0];
	if (r == mark)
		assert(br_target(out, br_form[0]) == (const u8 *)out + off);
	rel.mark[0] = 0;
	rel.n = 0;
	patch_failed = 0;
	return r;
}
#endif

/* translate() with relaxed branches: up to two emissions with marks, then
   one with every branch in its longest form */
static size_t translate_both(void *out, size_t room,
	const struct rv32rec_env *env, u32 pc,
	const u32 *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits, int *first, int step)
{
	size_t n;
#ifdef RV32REC_TEST
	struct rv32_meta *m = rv32rec_meta;
	unsigned nsite = m ? m->nsite : 0, nleave = m ? m->nleave : 0;
#endif

	tail_far = 0;
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
	tail_far |= rv32rec_tail_far;
#endif
	nf_off = 0;
	rv32rec_room_short = 0;
	memset(lab_unknown, 0, sizeof(lab_unknown));
	unsigned lab_tries = 0;
retry:
	memset(rel.mark, 0, rel.marked);
	rel.marked = 0;
	rel.pc = pc;
	rel.final = 0;
	rel.n = 0;
	br_choice = 0;
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
	rel.final = rv32rec_relax_long;
#endif
	for (unsigned pass = 0;; pass++) {
		u32 choice = br_choice;
		unsigned n0 = rel.n;
		int changed;

		rel.base = out;
		rel.n = 0;
		rel.again = rel.lost = rel.moved = 0;
		br_choice = 0;
		plan_kept = pass > 0;
		n = translate(out, room, env, pc, src, count, words, covered,
			exits, nexits, first, step);
		if (emit_over || tail_far || rel.final)
			break;
		/* The marks fit another emission only with the same branches and
		   room choices. */
		changed = pass && (rel.moved || rel.n != n0 || br_choice != choice);
#ifdef RV32REC_TEST
		rv32rec_relax_changed += changed;
#endif
		if (n ? !changed : !rel.again && !rel.lost)
			break;
#ifdef RV32REC_TEST
		if (m)
			m->nsite = nsite, m->nleave = nleave;
		rv32rec_relax_passes++;
#endif
		if (pass || rel.lost || changed) {
			rel.final = 1;
#ifdef RV32REC_TEST
			rv32rec_relax_final++;
#endif
		}
	}
	if (lab_again && !emit_over) {
		/* A back edge brought a newer GTE or MD command than its target
		   assumed: again with that target unknown */
		lab_again = 0;
#ifdef RV32REC_TEST
		if (m)
			m->nsite = nsite, m->nleave = nleave;
#endif
		if (++lab_tries > 8)
			memset(lab_unknown, 1, sizeof(lab_unknown));
		goto retry;
	}
	if (nf_cut) {
		/* Again without flagless commands */
		nf_cut = 0;
		nf_off = 1;
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
		rv32rec_nf_retries++;
#endif
#ifdef RV32REC_TEST
		if (m)
			m->nsite = nsite, m->nleave = nleave;
#endif
		emit_over = 0;
		goto retry;
	}
	if (emit_over) {
		/* The unit that passed the end goes, with the words after it. */
		emit_over = 0;
		rv32rec_emit_drops++;
#ifdef RV32REC_TEST
		if (m)
			m->nsite = nsite, m->nleave = nleave;
#endif
		if (emit_over_at && !step && emit_over_at < count) {
			count = emit_over_at;
			goto retry;
		}
		n = 0;
	}
#ifdef RV32REC_TEST
	/* Every relaxed branch reaches its label. */
	for (unsigned k = 0; n && !tail_far && k < rel.n && k < BR_LIMIT; k++) {
		const u8 *p = rel.base + 2 * rel.at[k];

		assert(br_to[k] && br_target(p, br_form[k]) == br_to[k]);
		rv32rec_relax_forms[br_form[k]]++;
	}
#endif
	rel.n = 0;
	tail_far = 0;
	return n;
}

size_t rv32rec_translate(void *out, size_t room,
	const struct rv32rec_env *env, u32 pc,
	const u32 *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits, int *first)
{
	if (first)
		*first = 0;
	return translate_both(out, room, env, pc, src, count, words, covered,
		exits, nexits, first, 0);
}

size_t rv32rec_translate_step(void *out, size_t room,
	const struct rv32rec_env *env, u32 pc,
	const u32 *src, unsigned count, unsigned *words, unsigned *covered)
{
	unsigned nexits;

	return translate_both(out, room, env, pc, src, count, words, covered,
		NULL, &nexits, NULL, 1);
}

size_t rv32rec_translate_step_links(void *out, size_t room,
	const struct rv32rec_env *env, u32 pc,
	const u32 *src, unsigned count, unsigned *words, unsigned *covered,
	struct rv32rec_exit *exits, unsigned *nexits)
{
	return translate_both(out, room, env, pc, src, count, words, covered,
		exits, nexits, NULL, 1);
}

#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
size_t rv32rec_desc_try(void *stub, size_t room, const struct rv32rec_desc *f,
	struct rv32rec_desc *out)
{
	u8 *d = (u8 *)stub + RV32REC_STUB_BYTES;
	struct gen g = { .p = d, .base = d, .end = d + room };
	struct slow sl;
	size_t n;

	memset(&sl, 0, sizeof(sl));
	sl.call = f->call;
	sl.value = sl.ld = f->value;
	sl.exit = f->exit;
	sl.next = f->next;
	sl.addr_known = f->addr_known;
	sl.addr = f->addr;
	sl.st = f->st;
	emit_over = 0;
	desc_emit(&g, &sl, f->fk, (int)f->sk - 1, f->back);
	if (emit_over) {
		emit_over = 0;
		return 0;
	}
	n = g.p - d;
	return rv32rec_desc_read(stub, out) == n ? n : 0;
}

size_t rv32rec_desc_read(const void *stub, struct rv32rec_desc *out)
{
	struct slow sl;
	unsigned fk, sk;
	size_t n;

	memset(&sl, 0, sizeof(sl));
	memset(out, 0, sizeof(*out));
	n = desc_decode(stub, &sl, &fk, &sk);
	out->call = sl.call;
	out->fk = fk;
	out->sk = sk;
	out->value = sl.value;
	out->exit = sl.exit;
	out->next = sl.next;
	out->addr_known = sl.addr_known;
	out->addr = sl.addr;
	out->back = (sl.cont - (u8 *)stub) / 2;
	out->st = sl.st;
	return n;
}
#endif

void rv32rec_slow_site(const void *stub, u32 *pc, unsigned *pending,
	unsigned *dload, unsigned *dword)
{
	struct slow sl;
	unsigned fk, sk;

	desc_decode(stub, &sl, &fk, &sk);
	*pc = sl.st.pc;
	*pending = sl.st.pending;
	*dload = sl.st.dload;
	*dword = sl.st.dword;
}

size_t rv32rec_slow_build(void *out, size_t room, const struct rv32rec_env *env,
	const void *stub)
{
	const uintptr_t *t, *spad;
	struct gen g = { .p = out, .base = out, .env = env, .end = (u8 *)out + room,
		.rvc = env->rvc, .build = 1 };
	struct slow sl;
	unsigned n, nspad, fk, sk;
#ifdef RV32REC_TEST
	/* The stub wrote the notes. */
	struct rv32_meta *meta = rv32rec_meta;
#endif

	sp_push = 0;
	if (room > RV32REC_SLOW_MAX)
		g.end = (u8 *)out + RV32REC_SLOW_MAX;
	memset(&sl, 0, sizeof(sl));
	desc_decode(stub, &sl, &fk, &sk);
	t = slow_table(env, sl.call, &n, &spad, &nspad);
	assert(t && fk < n && sk <= nspad);
	sl.fn = t[fk];
	sl.spad = sk ? spad[sk - 1] : 0;
	if (sl.call == RV32_CALL_LOAD) {
		sl.ld = sl.value;
		sl.value = A2;
	}
	sl.regs = 1;
	patch_failed = 0;
#ifdef RV32REC_TEST
	rv32rec_meta = NULL;
#endif
	emit_over = 0;
	piece_state(&g, &sl.st);
	slow_call(&g, &sl);
#ifdef RV32REC_TEST
	rv32rec_meta = meta;
#endif
	assert(!patch_failed);
	if (emit_over) {
		emit_over = 0;
		return 0;
	}
	return g.p - (u8 *)out;
}

/* Registers that generated code may hold at a slow path, which
   slow_build keeps in its own frame, below the entry frame */
#define BUILD_FRAME_SIZE	64
_Static_assert(BUILD_FRAME_SIZE + RV32REC_IRQ_ROOM <= RV32REC_LOW, "slow_build frame under sp");
_Static_assert(BUILD_FRAME_SIZE + RV32REC_IRQ_ROOM + 4 * RV32REC_RESUME_WORDS <= RV32REC_LOW,
	"resume words below the slow_build frame and an interrupt frame");
static const u8 build_saved[] = {
	RA, T1, T2, A0, A1, A2, A3, A4, A5, A6, A7, T3, T4, T5, T6,
};

void rv32rec_slow_spill(const void *stub, const uint32_t *frame, uint32_t *gpr)
{
	struct slow sl;
	unsigned fk, sk;

	desc_decode(stub, &sl, &fk, &sk);
	for (unsigned m = sl.st.dirty & 0xff; m; m &= m - 1) {
		unsigned k = __builtin_ctz(m), j = 0;

		assert(sl.st.cached[k] > 0 && sl.st.cached[k] < 32);
		while (build_saved[j] != pool[k])
			j++;
		gpr[sl.st.cached[k]] = frame[j];
	}
}

/* The routine names registers by number (x5-x8, x10-x17, x28-x31): it uses
   them as a C call may, and its row loop picks x13 + row. The role names
   (T0, A4, ...) map to other numbers. */
enum {
	X5 = 5, X6 = 6, X7 = 7, X8 = 8, X10 = 10, X11 = 11, X12 = 12, X13 = 13, X14 = 14,
	X15 = 15, X16 = 16, X17 = 17, X28 = 28, X29 = 29, X30 = 30, X31 = 31,
};

/* CP2 registers of psxRegs (s0) */
#define CD(n)	OFF(CP2D.r[n])
#define CC(n)	OFF(CP2C.r[n])

/* range_matrix bounds each product by 2^29, so three signed
   products fit in a word. Keep the vector in x7/x10/x11 for all rows.
   x15 is scratch. RTPT already holds the translation in x6/x12/x13. */
static void project_vertex(struct gen *g, int v, int triple)
{
	const int vec[] = { X7, X10, X11 };
	const int dst[] = { X28, X29, X14 };
	const int tr[] = { X6, X12, X13 };
	for (int i = 0; i < 3; i++)
		emit(g, LH(vec[i], S0, CD(2*v) + 2*i));
	for (int r = 0; r < 3; r++) {
		int mac = dst[r];
		for (int i = 0; i < 3; i++) {
			int t = i ? X15 : mac;
			emit(g, LH(t, S0, CC(0) + 2*(3*r+i)));
			emit(g, MUL(t, t, vec[i]));
			if (i)
				emit(g, ADD(mac, mac, t));
		}
		emit(g, SRAI(mac, mac, 12));
		if (!triple)
			emit(g, LW(X15, S0, CC(5+r)));
		emit(g, ADD(mac, mac, triple ? tr[r] : X15));
	}
}

/* SZ3 in x14 is in 1..65535 here. Compute clz without Zbb or
   the general 32-bit fallback loop. x11 is dead before the divide. */
static void projection_clz(struct gen *g, int tmp)
{
	emit(g, ADDI(X11, X14, 0));
	emit(g, ADDI(X10, X0, 31));
	for (int n = 8; n; n >>= 1) {
		emit(g, SRLI(tmp, X11, n));
		u8 *small = g->p;
		emit(g, BEQ(tmp, X0, 0));
		emit(g, ADDI(X11, tmp, 0));
		emit(g, ADDI(X10, X10, -n));
		patch(small, g->p);
	}
}

#define SNEZ(rd, a)	SLTU(rd, X0, a)

/* rv32rec_gte.c's matrix_small() for the matrix at base + off (5 words):
   every entry in [-2^14, 2^14), else a branch to fail. Uses acc, t, u. */
static cold_gen void range_matrix(struct gen *g, int base, int off, int acc, int t, int u, u8 **fail)
{
	emit(g, LW(t, base, off));
	emit(g, SLLI(u, t, 1));
	emit(g, XOR(acc, t, u));
	for (int w = 1; w < 4; w++) {
		emit(g, LW(t, base, off + 4 * w));
		emit(g, SLLI(u, t, 1));
		emit(g, XOR(t, t, u));
		emit(g, OR(acc, acc, t));
	}
	emit(g, LW(t, base, off + 16));
	emit(g, SLLI(t, t, 16));
	emit(g, SLLI(u, t, 1));
	emit(g, XOR(t, t, u));
	emit(g, OR(acc, acc, t));
	emit(g, LUI(t, 0x80008000));
	emit(g, AND(acc, acc, t));
	*fail = g->p;
	emit(g, BNE(acc, X0, 0));
}

/* vector_small() for the vector at base + off (3 words): each in
   [-2^30, 2^30), else a branch to fail. Uses acc, t, u. */
static cold_gen void range_vector(struct gen *g, int base, int off, int acc, int t, int u, u8 **fail)
{
	emit(g, LUI(u, 0x40000000));
	emit(g, LW(acc, base, off));
	emit(g, ADD(acc, acc, u));
	for (int w = 1; w < 3; w++) {
		emit(g, LW(t, base, off + 4 * w));
		emit(g, ADD(t, t, u));
		emit(g, OR(acc, acc, t));
	}
	*fail = g->p;
	emit(g, BLT(acc, X0, 0));
}

#define RTPS_BR_MAX	8

/* RTPS with sf = 1 and lm = 0 as rv32rec_gte.c's rtps_lm0(), on registers
   outside the pool (x7, x8, x10, x11, x14, x15, x28, x29), with the
   known ranges of the rotation matrix and TR, OF and DQ (byte 0 of
   rv32rec_gte_known, 0xf; OF and DQ set here). The straight path takes
   no clamp but IR3 and IR0, H < 2 SZ3 and Q < 2^16: then OF + IR Q
   (|IR Q| < 2^31) overflows 32 bits only far outside the SX, SY range
   and MAC0 = DQB + DQA Q does not overflow. Cold paths: SZ3 and IR3 clamps, H >= 2 SZ3,
   IR1, IR2 clamps, and the SX, SY and MAC0 step in 64 bits. The known
   ranges out call the handler with the pool saved, before any output is
   written. */
static cold_gen void emit_rtps(struct gen *g, const struct rv32rec_env *env)
{
	/* divtab - 0x100, indexed by (d + 0x40) >> 7 in [0x100, 0x200] */
	u32 tab = (u32)env->gte_divtab - 0x100;
	s32 tlo = (s32)(tab << 20) >> 20;
	u8 *cold, *ranged, *to_c[RTPS_BR_MAX], *to_g[RTPS_BR_MAX];
	u8 *sz_cold, *ovf, *divide, *sz_fifo;
	unsigned nc = 0, ng = 0;

	emit(g, LBU(X29, SP, KNOWN_SP));
	emit(g, ADDI(X10, X29, -0xf));
	cold = g->p;
	emit(g, BNE(X10, X0, 0));
	ranged = g->p;
	project_vertex(g, 0, 0);
	emit(g, SW(X28, S0, CD(25)));
	emit(g, SW(X29, S0, CD(26)));
	emit(g, SW(X14, S0, CD(27)));
	/* IR1, IR2 = MAC1, MAC2 in s16; SZ3 = MAC3 in [0, 0xffff] */
	/* (scratch in x10, x11 for 16-bit forms) */
	emit(g, LUI(X15, 0x8000));
	emit(g, ADD(X10, X28, X15));
	emit(g, ADD(X11, X29, X15));
	emit(g, OR(X10, X10, X11));
	emit(g, OR(X10, X10, X14));
	emit(g, SRLI(X10, X10, 16));
	sz_cold = g->p;
	emit(g, BNE(X10, X0, 0));
	emit(g, SH(X28, S0, CD(9)));
	emit(g, SH(X29, S0, CD(10)));
	/* IR3 = min(MAC3, 0x7fff); FLAG (x15) bit 22 above */
	emit(g, ADDI(X15, X15, -1));
	emit(g, MIN(X7, X14, X15));
	emit(g, SH(X7, S0, CD(11)));
	emit(g, SRLI(X15, X14, 15));
	emit(g, SLLI(X15, X15, 22));
	/* Q (x10): gte.c divide() in x7, x8, x10, x11; x28, x29 keep IR1,
	   IR2. With c = clz(SZ3), H < 2 SZ3: n = H << (c - 1) < 2^32, d = SZ3
	   << (c - 16), seed u from divtab - 0x100 at (d + 0x40) >> 7, e =
	   (0x2000080 - u d) >> 8, r = (u e + 0x80) >> 8; then n 2r =
	   (H << (c - 16)) r 2^16, so Q = its high word plus bit 31 of the low
	   word (gte_divider.c's rounding). */
	divide = g->p;
	emit(g, LHU(X7, S0, CC(26)));
	emit(g, SLLI(X10, X14, 1));
	ovf = g->p;
	emit(g, BGEU(X7, X10, 0));
	projection_clz(g, X8);
	emit(g, ADDI(X8, X10, -1));
	emit(g, SLL(X7, X7, X8));
	emit(g, ADDI(X10, X10, -16));
	emit(g, SLL(X11, X14, X10));
	emit(g, ADDI(X10, X11, 0x40));
	emit(g, SRLI(X10, X10, 7));
	emit(g, LUI(X8, tab - (u32)tlo));
	emit(g, ADD(X10, X10, X8));
	emit(g, LBU(X10, X10, tlo));
	emit(g, ADDI(X10, X10, 0x101));
	emit(g, MUL(X11, X11, X10));
	emit(g, LW(X8, SP, UNR_SP));
	emit(g, SUB(X11, X8, X11));
	emit(g, SRLI(X11, X11, 8));
	emit(g, MUL(X11, X11, X10));
	emit(g, ADDI(X11, X11, 0x80));
	emit(g, SRLI(X11, X11, 8));
	emit(g, SLLI(X11, X11, 1));
	emit(g, MUL(X8, X7, X11));
	emit(g, MULHU(X10, X7, X11));
	emit(g, SRLI(X8, X8, 31));
	emit(g, ADD(X10, X10, X8));
	emit(g, SRLI(X11, X10, 16));
	to_g[ng++] = g->p;
	emit(g, BNE(X11, X0, 0));
	/* SX, SY = (OF + IR Q) >> 16 in [-0x400, 0x3ff]: SXY (x28) */
	emit(g, MUL(X28, X28, X10));
	emit(g, MUL(X29, X29, X10));
	emit(g, LW(X7, S0, CC(24)));
	emit(g, ADD(X28, X28, X7));
	emit(g, LW(X7, S0, CC(25)));
	emit(g, ADD(X29, X29, X7));
	emit(g, SRAI(X28, X28, 16));
	emit(g, SRAI(X29, X29, 16));
	emit(g, ADDI(X7, X28, 0x400));
	emit(g, ADDI(X11, X29, 0x400));
	emit(g, OR(X7, X7, X11));
	emit(g, SRLI(X7, X7, 11));
	to_g[ng++] = g->p;
	emit(g, BNE(X7, X0, 0));
	/* MAC0 (x8) = DQB + DQA Q (bit 7: no overflow); IR0 in [0, 0x1000],
	   bit 12. Bits 22 and 12 do not set bit 31. x28, x29 keep SX2, SY2. */
	emit(g, LH(X7, S0, CC(27)));
	emit(g, LW(X11, S0, CC(28)));
	emit(g, MUL(X7, X7, X10));
	emit(g, ADD(X8, X11, X7));
	emit(g, SW(X8, S0, CD(24)));
	emit(g, SRAI(X8, X8, 12));
	emit(g, LUI(X11, 0x1000));
	emit(g, MIN(X7, X8, X11));
	emit(g, MAX(X7, X7, X0));
	emit(g, SLTU(X11, X11, X8));
	emit(g, SLLI(X11, X11, 12));
	emit(g, OR(X15, X15, X11));
	emit(g, SH(X7, S0, CD(8)));
	/* The SXY and SZ FIFOs, FLAG */
	emit(g, LW(X7, S0, CD(13)));
	emit(g, LW(X10, S0, CD(14)));
	emit(g, SW(X7, S0, CD(12)));
	emit(g, SW(X10, S0, CD(13)));
	emit(g, SH(X28, S0, CD(14)));
	emit(g, SH(X29, S0, CD(14) + 2));
	sz_fifo = g->p;
	emit(g, LHU(X7, S0, CD(17)));
	emit(g, LHU(X10, S0, CD(18)));
	emit(g, LHU(X11, S0, CD(19)));
	emit(g, SH(X7, S0, CD(16)));
	emit(g, SH(X10, S0, CD(17)));
	emit(g, SH(X11, S0, CD(18)));
	emit(g, SH(X14, S0, CD(19)));
	emit(g, SW(X15, S0, CC(31)));
	emit(g, LUI(X7, SPAD_TAG));
	emit(g, JALR(X0, RA, 0));
	/* Known ranges missing: the rotation matrix and
	   TR (bits 0, 1) as rv32rec_gte.c checks them, then OFX, OFY, DQB and
	   DQA (bits 2, 3) */
	patch(cold, g->p);
	emit(g, ANDI(X10, X29, 3));
	emit(g, XORI(X10, X10, 3));
	u8 *have = g->p;
	emit(g, BEQ(X10, X0, 0));
	range_matrix(g, S0, CC(0), X10, X11, X7, &to_c[nc++]);
	range_vector(g, S0, CC(5), X10, X11, X7, &to_c[nc++]);
	emit(g, ORI(X29, X29, 3));
	patch(have, g->p);
	emit(g, LUI(X7, 0x40000000));
	emit(g, LW(X10, S0, CC(24)));
	emit(g, ADD(X10, X10, X7));
	emit(g, LW(X11, S0, CC(25)));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	emit(g, LW(X11, S0, CC(28)));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	emit(g, LH(X11, S0, CC(27)));
	emit(g, SLLI(X11, X11, 16));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	to_c[nc++] = g->p;
	emit(g, BLT(X10, X0, 0));
	emit(g, ORI(X29, X29, 0xc));
	emit(g, SB(X29, SP, KNOWN_SP));
	emit(g, JAL(X0, (s32)(ranged - g->p)));
	/* SZ3 = MAC3 clamped to [0, 0xffff] (bits 18, 31); IR3 = MAC3
	   clamped to s16, bit 22; IR1, IR2 out of s16 below */
	patch(sz_cold, g->p);
	emit(g, ADD(X7, X28, X15));
	emit(g, ADD(X10, X29, X15));
	emit(g, OR(X7, X7, X10));
	emit(g, SRLI(X7, X7, 16));
	u8 *ir_cold = g->p;
	emit(g, BNE(X7, X0, 0));
	emit(g, SH(X28, S0, CD(9)));
	emit(g, SH(X29, S0, CD(10)));
	emit(g, ADDI(X7, X15, -1));
	emit(g, MIN(X10, X14, X7));
	emit(g, SUB(X11, X0, X15));
	emit(g, MAX(X10, X10, X11));
	emit(g, SH(X10, S0, CD(11)));
	emit(g, XOR(X10, X10, X14));
	emit(g, SNEZ(X10, X10));
	emit(g, SLLI(X15, X10, 22));
	emit(g, SRAI(X10, X14, 31));
	emit(g, XORI(X10, X10, -1));
	emit(g, ZEXT_H(X14, X10));
	emit(g, LUI(X10, 1u << 31 | 1u << 18));
	emit(g, OR(X15, X15, X10));
	emit(g, JAL(X0, (s32)(divide - g->p)));
	/* IR1-3 clamped to s16 (bits 24, 23, 22), SZ3 to [0, 0xffff] (bit
	   18); FLAG (x28) with bit 31 */
	patch(ir_cold, g->p);
	emit(g, ADDI(X7, X15, -1));
	emit(g, SUB(X11, X0, X15));
	for (int i = 0; i < 3; i++) {
		int mac = i == 0 ? X28 : i == 1 ? X29 : X14, t = i == 0 ? X28 : X29;

		emit(g, MIN(X10, mac, X7));
		emit(g, MAX(X10, X10, X11));
		emit(g, SH(X10, S0, CD(9 + i)));
		emit(g, XOR(t, X10, mac));
		emit(g, SNEZ(t, t));
		emit(g, SLLI(t, t, 24 - i));
		if (i)
			emit(g, OR(X28, X28, t));
	}
	li(g, X7, 0xffff);
	emit(g, MIN(X10, X14, X7));
	emit(g, MAX(X10, X10, X0));
	emit(g, XOR(X29, X10, X14));
	emit(g, SNEZ(X29, X29));
	emit(g, SLLI(X29, X29, 18));
	emit(g, OR(X28, X28, X29));
	emit(g, ADDI(X14, X10, 0));
	emit(g, LUI(X7, 0x7f87e000));
	emit(g, AND(X7, X28, X7));
	emit(g, SNEZ(X7, X7));
	emit(g, SLLI(X7, X7, 31));
	emit(g, OR(X15, X28, X7));
	/* The divide path takes IR1, IR2 in x28, x29 */
	emit(g, LH(X28, S0, CD(9)));
	emit(g, LH(X29, S0, CD(10)));
	emit(g, JAL(X0, (s32)(divide - g->p)));
	/* H >= 2 SZ3: Q = 0x1ffff, bit 17 */
	patch(ovf, g->p);
	emit(g, LUI(X7, 1u << 17));
	emit(g, OR(X15, X15, X7));
	emit(g, ADDI(X10, X7, -1));
	u8 *qset = g->p;
	emit(g, JAL(X0, 0));
	/* SX, SY and MAC0 in 64 bits (Q <= 0x1ffff): MAC0 flags bits 16, 15;
	   SX, SY clamps bits 14, 13; IR0 bit 12; then bit 31 */
	while (ng)
		patch(to_g[--ng], g->p);
	emit(g, LUI(X7, 0x20000));
	emit(g, ADDI(X7, X7, -1));
	emit(g, MIN(X10, X10, X7));
	patch(qset, g->p);
	emit(g, LW(X7, S0, CD(13)));
	emit(g, LW(X11, S0, CD(14)));
	emit(g, SW(X7, S0, CD(12)));
	emit(g, SW(X11, S0, CD(13)));
	u8 *wide[3], *join[3];
	for (int i = 0; i < 3; i++) {
		/* x29:x28 = OF + IR Q (SX, SY), DQB + DQA Q (MAC0) */
		if (i < 2) {
			emit(g, LH(X28, S0, CD(9 + i)));
			emit(g, LW(X7, S0, CC(24 + i)));
		} else {
			emit(g, LH(X28, S0, CC(27)));
			emit(g, LW(X7, S0, CC(28)));
		}
		emit(g, MULH(X29, X28, X10));
		emit(g, MUL(X28, X28, X10));
		emit(g, ADD(X28, X28, X7));
		emit(g, SLTU(X11, X28, X7));
		emit(g, ADD(X29, X29, X11));
		emit(g, SRAI(X7, X7, 31));
		emit(g, ADD(X29, X29, X7));
		/* Within 32 bits (x29 = sign of x28) the shift is one srai;
		   else the flag and the 64-bit shift out of line */
		if (i == 2)
			emit(g, SW(X28, S0, CD(24)));
		emit(g, SRAI(X11, X28, 31));
		wide[i] = g->p;
		emit(g, BNE(X11, X29, 0));
		emit(g, SRAI(X28, X28, i < 2 ? 16 : 12));
		join[i] = g->p;
		if (i < 2) {
			emit(g, ADDI(X7, X0, 0x3ff));
			emit(g, MIN(X11, X28, X7));
			emit(g, ADDI(X7, X0, -0x400));
			emit(g, MAX(X11, X11, X7));
			emit(g, SH(X11, S0, CD(14) + 2 * i));
			emit(g, XOR(X7, X11, X28));
			emit(g, SNEZ(X7, X7));
			emit(g, SLLI(X7, X7, 14 - i));
			emit(g, OR(X15, X15, X7));
		} else {
			emit(g, LUI(X11, 0x1000));
			emit(g, MIN(X7, X28, X11));
			emit(g, MAX(X7, X7, X0));
			emit(g, SH(X7, S0, CD(8)));
			emit(g, XOR(X7, X7, X28));
			emit(g, SNEZ(X7, X7));
			emit(g, SLLI(X7, X7, 12));
			emit(g, OR(X15, X15, X7));
		}
	}
	emit(g, LUI(X7, 0x7f87e000));
	emit(g, AND(X7, X15, X7));
	emit(g, SNEZ(X7, X7));
	emit(g, SLLI(X7, X7, 31));
	emit(g, OR(X15, X15, X7));
	emit(g, JAL(X0, (s32)(sz_fifo - g->p)));
	/* Out of 32 bits: bit 16 (positive) or 15, x29:x28 >> 16 (12) */
	for (int i = 0; i < 3; i++) {
		int sh = i < 2 ? 16 : 12;

		patch(wide[i], g->p);
		emit(g, SRLI(X11, X29, 31));
		emit(g, LUI(X7, 1u << 16));
		emit(g, SRL(X7, X7, X11));
		emit(g, OR(X15, X15, X7));
		emit(g, SRLI(X28, X28, sh));
		emit(g, SLLI(X29, X29, 32 - sh));
		emit(g, OR(X28, X28, X29));
		emit(g, JAL(X0, (s32)(join[i] - g->p)));
	}
	/* The handler with the pool and ra saved */
	while (nc)
		patch(to_c[--nc], g->p);
	sp_move(g, -48);
	emit(g, SW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, SW(pool[k], SP, 4 + 4 * k));
	emit(g, ADDI(X10, S0, OFF(CP2)));
	li(g, X11, 0x4a080001);
	li(g, X7, env->gte_handler(0x4a080001));
	c_call(g, X7);
	emit(g, LW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, LW(pool[k], SP, 4 + 4 * k));
	sp_move(g, 48);
	emit(g, JALR(X0, RA, 0));
}

#undef CD
#undef CC

/* RTPT with sf = 1 (rv32rec_gte.c rtpt()): each vertex as the fast RTPS
   path (no clamp but IR3 and IR0, H < 2 SZ3, Q < 2^16, no MAC overflow,
   known ranges as RTPS). Inputs are written last (SZ3 FIFO slot 19 and
   SXY2 after the third vertex), so any other case runs gte.c's handler
   from the start; the call clobbers the pool. lm = 1 clamps IR1-3 at 0. */
static cold_gen void emit_rtpt(struct gen *g, struct rv32rec_env *env, u32 addr, u8 *base, int lm)
{
	/* divtab - 0x100, as the RTPS routine */
	u32 tab = (u32)env->gte_divtab - 0x100;
	s32 tlo = (s32)(tab << 20) >> 20;
	u32 code = 0x4a280030 | (u32)lm << 10;
	u8 *fail[24];
	unsigned nfail = 0;

	env->rtpt[lm] = addr + (u32)(g->p - base);
	emit(g, LBU(X29, SP, KNOWN_SP));
	emit(g, ADDI(X10, X29, -0xf));
	u8 *cold = g->p, *ranged;
	emit(g, BNE(X10, X0, 0));
	ranged = g->p;
	/* The call empties the pool: FLAG (x5; the OR of MAC3 until the end),
	   TR (x6, x12, x13), H (x16),
	   OFX, OFY (x17, x30) stay in registers. */
	emit(g, LW(X6, S0, OFF(CP2C.r[5])));
	emit(g, LW(X12, S0, OFF(CP2C.r[6])));
	emit(g, LW(X13, S0, OFF(CP2C.r[7])));
	emit(g, LHU(X16, S0, OFF(CP2C.r[26])));
	emit(g, LW(X17, S0, OFF(CP2C.r[24])));
	emit(g, LW(X30, S0, OFF(CP2C.r[25])));
	/* The divide's constant (x8) */
	emit(g, LW(X8, SP, UNR_SP));
	for (int v = 0; v < 3; v++) {
		project_vertex(g, v, 1);
		/* MAC1-3 and IR3 are outputs of the last vertex only; a fail
		   path runs the handler from the inputs. */
		if (v == 2) {
			emit(g, SW(X28, S0, OFF(CP2D.r[25])));
			emit(g, SW(X29, S0, OFF(CP2D.r[26])));
			emit(g, SW(X14, S0, OFF(CP2D.r[27])));
		}
		/* IR1, IR2 = MAC1, MAC2 in range (lm = 1: [0, 0x7fff]); SZ3 = MAC3 in
		   [0, 0xffff] */
		if (lm) {
			emit(g, OR(X7, X28, X29));
			emit(g, SRLI(X7, X7, 15));
			emit(g, SRLI(X10, X14, 16));
			emit(g, OR(X7, X7, X10));
		} else {
			emit(g, LUI(X7, 0x8000));
			emit(g, ADD(X10, X28, X7));
			emit(g, ADD(X7, X29, X7));
			emit(g, OR(X7, X7, X10));
			emit(g, OR(X7, X7, X14));
			emit(g, SRLI(X7, X7, 16));
		}
		fail[nfail++] = g->p;
		emit(g, BNE(X7, X0, 0));
		/* IR1-3 are outputs of the last vertex only: IR1, IR2 = MAC1,
		   MAC2 (x28, x29 kept), IR3 = min(MAC3, 0x7fff) (MAC3 >= 0) */
		if (v == 2) {
			emit(g, SH(X28, S0, OFF(CP2D.r[9])));
			emit(g, SH(X29, S0, OFF(CP2D.r[10])));
			emit(g, LUI(X7, 0x8000));
			emit(g, ADDI(X7, X7, -1));
			emit(g, MIN(X10, X14, X7));
			emit(g, SH(X10, S0, OFF(CP2D.r[11])));
		}
		/* FLAG bit 22: MAC3 >= 0x8000 for some vertex, from the OR */
		if (v == 0)
			emit(g, ADDI(X5, X14, 0));
		else
			emit(g, OR(X5, X5, X14));
		/* Q (x10), as the RTPS routine */
		emit(g, SLLI(X10, X14, 1));
		fail[nfail++] = g->p;
		emit(g, BGEU(X16, X10, 0));
		projection_clz(g, X15);
		emit(g, ADDI(X11, X10, -1));
		emit(g, SLL(X7, X16, X11));
		emit(g, ADDI(X10, X10, -16));
		emit(g, SLL(X11, X14, X10));
		emit(g, ADDI(X10, X11, 0x40));
		emit(g, SRLI(X10, X10, 7));
		emit(g, LUI(X15, tab - (u32)tlo));
		emit(g, ADD(X10, X10, X15));
		emit(g, LBU(X10, X10, tlo));
		emit(g, ADDI(X10, X10, 0x101));
		emit(g, MUL(X15, X10, X11));
		emit(g, SUB(X15, X8, X15));
		emit(g, SRLI(X15, X15, 8));
		emit(g, MUL(X15, X10, X15));
		emit(g, ADDI(X15, X15, 0x80));
		emit(g, SRLI(X15, X15, 8));
		emit(g, SLLI(X15, X15, 1));
		emit(g, MUL(X11, X7, X15));
		emit(g, MULHU(X10, X7, X15));
		emit(g, SRLI(X11, X11, 31));
		emit(g, ADD(X10, X10, X11));
		emit(g, SRLI(X11, X10, 16));
		fail[nfail++] = g->p;
		emit(g, BNE(X11, X0, 0));
		/* SX, SY (x28, x29) in [-0x400, 0x3ff] */
		emit(g, MUL(X28, X28, X10));
		emit(g, MUL(X29, X29, X10));
		emit(g, ADD(X28, X28, X17));
		emit(g, ADD(X29, X29, X30));
		emit(g, SRAI(X28, X28, 16));
		emit(g, SRAI(X29, X29, 16));
		emit(g, ADDI(X7, X28, 0x400));
		emit(g, ADDI(X11, X29, 0x400));
		emit(g, OR(X7, X7, X11));
		emit(g, SRLI(X7, X7, 11));
		fail[nfail++] = g->p;
		emit(g, BNE(X7, X0, 0));
		if (v < 2) {
			/* Outputs only: SZ slots 17, 18 and SXY0, SXY1 */
			emit(g, SH(X14, S0, OFF(CP2D.r[17 + v])));
			emit(g, SH(X28, S0, OFF(CP2D.r[12 + v])));
			emit(g, SH(X29, S0, OFF(CP2D.r[12 + v]) + 2));
		}
	}
	/* MAC0 (x15) = DQB + DQA Q of the last vertex (bit 7: no overflow);
	   IR0 in [0, 0x1000], bit 12 */
	emit(g, LH(X7, S0, OFF(CP2C.r[27])));
	emit(g, LW(X11, S0, OFF(CP2C.r[28])));
	emit(g, MUL(X7, X7, X10));
	emit(g, ADD(X15, X11, X7));
	/* All in range: the inputs now (SZ0 = SZ3, then SZ3, SXY2) */
	emit(g, LHU(X7, S0, OFF(CP2D.r[19])));
	emit(g, SH(X7, S0, OFF(CP2D.r[16])));
	emit(g, SH(X14, S0, OFF(CP2D.r[19])));
	emit(g, SH(X28, S0, OFF(CP2D.r[14])));
	emit(g, SH(X29, S0, OFF(CP2D.r[14]) + 2));
	emit(g, SW(X15, S0, OFF(CP2D.r[24])));
	emit(g, SRAI(X15, X15, 12));
	emit(g, LUI(X11, 0x1000));
	emit(g, MIN(X7, X15, X11));
	emit(g, MAX(X7, X7, X0));
	emit(g, SLTU(X11, X11, X15));
	emit(g, SLLI(X11, X11, 12));
	emit(g, SH(X7, S0, OFF(CP2D.r[8])));
	/* bit 22 from the OR of MAC3 (each in [0, 0xffff]) */
	emit(g, SRLI(X5, X5, 15));
	emit(g, SLLI(X5, X5, 22));
	emit(g, OR(X5, X5, X11));
	emit(g, SW(X5, S0, OFF(CP2C.r[31])));
	emit(g, LUI(X7, SPAD_TAG));
	emit(g, JALR(X0, RA, 0));
	/* Known ranges missing: as the RTPS routine */
	patch(cold, g->p);
	emit(g, ANDI(X10, X29, 3));
	emit(g, XORI(X10, X10, 3));
	u8 *have = g->p;
	emit(g, BEQ(X10, X0, 0));
	range_matrix(g, S0, OFF(CP2C.r[0]), X10, X11, X7, &fail[nfail++]);
	range_vector(g, S0, OFF(CP2C.r[5]), X10, X11, X7, &fail[nfail++]);
	emit(g, ORI(X29, X29, 3));
	patch(have, g->p);
	emit(g, LUI(X7, 0x40000000));
	emit(g, LW(X10, S0, OFF(CP2C.r[24])));
	emit(g, ADD(X10, X10, X7));
	emit(g, LW(X11, S0, OFF(CP2C.r[25])));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	emit(g, LW(X11, S0, OFF(CP2C.r[28])));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	emit(g, LH(X11, S0, OFF(CP2C.r[27])));
	emit(g, SLLI(X11, X11, 16));
	emit(g, ADD(X11, X11, X7));
	emit(g, OR(X10, X10, X11));
	fail[nfail++] = g->p;
	emit(g, BLT(X10, X0, 0));
	emit(g, ORI(X29, X29, 0xc));
	emit(g, SB(X29, SP, KNOWN_SP));
	emit(g, JAL(X0, (s32)(ranged - g->p)));
	/* Anything else, also the ranges: gte.c's handler from the start
	   (rv32rec_gte.c's checks the ranges), ra saved */
	while (nfail)
		patch(fail[--nfail], g->p);
	sp_move(g, -16);
	emit(g, SW(RA, SP, 0));
	emit(g, ADDI(X10, S0, OFF(CP2)));
	li(g, X11, code);
	li(g, X7, env->gte_handler(code));
	c_call(g, X7);
	emit(g, LW(RA, SP, 0));
	sp_move(g, 16);
	emit(g, JALR(X0, RA, 0));
}

static cold_gen u8 *emit_mvmva_entry(struct gen *g, struct rv32rec_env *env, int ir)
{
	u8 *slow;

	(void)env;
	emit(g, LW(X8, SP, KNOWN_SP));
	emit(g, AND(X8, X8, X14));
	slow = g->p;
	emit(g, BNE(X8, X14, 0));
	emit(g, SW(X0, S0, OFF(CP2C.r[31])));
	/* V (x8, x14, x29): IR1-3 words or V0-2 pairs */
	emit(g, LH(X8, X29, 0));
	emit(g, LH(X14, X29, ir ? 4 : 2));
	emit(g, LH(X29, X29, ir ? 8 : 4));
	return slow;
}

/* MVMVA with known ranges (the matrix and the translation, as
   rv32rec_gte.c's mvmva()): rows in 32 bits, IR clamps in a cold tail
   that sets FLAG bits there; FLAG starts at 0 (no MAC flag can be set).
   Entries by sf, lm, cv = 3 and v = 3 (env->mvmva); arguments as there. Uses only
   registers outside the pool; the handler path saves the pool. */
static cold_gen void emit_mvmva(struct gen *g, struct rv32rec_env *env, u32 addr, u8 *base)
{
	u8 *sat[3], *back[3], *to_fix[16], *fix_fail[3], *slow, *at, *cut[3], *body[8];
	unsigned nfix = 0;

	/* Ranges out (the fix tail's failure, below; x7 = after the entry's
	   call): the command (a1) from the body x7 is in (sf, lm), the
	   site's pointers and x14, then gte.c's MVMVA, which takes any
	   fields, with the pool and ra saved. First, so that the jump here
	   is short. */
	slow = g->p;
	li(g, X11, 0x4a000012);
	emit32(g, JAL(X8, 4));
	at = g->p;
	emit(g, SUB(X7, X7, X8));
	emit(g, SRLI(X7, X7, 1));
	/* sf: bodies 4-7; lm: bodies 2, 3, 6, 7 (bounds in halfwords,
	   patched below) */
	cut[0] = g->p;
	emit32(g, SLTIU(X8, X7, 0));
	cut[1] = g->p;
	emit32(g, SLTIU(X15, X7, 0));
	emit(g, XOR(X15, X15, X8));
	emit(g, XORI(X8, X8, 1));
	emit(g, SLLI(X8, X8, 19));
	emit(g, OR(X11, X11, X8));
	cut[2] = g->p;
	emit32(g, SLTIU(X8, X7, 0));
	emit(g, XORI(X8, X8, 1));
	emit(g, OR(X15, X15, X8));
	emit(g, SLLI(X15, X15, 10));
	emit(g, OR(X11, X11, X15));
	/* mx from the matrix (x28) */
	emit(g, ADDI(X7, S0, OFF(CP2C.r[0])));
	emit(g, SUB(X7, X28, X7));
	emit(g, SLLI(X7, X7, 12));
	emit(g, OR(X11, X11, X7));
	/* v from the vector (x29): V0-V2 0-2, IR1 (word 9) past them 3 */
	emit(g, ADDI(X7, S0, OFF(CP2D.r[0])));
	emit(g, SUB(X7, X29, X7));
	emit(g, SRLI(X7, X7, 3));
	emit(g, ADDI(X8, X0, 3));
	emit(g, MIN(X7, X7, X8));
	emit(g, SLLI(X7, X7, 15));
	emit(g, OR(X11, X11, X7));
	/* cv from the vector bit in x14 (TR 0, BK 1), none: 3 */
	emit(g, ANDI(X7, X14, RV32REC_GTE_VECTOR(0) | RV32REC_GTE_VECTOR(1)));
	u8 *cv3 = g->p, *cv_done;
	emit(g, BEQ(X7, X0, 0));
	emit(g, SRLI(X7, X7, 9));
	emit(g, SLLI(X7, X7, 13));
	cv_done = g->p;
	emit(g, JAL(X0, 0));
	patch(cv3, g->p);
	emit(g, LUI(X7, 3u << 13));
	patch(cv_done, g->p);
	emit(g, OR(X11, X11, X7));
	sp_move(g, -48);
	emit(g, SW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, SW(pool[k], SP, 4 + 4 * k));
	emit(g, ADDI(X10, S0, OFF(CP2)));
	li(g, X15, env->gte_handler(0x4a000012 | 3u << 17));
	c_call(g, X15);
	emit(g, LW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, LW(pool[k], SP, 4 + 4 * k));
	sp_move(g, 48);
	emit(g, JALR(X0, RA, 0));

	for (int b = 0; b < 8; b++) {
		int sf = b >> 2, lm = b >> 1 & 1, tr = !(b & 1);
		u8 *to_rows;

		body[b] = g->p;
		/* The IR1-3 entry, then the V entry; then the rows */
		u8 *cold[2];

		env->mvmva[b << 1 | 1] = addr + (u32)(g->p - base);
		cold[1] = emit_mvmva_entry(g, env, 1);
		to_rows = g->p;
		emit(g, JAL(X0, 0));
		env->mvmva[b << 1] = addr + (u32)(g->p - base);
		cold[0] = emit_mvmva_entry(g, env, 0);
		patch(to_rows, g->p);
		for (int r = 0; r < 3; r++) {
			emit(g, LH(X11, X28, 6 * r));
			emit(g, MUL(X11, X11, X8));
			emit(g, LH(X15, X28, 6 * r + 2));
			emit(g, MUL(X15, X15, X14));
			emit(g, ADD(X11, X11, X15));
			emit(g, LH(X15, X28, 6 * r + 4));
			emit(g, MUL(X15, X15, X29));
			emit(g, ADD(X11, X11, X15));
			if (sf)
				emit(g, SRAI(X11, X11, 12));
			if (tr) {
				emit(g, LW(X15, X10, 4 * r));
				/* sf = 0: the low 32 bits of the 44-bit sum */
				if (!sf)
					emit(g, SLLI(X15, X15, 12));
				emit(g, ADD(X11, X11, X15));
			}
			emit(g, SW(X11, S0, OFF(CP2D.r[25 + r])));
			if (lm)
				emit(g, SRLI(X15, X11, 15));
			else {
				emit(g, SEXT_H(X15, X11));
				emit(g, XOR(X15, X15, X11));
			}
			sat[r] = g->p;
			emit(g, BNE(X15, X0, 0));
			emit(g, SH(X11, S0, OFF(CP2D.r[9 + r])));
			back[r] = g->p;
		}
		emit(g, JALR(X0, RA, 0));
		/* Ranges not known: checked in the shared tail, then on after the
		   entry's check; out of range, the slow tail with x7 = the return
		   address of this cold stub (its body gives sf and lm) */
		for (int k = 0; k < 2; k++) {
			u8 *after = cold[k] + 4;

			patch(cold[k], g->p);
			to_fix[nfix++] = g->p;
			emit(g, JAL(X7, 0));
			emit(g, LUI(X7, SPAD_TAG));
			emit(g, JAL(X0, (s32)(after - g->p)));
		}
		/* IR r clamped to [lo, 0x7fff]; FLAG bit 24 - r (bit 31 for 24, 23) */
		for (int r = 0; r < 3; r++) {
			u8 *neg, *store;

			patch(sat[r], g->p);
			neg = g->p;
			emit(g, BLT(X11, X0, 0));
			li(g, X15, 0x7fff);
			store = g->p;
			emit(g, JAL(X0, 0));
			patch(neg, g->p);
			li(g, X15, lm ? 0 : (u32)-0x8000);
			patch(store, g->p);
			emit(g, SH(X15, S0, OFF(CP2D.r[9 + r])));
			emit(g, LW(X15, S0, OFF(CP2C.r[31])));
			emit(g, LUI(X11, (1u << (24 - r)) | (r < 2 ? 1u << 31 : 0)));
			emit(g, OR(X15, X15, X11));
			emit(g, SW(X15, S0, OFF(CP2C.r[31])));
			emit(g, JAL(X0, (s32)(back[r] - g->p)));
		}
	}
	/* The ranges the entry needs (x14): the matrix (x28) and, with a vector
	   bit, the translation (x10), as rv32rec_gte.c; then the bits are
	   known and the entry goes on (x7). x29 is kept. */
	for (unsigned k = 0; k < nfix; k++)
		patch(to_fix[k], g->p);
	range_matrix(g, X28, 0, X11, X15, X8, &fix_fail[0]);
	/* TR or BK (cv 0, 1) */
	emit(g, ANDI(X15, X14, RV32REC_GTE_VECTOR(0) | RV32REC_GTE_VECTOR(1)));
	u8 *no_vector = g->p;
	emit(g, BEQ(X15, X0, 0));
	range_vector(g, X10, 0, X11, X15, X8, &fix_fail[1]);
	patch(no_vector, g->p);
	emit(g, LW(X8, SP, KNOWN_SP));
	emit(g, OR(X8, X8, X14));
	emit(g, SW(X8, SP, KNOWN_SP));
	emit(g, JALR(X0, X7, 0));
	patch(fix_fail[0], g->p);
	patch(fix_fail[1], g->p);
	emit(g, JAL(X0, (s32)(slow - g->p)));
	/* The body bounds, as halfwords from at */
	if (!emit_over) {
		static const u8 rd[3] = { X8, X15, X8 }, to[3] = { 4, 2, 6 };

		for (int c = 0; c < 3; c++) {
			assert(body[to[c]] - at < 4096);
			write32(cut[c], SLTIU(rd[c], X7, (s32)(body[to[c]] - at) / 2));
		}
	}
}


/* DPCS with sf = 1 as gte.c: with FC known in [-2^30, 2^30) (vector 2 of
   rv32rec_gte_known, checked and set here) the first MAC step has no
   overflow and IR = FC - (C << 4), the second fits 32 bits. Registers
   outside the pool only; without the range the handler, pool saved. */
static cold_gen void emit_dpcs(struct gen *g, struct rv32rec_env *env, u32 addr, u8 *base, int lm)
{
	u32 code = 0x00080010 | (u32)lm << 10;
	u8 *cold, *ranged, *fail;

	env->dpcs[lm] = addr + (u32)(g->p - base);
	emit(g, LBU(X29, SP, KNOWN_SP + 1));
	emit(g, ANDI(X11, X29, RV32REC_GTE_VECTOR(2) >> 8));
	cold = g->p;
	emit(g, BEQ(X11, X0, 0));
	ranged = g->p;
	/* RGB FIFO; CODE2 = CODE */
	emit(g, LW(X11, S0, OFF(CP2D.r[21])));
	emit(g, LW(X28, S0, OFF(CP2D.r[22])));
	emit(g, SW(X11, S0, OFF(CP2D.r[20])));
	emit(g, SW(X28, S0, OFF(CP2D.r[21])));
	emit(g, LBU(X11, S0, OFF(CP2D.r[6]) + 3));
	emit(g, SB(X11, S0, OFF(CP2D.r[22]) + 3));
	li(g, X7, 0x7fff);
	li(g, X14, (u32)-0x8000);
	emit(g, LH(X10, S0, OFF(CP2D.r[8])));
	emit(g, ADDI(X15, X0, 0));
	for (int i = 0; i < 3; i++) {
		/* IR = FC - (C << 4) in s16, bit 24 - i */
		emit(g, LW(X28, S0, OFF(CP2C.r[21 + i])));
		emit(g, LBU(X29, S0, OFF(CP2D.r[6]) + i));
		emit(g, SLLI(X29, X29, 4));
		emit(g, SUB(X28, X28, X29));
		emit(g, MIN(X11, X28, X7));
		emit(g, MAX(X11, X11, X14));
		emit(g, XOR(X28, X11, X28));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 24 - i));
		emit(g, OR(X15, X15, X28));
		/* MAC = (IR0 IR + (C << 16)) >> 12; IR in [lo, 0x7fff], bit
		   24 - i; colour MAC >> 4 in [0, 0xff], bit 21 - i */
		emit(g, MUL(X11, X11, X10));
		emit(g, SLLI(X29, X29, 12));
		emit(g, ADD(X11, X11, X29));
		emit(g, SRAI(X11, X11, 12));
		emit(g, SW(X11, S0, OFF(CP2D.r[25 + i])));
		emit(g, MIN(X28, X11, X7));
		emit(g, MAX(X28, X28, lm ? X0 : X14));
		emit(g, SH(X28, S0, OFF(CP2D.r[9 + i])));
		emit(g, XOR(X28, X28, X11));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 24 - i));
		emit(g, OR(X15, X15, X28));
		emit(g, SRAI(X11, X11, 4));
		emit(g, SRLI(X28, X11, 8));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 21 - i));
		emit(g, OR(X15, X15, X28));
		emit(g, MAX(X11, X11, X0));
		emit(g, ADDI(X28, X0, 0xff));
		emit(g, MIN(X11, X11, X28));
		emit(g, SB(X11, S0, OFF(CP2D.r[22]) + i));
	}
	/* bit 31 from bits 24, 23 (no other bit of 30-23, 18-13 here) */
	emit(g, SRLI(X11, X15, 23));
	emit(g, SNEZ(X11, X11));
	emit(g, SLLI(X11, X11, 31));
	emit(g, OR(X15, X15, X11));
	emit(g, SW(X15, S0, OFF(CP2C.r[31])));
	emit(g, LUI(X7, SPAD_TAG));
	emit(g, JALR(X0, RA, 0));
	/* FC range not known: check it once */
	patch(cold, g->p);
	range_vector(g, S0, OFF(CP2C.r[21]), X10, X11, X7, &fail);
	emit(g, ORI(X29, X29, RV32REC_GTE_VECTOR(2) >> 8));
	emit(g, SB(X29, SP, KNOWN_SP + 1));
	emit(g, JAL(X0, (s32)(ranged - g->p)));
	/* FC out of range: the handler with the pool and ra saved */
	patch(fail, g->p);
	sp_move(g, -48);
	emit(g, SW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, SW(pool[k], SP, 4 + 4 * k));
	emit(g, ADDI(A0, S0, OFF(CP2)));
	li(g, A1, code);
	li(g, T5, env->gte_handler(code));
	c_call(g, T5);
	emit(g, LW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, LW(pool[k], SP, 4 + 4 * k));
	sp_move(g, 48);
	emit(g, JALR(X0, RA, 0));
}

/* DCPL with sf = 1 as gte.c: DPCS with m = (C IR) << 4 for C << 16 (see
   emit_dpcs()) */
static cold_gen void emit_dcpl(struct gen *g, struct rv32rec_env *env, u32 addr, u8 *base, int lm)
{
	u32 code = 0x00080029 | (u32)lm << 10;
	u8 *cold, *ranged, *fail;

	env->dcpl[lm] = addr + (u32)(g->p - base);
	emit(g, LBU(X29, SP, KNOWN_SP + 1));
	emit(g, ANDI(X11, X29, RV32REC_GTE_VECTOR(2) >> 8));
	cold = g->p;
	emit(g, BEQ(X11, X0, 0));
	ranged = g->p;
	/* RGB FIFO; CODE2 = CODE */
	emit(g, LW(X11, S0, OFF(CP2D.r[21])));
	emit(g, LW(X28, S0, OFF(CP2D.r[22])));
	emit(g, SW(X11, S0, OFF(CP2D.r[20])));
	emit(g, SW(X28, S0, OFF(CP2D.r[21])));
	emit(g, LBU(X11, S0, OFF(CP2D.r[6]) + 3));
	emit(g, SB(X11, S0, OFF(CP2D.r[22]) + 3));
	li(g, X7, 0x7fff);
	li(g, X14, (u32)-0x8000);
	emit(g, LH(X10, S0, OFF(CP2D.r[8])));
	emit(g, ADDI(X15, X0, 0));
	for (int i = 0; i < 3; i++) {
		/* m = (C IR) << 4 (32 bits); IR = ((FC << 12) - m) >> 12 =
		   FC + (-m >> 12) in s16, bit 24 - i. IR is read before its
		   write below. */
		emit(g, LW(X28, S0, OFF(CP2C.r[21 + i])));
		emit(g, LBU(X29, S0, OFF(CP2D.r[6]) + i));
		emit(g, LH(X11, S0, OFF(CP2D.r[9 + i])));
		emit(g, MUL(X29, X29, X11));
		emit(g, SLLI(X29, X29, 4));
		emit(g, SUB(X11, X0, X29));
		emit(g, SRAI(X11, X11, 12));
		emit(g, ADD(X28, X28, X11));
		emit(g, MIN(X11, X28, X7));
		emit(g, MAX(X11, X11, X14));
		emit(g, XOR(X28, X11, X28));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 24 - i));
		emit(g, OR(X15, X15, X28));
		/* MAC = (IR0 IR + m) >> 12 (in 32 bits); IR in [lo, 0x7fff],
		   bit 24 - i; colour MAC >> 4 in [0, 0xff], bit 21 - i */
		emit(g, MUL(X11, X11, X10));
		emit(g, ADD(X11, X11, X29));
		emit(g, SRAI(X11, X11, 12));
		emit(g, SW(X11, S0, OFF(CP2D.r[25 + i])));
		emit(g, MIN(X28, X11, X7));
		emit(g, MAX(X28, X28, lm ? X0 : X14));
		emit(g, SH(X28, S0, OFF(CP2D.r[9 + i])));
		emit(g, XOR(X28, X28, X11));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 24 - i));
		emit(g, OR(X15, X15, X28));
		emit(g, SRAI(X11, X11, 4));
		emit(g, SRLI(X28, X11, 8));
		emit(g, SNEZ(X28, X28));
		emit(g, SLLI(X28, X28, 21 - i));
		emit(g, OR(X15, X15, X28));
		emit(g, MAX(X11, X11, X0));
		emit(g, ADDI(X28, X0, 0xff));
		emit(g, MIN(X11, X11, X28));
		emit(g, SB(X11, S0, OFF(CP2D.r[22]) + i));
	}
	/* bit 31 from bits 24, 23 (no other bit of 30-23, 18-13 here) */
	emit(g, SRLI(X11, X15, 23));
	emit(g, SNEZ(X11, X11));
	emit(g, SLLI(X11, X11, 31));
	emit(g, OR(X15, X15, X11));
	emit(g, SW(X15, S0, OFF(CP2C.r[31])));
	emit(g, LUI(X7, SPAD_TAG));
	emit(g, JALR(X0, RA, 0));
	/* FC range not known: check it once */
	patch(cold, g->p);
	range_vector(g, S0, OFF(CP2C.r[21]), X10, X11, X7, &fail);
	emit(g, ORI(X29, X29, RV32REC_GTE_VECTOR(2) >> 8));
	emit(g, SB(X29, SP, KNOWN_SP + 1));
	emit(g, JAL(X0, (s32)(ranged - g->p)));
	/* FC out of range: the handler with the pool and ra saved */
	patch(fail, g->p);
	sp_move(g, -48);
	emit(g, SW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, SW(pool[k], SP, 4 + 4 * k));
	emit(g, ADDI(A0, S0, OFF(CP2)));
	li(g, A1, code);
	li(g, T5, env->gte_handler(code));
	c_call(g, T5);
	emit(g, LW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, LW(pool[k], SP, 4 + 4 * k));
	sp_move(g, 48);
	emit(g, JALR(X0, RA, 0));
}

/* GPF with sf = 1 as gte.c: MAC = (IR0 IR) >> 12 (s16 products fit 32
   bits). With all three MACs in [0, 4095], IR = MAC and the colours MAC >>
   4 need no limit and FLAG is 0; else, before any write, the handler
   with ra and the pool saved. */
static cold_gen void emit_gpf(struct gen *g, struct rv32rec_env *env, u32 addr, u8 *base, int lm)
{
	u32 code = 0x0008003d | (u32)lm << 10;
	static const u8 mac[3] = { X11, X28, X29 };
	u8 *slow;

	env->gpf[lm] = addr + (u32)(g->p - base);
	emit(g, LH(X10, S0, OFF(CP2D.r[8])));
	for (int i = 0; i < 3; i++) {
		emit(g, LH(mac[i], S0, OFF(CP2D.r[9 + i])));
		emit(g, MUL(mac[i], mac[i], X10));
		emit(g, SRAI(mac[i], mac[i], 12));
	}
	emit(g, OR(X14, X11, X28));
	emit(g, OR(X14, X14, X29));
	emit(g, SRLI(X14, X14, 12));
	slow = g->p;
	emit(g, BNE(X14, X0, 0));
	/* RGB FIFO; CODE2 = CODE */
	emit(g, LW(X14, S0, OFF(CP2D.r[21])));
	emit(g, LW(X15, S0, OFF(CP2D.r[22])));
	emit(g, SW(X14, S0, OFF(CP2D.r[20])));
	emit(g, SW(X15, S0, OFF(CP2D.r[21])));
	emit(g, LBU(X14, S0, OFF(CP2D.r[6]) + 3));
	emit(g, SB(X14, S0, OFF(CP2D.r[22]) + 3));
	for (int i = 0; i < 3; i++) {
		emit(g, SW(mac[i], S0, OFF(CP2D.r[25 + i])));
		emit(g, SH(mac[i], S0, OFF(CP2D.r[9 + i])));
		emit(g, SRLI(mac[i], mac[i], 4));
		emit(g, SB(mac[i], S0, OFF(CP2D.r[22]) + i));
	}
	emit(g, SW(X0, S0, OFF(CP2C.r[31])));
	emit(g, JALR(X0, RA, 0));
	/* A limit or flag: the handler */
	patch(slow, g->p);
	sp_move(g, -48);
	emit(g, SW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, SW(pool[k], SP, 4 + 4 * k));
	emit(g, ADDI(A0, S0, OFF(CP2)));
	li(g, A1, code);
	li(g, T5, env->gte_handler(code));
	c_call(g, T5);
	emit(g, LW(RA, SP, 0));
	for (unsigned k = 0; k < sizeof(pool); k++)
		emit(g, LW(pool[k], SP, 4 + 4 * k));
	sp_move(g, 48);
	emit(g, JALR(X0, RA, 0));
}

/* Read-only IRQ registers and timer 1/2 counts or timer modes. a1 keeps
   the guest address; t2 is the pending instruction count. */
static cold_gen void shared_io_read(struct gen *g, const struct rv32rec_env *env, int k)
{
	u8 *page[3], *irq, *miss[5], *mode, *done, *one;
	unsigned nm = 0;
	static const u32 pages[] = { 0x1f80, 0x9f80, 0xbf80 };

	emit(g, SRLI(T0, A1, 16));
	for (unsigned i = 0; i < 3; i++) {
		li(g, T1, pages[i]);
		page[i] = g->p;
		emit(g, BEQ(T0, T1, 0));
	}
	emit(g, JALR(X0, RA, 4));
	for (unsigned i = 0; i < 3; i++)
		patch(page[i], g->p);
	emit(g, ZEXT_H(T0, A1));
	li(g, T1, 0x1070);
	emit(g, SUB(T0, T0, T1));
	emit(g, SLTIU(T1, T0, 8));
	irq = g->p;
	emit(g, BNE(T1, X0, 0));
	if (env->rcnts) {
		emit(g, ADDI(T0, T0, 0x1070 - 0x1100));
		emit(g, SLTIU(T1, T0, 0x30));
		miss[nm++] = g->p;
		emit(g, BEQ(T1, X0, 0));
		emit(g, ANDI(T1, T0, k < 2 ? 14 : 15));
		mode = g->p;
		emit(g, BEQ(T1, X0, 0));
		emit(g, XORI(T1, T1, 4));
		miss[nm++] = g->p;
		emit(g, BNE(T1, X0, 0));
		/* A mode read clears its two reached flags. */
		emit(g, SRLI(A0, T0, 4));
		li(g, T1, sizeof(Rcnt));
		emit(g, MUL(A0, A0, T1));
		li(g, T1, env->rcnts);
		emit(g, ADD(A0, A0, T1));
		emit(g, LHU(T0, A0, offsetof(Rcnt, mode)));
		li(g, T1, 0x1800);
		emit(g, ANDN(T1, T0, T1));
		emit(g, SH(T1, A0, offsetof(Rcnt, mode)));
		emit(g, ADDI(A0, T0, 0));
		done = g->p;
		emit(g, JAL(X0, 0));
		patch(mode, g->p);
		/* Timer 0's sync modes keep their C helper. */
		emit(g, SLTIU(T1, T0, 0x10));
		miss[nm++] = g->p;
		emit(g, BNE(T1, X0, 0));
		emit(g, SRLI(A0, T0, 4));
		li(g, T1, sizeof(Rcnt));
		emit(g, MUL(A0, A0, T1));
		li(g, T1, env->rcnts);
		emit(g, ADD(A0, A0, T1));
		emit(g, ADD(T1, S3, T2));
		cycle_at_rt(g, 0);
		emit(g, LW(T1, A0, offsetof(Rcnt, cycleStart)));
		emit(g, SUB(T0, T0, T1));
		emit(g, LW(T2, A0, offsetof(Rcnt, rate)));
		emit(g, ADDI(T1, X0, 1));
		one = g->p;
		emit(g, BGEU(T1, T2, 0));
		emit(g, DIVU(T0, T0, T2));
		patch(one, g->p);
		emit(g, ZEXT_H(A0, T0));
		patch(done, g->p);
		if (k < 2) {
			emit(g, ANDI(T1, A1, 1));
			emit(g, SLLI(T1, T1, 3));
			emit(g, SRL(A0, A0, T1));
			if (k == 0) {
				emit(g, SLLI(A0, A0, 24));
				emit(g, SRAI(A0, A0, 24));
			} else
				emit(g, ANDI(A0, A0, 255));
		} else if (k == 2)
			emit(g, SEXT_H(A0, A0));
		emit(g, JALR(X0, RA, 0));
	}
	while (nm)
		patch(miss[--nm], g->p);
	emit(g, JALR(X0, RA, 4));
	patch(irq, g->p);
	li(g, T1, env->hw + 0x1070);
	emit(g, ADD(T0, T0, T1));
	emit(g, load_insn(k, 0));
	emit(g, JALR(X0, RA, 0));
}

cold_gen size_t rv32rec_shared(void *out, u32 addr, size_t room, struct rv32rec_env *env)
{
	static const u32 pages[] = { 0x1f800000, 0x9f800000, 0xbf800000 };
	/* Nothing is written past room; output that does not fit returns 0. */
	struct gen g = { .p = out, .base = out, .end = (u8 *)out + room, .rvc = env->rvc };
	size_t n;
	s32 lo = (s32)((u32)env->hw << 20) >> 20;
	u8 *b, *add[4], *zero, *cap, *store, *nb, *nb2, *cb, *set, *io[5] = { NULL };
#ifdef RV32REC_T1_TEST
	u8 *tick_store = NULL;
#endif

	sp_push = 0;
	tick_live = env->tick_live;
	/* on, q and sh share one upper part */
	assert(!(tick_live & 3));
	if (room < 2048)
		return 0;
	patch_failed = 0;
	emit_over = 0;
	/* x9 is callee-saved. x2 still points at the entry frame, including
	   the private return slot. Nested entries get their own C frame. */
	g.c_call = g.p;
	env->c_call = env->c_call0 = addr + (u32)(g.p - (u8 *)out);
	emit(&g, SW(T6, CSP, FRAME_RET));
	emit(&g, JALR(RA, T5, 0));
	emit(&g, LUI(P1, SPAD_TAG));
	emit(&g, LW(T6, CSP, FRAME_RET));
	emit(&g, JALR(X0, T6, 0));
	/* Loads and stores: the scratchpad as psxmem.c maps it; stores also
	   RAM through the write LUT, aligned, on a page with a page_code byte
	   of 0, or with code_bits, of RV32REC_PAGE_CODE for a word no block
	   reads. A hit returns to ra; other addresses return to ra + 4. */
	for (int k = 0; k < 8; k++) {
		int store = k >= 5, size = store ? 1 << (k - 5) : k < 2 ? 1 : k < 4 ? 2 : 4;
		u8 *hit[3], *miss[3];

		if (store)
			env->spad_store[k - 5] = addr + (u32)(g.p - (u8 *)out);
		else
			env->spad_load[k] = addr + (u32)(g.p - (u8 *)out);
		emit(&g, SRLI(T0, A1, 10));
		/* pages[0] is the tag in P1 */
		hit[0] = g.p;
		emit(&g, BEQ(T0, P1, 0));
		for (unsigned i = 1; i < 3; i++) {
			emit(&g, LUI(T1, pages[i] >> 10));
			hit[i] = g.p;
			emit(&g, BEQ(T0, T1, 0));
		}
		if (store) {
			s32 plo = (s32)((u32)env->page_code << 20) >> 20;

			emit(&g, SRLI(T0, A1, PSXM_SHIFT));
			emit(&g, LW(T1, S0, OFF(ptrs.memWLUT)));
			emit(&g, SH2ADD(T0, T0, T1));
			emit(&g, LW(T0, T0, 0));
			emit(&g, ADDI(T1, T0, 1));
			miss[0] = g.p;
			emit(&g, BEQ(T1, X0, 0));
			miss[1] = NULL;
			if (size > 1) {
				emit(&g, ANDI(T1, A1, size - 1));
				miss[1] = g.p;
				emit(&g, BNE(T1, X0, 0));
			}
			emit(&g, SRLI(T1, A1, 12));
			emit(&g, ANDI(T1, T1, 511));
			emit(&g, LUI(A0, (u32)env->page_code - (u32)plo));
			emit(&g, ADD(T1, T1, A0));
			emit(&g, LBU(T1, T1, plo));
			miss[2] = g.p;
			emit(&g, BNE(T1, X0, 0));
			emit(&g, ADD(T0, T0, A1));
			store_at(&g, k - 5, A2, T0, 0);
			emit(&g, ADDI(A0, X0, 0));
			emit(&g, JALR(X0, RA, 0));
			if (env->code_bits) {
				/* A page with code (no other bit): a word that no
				   block reads is written here too, unless the helper
				   would leave at once (stop or dirty already set) */
				u8 *cm[3];
				s32 slo = (s32)((u32)env->dirty << 20) >> 20;
				s32 clo = (s32)((u32)env->code_bits << 20) >> 20;

				patch(miss[2], g.p);
				miss[2] = NULL;
				emit(&g, ADDI(T1, T1, -RV32REC_PAGE_CODE));
				cm[0] = g.p;
				emit(&g, BNE(T1, X0, 0));
				emit(&g, LBU(A0, S0, OFF(stop)));
				emit(&g, LUI(T1, (u32)env->dirty - (u32)slo));
				emit(&g, LBU(T1, T1, slo));
				emit(&g, OR(A0, A0, T1));
				cm[1] = g.p;
				emit(&g, BNE(A0, X0, 0));
				/* code_bits[(a & 0x1fffff) >> 7] >> (a >> 2) & 1 */
				emit(&g, SLLI(T1, A1, 11));
				emit(&g, SRLI(T1, T1, 18));
				emit(&g, LUI(A0, (u32)env->code_bits - (u32)clo));
				emit(&g, SH2ADD(T1, T1, A0));
				emit(&g, LW(T1, T1, clo));
				emit(&g, SRLI(A0, A1, 2));
				emit(&g, SRL(T1, T1, A0));
				emit(&g, ANDI(T1, T1, 1));
				cm[2] = g.p;
				emit(&g, BNE(T1, X0, 0));
				emit(&g, ADD(T0, T0, A1));
				store_at(&g, k - 5, A2, T0, 0);
				emit(&g, ADDI(A0, X0, 0));
				emit(&g, JALR(X0, RA, 0));
				for (unsigned i = 0; i < 3; i++)
					patch(cm[i], g.p);
			}
			for (unsigned i = 0; i < 3; i++)
				if (miss[i])
					patch(miss[i], g.p);
		}
		/* Signed byte and halfword I/O reads keep the helper. */
		if (store || k == 0 || k == 2)
			emit(&g, JALR(X0, RA, 4));
		else if (env->io_read[k]) {
			/* The I/O reads follow the first routines only. */
			s32 ilo = (s32)((u32)env->io_read[k] << 20) >> 20;

			emit32(&g, LUI(T1, (u32)env->io_read[k] - (u32)ilo));
			emit32(&g, JALR(X0, T1, ilo));
		} else {
			/* The same size, set at the end */
			io[k] = g.p;
			emit32(&g, NOP);
			emit32(&g, NOP);
		}
		for (unsigned i = 0; i < 3; i++)
			patch(hit[i], g.p);
		emit(&g, ANDI(T0, A1, 0x400 - size));
		emit(&g, LUI(T1, (u32)env->hw - (u32)lo));
		emit(&g, ADD(T0, T0, T1));
		if (!store)
			emit(&g, load_insn(k, lo));
		else {
			emit(&g, size == 1 ? SB(A2, T0, lo) : size == 2 ? SH(A2, T0, lo) : SW(A2, T0, lo));
			/* No exit after the store */
			emit(&g, ADDI(A0, X0, 0));
		}
		emit(&g, JALR(X0, RA, 0));
	}
	/* The GTE stall checks with t0 instructions still to add. At busy -
	   now <= 44, the stall's cycles go to the cycle count as in
	   stall_add, so now becomes busy. Then busy = now (COP2 transfers, as
	   gteCheckStall(0) sets it) or now + x28 (commands). [0] computes now
	   in 32 bits (RV32REC_STEP32), [1] in 64. */
	for (int wide = 0; wide < 2; wide++)
		for (int cmd = 0; cmd < 2; cmd++) {
			*(cmd ? &env->stall_cmd_at[wide] : &env->stall_at[wide])
				= addr + (u32)(g.p - (u8 *)out);
			emit(&g, ADD(T1, S3, T0));
			/* Ticks only with the 32-bit routines */
			if (wide)
				cycle_at(&g);
			else
				cycle_at_rt(&g, 1);
			emit(&g, LW(T1, S0, OFF(gteBusyCycle)));
			emit(&g, SUB(T1, T1, T0));
			emit(&g, SLTIU(T2, T1, 45));
			b = g.p;
			emit(&g, BEQ(T2, X0, 0));
			/* A stall: t1 cycles; busy stays for transfers */
			if (cmd) {
				emit(&g, ADD(T0, T0, T1));
				emit(&g, ADD(T0, T0, A2));
				emit(&g, SW(T0, S0, OFF(gteBusyCycle)));
			}
			add[2 * wide + cmd] = g.p;
			emit(&g, JAL(X0, 0));
			patch(b, g.p);
			if (cmd)
				emit(&g, ADD(T0, T0, A2));
			emit(&g, SW(T0, S0, OFF(gteBusyCycle)));
			emit(&g, JALR(X0, RA, 0));
		}
	/* stall_add: adds t1 cycles to the cycle count; s4 and *budget become
	   budget() of the new count. A budget of 0 (a callback, or an event
	   due) stays 0. */
	env->stall_add = addr + (u32)(g.p - (u8 *)out);
	for (unsigned k = 0; k < 4; k++)
		patch(add[k], g.p);
	/* Tick mode adds the stall to s3 and keeps the same budget. */
	if (tick_live
#ifdef RV32REC_T1_TEST
	    && env->tick_adds
#endif
	    ) {
		b = tick_test(&g, T0);
		emit(&g, LBU(T0, T2, tick_lo(offsetof(struct rv32rec_tick, sh))));
		emit(&g, SLL(T1, T1, T0));
		emit(&g, ADD(S3, S3, T1));
		emit(&g, JALR(X0, RA, 0));
		patch(b, g.p);
	}
	emit(&g, LW(T2, S0, OFF(cycle)));
	emit(&g, ADD(T2, T2, T1));
	emit(&g, SW(T2, S0, OFF(cycle)));
	b = g.p;
	emit(&g, BEQ(S4, X0, 0));
	emit(&g, LW(T0, S0, OFF(next_interupt)));
	emit(&g, SUB(T0, T0, T2));
	zero = g.p;
	emit(&g, BGE(X0, T0, 0));
	/* Above the cap s4 and *budget stay: they are budget() of the count
	   before, which was above the cap too (same subCycle and step). */
	li(&g, T1, RV32REC_BUDGET_CYCLES);
	cap = g.p;
	emit(&g, BLT(T1, T0, 0));
#ifdef RV32REC_T1_TEST
	/* The test mode that adds stalls to cycle sets the tick budget here. */
	if (tick_live && !env->tick_adds) {
		u8 *off = tick_test(&g, T1);

		emit(&g, LBU(T1, T2, tick_lo(offsetof(struct rv32rec_tick, sh))));
		emit(&g, SLL(S4, T0, T1));
		tick_store = g.p;
		emit(&g, JAL(X0, 0));
		patch(off, g.p);
	}
#endif
	/* The smallest n with subCycle + n * step >= d << 16 */
	emit(&g, SLLI(T0, T0, 16));
	emit(&g, LW(T1, S0, OFF(subCycle)));
	emit(&g, SUB(T0, T0, T1));
	emit(&g, LW(T1, S0, OFF(subCycleStep)));
	emit(&g, ADD(T0, T0, T1));
	emit(&g, ADDI(T0, T0, -1));
	emit(&g, DIVU(S4, T0, T1));
#ifdef RV32REC_T1_TEST
	if (tick_store)
		patch(tick_store, g.p);
#endif
	store = g.p;
	emit(&g, JAL(X0, 0));
	patch(zero, g.p);
	emit(&g, ADDI(S4, X0, 0));
	patch(store, g.p);
	li(&g, T0, env->budget);
	emit(&g, SW(S4, T0, 0));
	patch(cap, g.p);
	if (env->cb) {
		emit(&g, JALR(X0, RA, 0));
		/* A callback leaves at the next unit boundary. */
		patch(b, g.p);
		li(&g, T0, env->cb + offsetof(struct rv32rec_cb, budget));
		emit(&g, SW(X0, T0, 0));
	} else
		patch(b, g.p);
	emit(&g, JALR(X0, RA, 0));
	env->rtps = 0;
	memset(env->mvmva, 0, sizeof(env->mvmva));
	memset(env->rtpt, 0, sizeof(env->rtpt));
	if (env->gte_rtps && env->gte_handler && env->gte_divtab) {
		env->rtps = addr + (u32)(g.p - (u8 *)out);
		emit_rtps(&g, env);
		emit_rtpt(&g, env, addr, out, 0);
		emit_rtpt(&g, env, addr, out, 1);
	}
	/* Matrix and colour routines use scalar instructions only. */
	if (env->gte_handler)
		emit_mvmva(&g, env, addr, out);
	/* NCLIP: MAC0 = SX0 (SY1 - SY2) + SX1 (SY2 - SY0) + SX2 (SY0 - SY1),
	   each product in s32. The sum is 4 t + 0..9 with t the sum of the
	   products >> 2, so for -2^28 <= t < 2^28 it fits s32: MAC0 is the
	   wrapped sum and FLAG 0. Otherwise gte.c's handler runs, with ra
	   and the pool registers saved. */
	env->nclip = 0;
	if (env->gte_handler) {
		static const u8 saved[] = { RA, T3, T4, T5, T6, A4, A5, A6, A7 };

		env->nclip = addr + (u32)(g.p - (u8 *)out);
		emit(&g, LH(T0, S0, OFF(CP2D.r[12])));
		emit(&g, LH(T1, S0, OFF(CP2D.r[12]) + 2));
		emit(&g, LH(T2, S0, OFF(CP2D.r[13])));
		emit(&g, LH(A0, S0, OFF(CP2D.r[13]) + 2));
		emit(&g, LH(A1, S0, OFF(CP2D.r[14])));
		emit(&g, LH(A2, S0, OFF(CP2D.r[14]) + 2));
		emit(&g, SUB(A3, A0, A2));
		emit(&g, MUL(A3, T0, A3));
		emit(&g, SUB(T0, A2, T1));
		emit(&g, MUL(T0, T2, T0));
		emit(&g, SUB(T2, T1, A0));
		emit(&g, MUL(T2, A1, T2));
		emit(&g, SRAI(T1, A3, 2));
		emit(&g, SRAI(A0, T0, 2));
		emit(&g, ADD(T1, T1, A0));
		emit(&g, SRAI(A0, T2, 2));
		emit(&g, ADD(T1, T1, A0));
		emit(&g, SLLI(A0, T1, 3));
		emit(&g, SRAI(A0, A0, 3));
		b = g.p;
		emit(&g, BNE(A0, T1, 0));
		emit(&g, ADD(A3, A3, T0));
		emit(&g, ADD(A3, A3, T2));
		emit(&g, SW(A3, S0, OFF(CP2D.r[24])));
		emit(&g, SW(X0, S0, OFF(CP2C.r[31])));
		emit(&g, JALR(X0, RA, 0));
		patch(b, g.p);
		sp_move(&g, -48);
		for (unsigned k = 0; k < sizeof(saved); k++)
			emit(&g, SW(saved[k], SP, 4 * k));
		emit(&g, ADDI(A1, X0, 0x06));
		emit(&g, ADDI(A0, S0, OFF(CP2)));
		li(&g, T0, env->gte_handler(0x06));
		c_call(&g, T0);
		for (unsigned k = 0; k < sizeof(saved); k++)
			emit(&g, LW(saved[k], SP, 4 * k));
		sp_move(&g, 48);
		emit(&g, JALR(X0, RA, 0));
	}
	/* busy_set: t1 = n | lat << 8; gteBusyCycle = the cycle at n
	   instructions pending + lat, as busy_emit(), then the frame flag.
	   busy_set - 8 returns first when the flag is set. busy holds lat
	   meanwhile. */
	emit32(&g, LW(T0, SP, FRAME_BZ));
	set = g.p;
	emit32(&g, BNE(T0, X0, 0));
	env->busy_set = addr + (u32)(g.p - (u8 *)out);
	/* With tick_live: t1 = n | lat << 16, n in s3's unit */
	if (tick_live) {
		emit(&g, SRLI(T2, T1, 16));
		emit(&g, SW(T2, S0, OFF(gteBusyCycle)));
		emit(&g, ZEXT_H(T1, T1));
	} else {
		emit(&g, SRLI(T2, T1, 8));
		emit(&g, SW(T2, S0, OFF(gteBusyCycle)));
		emit(&g, ANDI(T1, T1, 255));
	}
	emit(&g, ADD(T1, S3, T1));
	cycle_at_rt(&g, 0);
	emit(&g, LW(T1, S0, OFF(gteBusyCycle)));
	emit(&g, ADD(T0, T0, T1));
	emit(&g, SW(T0, S0, OFF(gteBusyCycle)));
	emit(&g, ADDI(T0, X0, 1));
	emit(&g, SW(T0, SP, FRAME_BZ));
	patch(set, g.p);
	emit(&g, JALR(X0, RA, 0));
	/* img_find: t0 = a guest address, t1 = 0x200000 - a span. With t0 ..
	   t0 + span - 1 in one 2 MiB RAM image (segments 0, 4 and 5, 8 MiB
	   each): t2 = ram - the image start, back to ra + 4; else back to
	   ra. Uses t1. */
	env->img_find = 0;
	if (env->img) {
		u8 *ok, *no[3];

		env->img_find = addr + (u32)(g.p - (u8 *)out);
		emit(&g, SRLI(T2, T0, 29));
		ok = g.p;
		emit(&g, BEQ(T2, X0, 0));
		emit(&g, ADDI(T2, T2, -4));
		emit(&g, SLTIU(T2, T2, 2));
		no[0] = g.p;
		emit(&g, BEQ(T2, X0, 0));
		patch(ok, g.p);
		emit(&g, SLLI(T2, T0, 3));
		emit(&g, SRLI(T2, T2, 26));
		no[1] = g.p;
		emit(&g, BNE(T2, X0, 0));
		emit(&g, SLLI(T2, T0, 11));
		emit(&g, SRLI(T2, T2, 11));
		no[2] = g.p;
		emit(&g, BLTU(T1, T2, 0));
		emit(&g, SUB(T2, T0, T2));
		li(&g, T1, env->ram);
		emit(&g, SUB(T2, T1, T2));
		emit(&g, JALR(X0, RA, 4));
		for (unsigned k = 0; k < 3; k++)
			patch(no[k], g.p);
		emit(&g, JALR(X0, RA, 0));
	}
	/* guard_fail: t0 = the access pc, t1 = the block pc */
	if (env->t1_fail) {
		env->guard_fail = addr + (u32)(g.p - (u8 *)out);
		li(&g, T2, env->t1_fail);
		emit(&g, SW(T1, T2, 0));
		emit(&g, SW(T0, T2, 4));
		emit(&g, SW(T0, S0, OFF(pc)));
		emit(&g, ADDI(A0, X0, RET(GUARD, 0)));
		dispatcher_exit(&g);
	} else
		env->guard_fail = 0;
	/* slow_build, entered from a stub with t0 = the stub entry + 4: builds
	   its slow path and goes on there. Keeps every register but t0. */
	env->slow_build = addr + (u32)(g.p - (u8 *)out);
	sp_move(&g, -BUILD_FRAME_SIZE);
	for (unsigned k = 0; k < sizeof(build_saved); k++)
		emit(&g, SW(build_saved[k], SP, 4 * k));
	emit(&g, SW(T0, SP, BUILD_FRAME_SIZE - 4));
	emit(&g, ADDI(A0, T0, 0));
	emit(&g, ADDI(A1, SP, 0));
	li(&g, T0, env->slow_build_fn);
	c_call(&g, T0);
	emit(&g, ADDI(T0, A0, 0));
	b = g.p;
	emit(&g, BEQ(T0, X0, 0));
	for (unsigned k = 0; k < sizeof(build_saved); k++)
		emit(&g, LW(build_saved[k], SP, 4 * k));
	sp_move(&g, BUILD_FRAME_SIZE);
	emit(&g, JALR(X0, T0, 0));
	/* No path: the frame is still pushed here. */
	sp_push += BUILD_FRAME_SIZE;
	/* No path: leave before the access with the instructions pending
	   there (the descriptor's byte 4); the dispatcher runs the access
	   as a request. A pending GTE busy cycle is stored first, unless
	   the flag in the entry frame says a slow path stored it. */
	patch(b, g.p);
	emit(&g, LW(A4, SP, BUILD_FRAME_SIZE - 4));
	emit(&g, LBU(T1, A4, RV32REC_STUB_BYTES - 4 + 3));
	emit(&g, ANDI(T1, T1, 1 << 6));
	nb = g.p;
	emit(&g, BEQ(T1, X0, 0));
	emit(&g, LBU(A3, A4, RV32REC_STUB_BYTES - 4 + DESC_BUSY + 1));
	emit(&g, SRLI(T1, A3, 7));
	cb = g.p;
	emit(&g, BEQ(T1, X0, 0));
	emit(&g, LW(T1, SP, FRAME_BZ));
	nb2 = g.p;
	emit(&g, BNE(T1, X0, 0));
	patch(cb, g.p);
	emit(&g, ANDI(A3, A3, 127));
	emit(&g, LBU(T1, A4, RV32REC_STUB_BYTES - 4 + DESC_BUSY));
	/* The descriptor counts instructions: st ticks each (1 off) */
	if (tick_live) {
		tick_st(&g, T2);
		emit(&g, MUL(T1, T1, T2));
	}
	emit(&g, ADD(T1, S3, T1));
	cycle_at_rt(&g, 0);
	emit(&g, ADD(T0, T0, A3));
	emit(&g, SW(T0, S0, OFF(gteBusyCycle)));
	patch(nb, g.p);
	patch(nb2, g.p);
	emit(&g, LBU(T0, A4, RV32REC_STUB_BYTES));
	if (tick_live) {
		tick_st(&g, T2);
		emit(&g, MUL(T0, T0, T2));
	}
	for (unsigned k = 0; k < sizeof(build_saved); k++)
		emit(&g, LW(build_saved[k], SP, 4 * k));
	sp_move(&g, BUILD_FRAME_SIZE);
	emit(&g, ADD(S3, S3, T0));
	exit_now(&g, RET(EXEC, 0));
	/* exit_tail: pc = the word at ra, a0 = the exit code, the exit
	   sequence (exit_slot()) */
	for (int k = 0; k < 2; k++) {
		env->exit_tail[k] = addr + (u32)(g.p - (u8 *)out);
		emit(&g, LW(T0, RA, 0));
		emit(&g, SW(T0, S0, OFF(pc)));
		emit(&g, ADDI(A0, X0, k ? RET(CUT, 0) : RET(BRANCH, 1)));
		dispatcher_exit(&g);
	}
	/* The block lookup of JR and JALR (RV32_CALL_JLOOK): t1 = the check
	   entry, or 0 */
	{
		u8 *miss[6];
		unsigned n;

		env->jlook = addr + (u32)(g.p - (u8 *)out);
		n = jlook_body(&g, env, miss, 1);
		emit(&g, JALR(X0, RA, 0));
		while (n)
			patch(miss[--n], g.p);
		emit(&g, ADDI(T1, X0, 0));
		emit(&g, JALR(X0, RA, 0));
	}
	/* One set of I/O reads, after the first routines; copies jump here. */
	for (int k = 0; k < 5; k++) {
		u32 at;
		s32 ilo;

		if (!io[k])
			continue;
		at = addr + (u32)(g.p - (u8 *)out);
		ilo = (s32)(at << 20) >> 20;
		if (io[k] + 8 <= g.end) {
			write32(io[k], LUI(T1, at - (u32)ilo));
			write32(io[k] + 4, JALR(X0, T1, ilo));
		}
		shared_io_read(&g, env, k);
		env->io_read[k] = at;
	}
	/* DPCS after the routines of the first call only (the region copies
	   end before it; sites call this one copy) */
	if (!env->shared_size) {
		memset(env->dpcs, 0, sizeof(env->dpcs));
		if (env->gte_handler)
			emit_dpcs(&g, env, addr, out, 0);
		memset(env->dcpl, 0, sizeof(env->dcpl));
		if (env->gte_handler
#ifdef RV32REC_T1_TEST
		    && env->gte_dcpl
#endif
		    ) {
			emit_dcpl(&g, env, addr, out, 0);
			emit_dcpl(&g, env, addr, out, 1);
		}
		memset(env->gpf, 0, sizeof(env->gpf));
		if (env->gte_handler
#ifdef RV32REC_T1_TEST
		    && env->gte_gpf
#endif
		    ) {
			emit_gpf(&g, env, addr, out, 0);
			emit_gpf(&g, env, addr, out, 1);
		}
	}
	assert(!sp_push);
	n = patch_failed || emit_over ? 0 : g.p - (u8 *)out;
	emit_over = 0;
	return n;
}
