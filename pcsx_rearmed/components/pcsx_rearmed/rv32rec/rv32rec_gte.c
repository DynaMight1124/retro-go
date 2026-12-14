/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* GTE handlers for generated code: RTPS, RTPT, NCCS and NCCT with sf = 1,
   and MVMVA with the rotation, light or colour matrix and translation TR,
   BK or none. They set the same registers and FLAG as gte.c.
   With every matrix entry in [-2^14, 2^14) and the translation in
   [-2^30, 2^30), a row of three products sums in 32 bits and no MAC
   overflow flag can be set. Other values run the gte.c handler. The
   ranges found are kept in rv32rec_gte_known until a write clears it. */

#include "../include/compiler_features.h"
#include "rv32rec.h"
#include "rv32rec_gte.h"
#include "../libpcsxcore/gte_divider.h"

#ifdef RV32REC_GTE_CHECK
#include <stdlib.h>
#endif

#define D(n)	(regs->CP2D.p[n])
#define C(n)	(regs->CP2C.p[n])
#define CS(n)	((s32)regs->CP2C.r[n])

/* With PCSX_CPU0_STACK_REGS the board places these after psxRegs. */
#ifndef PCSX_CPU0_STACK_REGS
u32 rv32rec_gte_known;
u32 rv32rec_gte_unr = RV32REC_GTE_UNR;
#endif

#ifdef ESP_PLATFORM
#include "esp_attr.h"

/* Read only when a PIE function returns: PSRAM */
EXT_RAM_BSS_ATTR void *rv32rec_gte_task;
#else
void *rv32rec_gte_task, *rv32rec_gte_self;
int rv32rec_gte_core;
#endif

#define KR	RV32REC_GTE_MATRIX(0)
#define KT	RV32REC_GTE_VECTOR(0)

void rv32rec_gte_ctc2(int reg)
{
	rv32rec_gte_known &= ~rv32rec_gte_group(reg);
}

#ifdef RV32REC_STATS
u32 rv32rec_gte_slow, rv32rec_gte_checks;
#define SLOW()	(rv32rec_gte_slow++)
#define CHECKED()	(rv32rec_gte_checks++)
#else
#define SLOW()	((void)0)
#define CHECKED()	((void)0)
#endif

static inline s32 lim(u32 *flags, s32 v, s32 max, s32 min, u32 flag)
{
	s32 r = v > max ? max : v < min ? min : v;

	if (r != v)
		*flags |= flag;
	return r;
}

/* lim() without a branch, for the projection: a clamp is rare per value
   but not per command */
static inline s32 lim_nb(u32 *flags, s32 v, s32 max, s32 min, u32 flag)
{
	s32 r = v < max ? v : max;

	r = r > min ? r : min;
	*flags |= flag & -(u32)(r != v);
	return r;
}

/* The matrix in w[0..4] has all entries in [-2^14, 2^14). */
static inline int matrix_small(const u32 *w)
{
	u32 a = (w[0] ^ w[0] << 1) | (w[1] ^ w[1] << 1) | (w[2] ^ w[2] << 1)
		| (w[3] ^ w[3] << 1);
	u32 b = w[4] << 16;

	return !((a & 0x80008000u) | ((b ^ b << 1) & 0x80000000u));
}

static inline int vector_small(s32 x, s32 y, s32 z)
{
	return !((((u32)x + 0x40000000u) | ((u32)y + 0x40000000u)
		| ((u32)z + 0x40000000u)) >> 31);
}

/* Checks the matrices and vectors of need (rv32rec_gte_known bits) that
   are not known yet, and records those in range; nonzero when all are. */
static inline __attribute__((always_inline)) int check_ranges(const psxCP2Regs *regs, u32 need)
{
	u32 miss = need & ~rv32rec_gte_known;

	CHECKED();
	for (int s = 0; s < 3; s++) {
		const u32 *w = &regs->CP2C.r[8 * s];

		if ((miss & RV32REC_GTE_MATRIX(s) && !matrix_small(w))
				|| (miss & RV32REC_GTE_VECTOR(s) && !vector_small(w[5], w[6], w[7])))
			return 0;
	}
	rv32rec_gte_known |= miss;
	return 1;
}

/* Known ranges must still hold: a missed clear shows here. */
static inline void verify_known(const psxCP2Regs *regs, u32 need)
{
#ifdef RV32REC_GTE_CHECK
	u32 known = need & rv32rec_gte_known;

	for (int s = 0; s < 3; s++) {
		const u32 *w = &regs->CP2C.r[8 * s];

		if ((known & RV32REC_GTE_MATRIX(s) && !matrix_small(w))
				|| (known & RV32REC_GTE_VECTOR(s) && !vector_small(w[5], w[6], w[7])))
			abort();
	}
#endif
}

static inline __attribute__((always_inline)) int in_range(const psxCP2Regs *regs, u32 need)
{
	verify_known(regs, need);
	return (need & ~rv32rec_gte_known) == 0 || check_ranges(regs, need);
}

static inline u32 final_flag(u32 flags)
{
	return flags | (flags & 0x7f87e000u ? 1u << 31 : 0);
}

/* gte.c divide() with gte_divider.c DIVIDE() */
static inline s32 divide(u32 *flags, u32 h, u32 sz3)
{
	if (h < sz3 * 2) {
		int shift = __builtin_clz(sz3) - 16;
		int nd = sz3 << shift;
		int seed = gte_divider_table[((nd ^ 0x8000) + 0x40) >> 7] + 0x101;
		int err = ((0x80 - seed * nd) >> 8) & 0x1ffff;
		u32 rec = (seed * err + 0x80) >> 8;
		s32 r = ((u64)rec * (h << shift) + 0x8000) >> 16;

		return r >= 0x1ffff ? 0x1ffff : r;
	}
	*flags |= 1u << 17;
	return 0x1ffff;
}

/* MAC0 overflow: bit 16 above, bit 15 below */
static inline s64 mac0_flags(u32 *flags, s64 a)
{
	if (a != (s32)a)
		*flags |= 1u << (16 + (a >> 63));
	return a;
}

struct rt {
	s32 r11, r12, r13, r21, r22, r23, r31, r32, r33;
	s32 trx, try, trz, ofx, ofy;
	u32 h;
};

struct rt_out {
	s32 mac1, mac2, mac3, ir1, ir2, sz3, q, sx, sy;
};

static inline __attribute__((always_inline)) int rt_load(const psxCP2Regs *regs, struct rt *m)
{
	if (!in_range(regs, KR | KT))
		return 0;
	m->trx = CS(5);
	m->try = CS(6);
	m->trz = CS(7);
	m->r11 = C(0).sw.l; m->r12 = C(0).sw.h; m->r13 = C(1).sw.l;
	m->r21 = C(1).sw.h; m->r22 = C(2).sw.l; m->r23 = C(2).sw.h;
	m->r31 = C(3).sw.l; m->r32 = C(3).sw.h; m->r33 = C(4).sw.l;
	m->ofx = CS(24);
	m->ofy = CS(25);
	m->h = C(26).w.l;
	return 1;
}

/* One vertex with sf = 1 */
static inline __attribute__((always_inline)) void rt_vertex(const struct rt *m, struct rt_out *o, u32 *flags,
	s32 vx, s32 vy, s32 vz, s32 lo)
{
	s64 a;

	o->mac1 = m->trx + ((m->r11 * vx + m->r12 * vy + m->r13 * vz) >> 12);
	o->mac2 = m->try + ((m->r21 * vx + m->r22 * vy + m->r23 * vz) >> 12);
	o->mac3 = m->trz + ((m->r31 * vx + m->r32 * vy + m->r33 * vz) >> 12);
	o->ir1 = lim_nb(flags, o->mac1, 0x7fff, lo, 1u << 24);
	o->ir2 = lim_nb(flags, o->mac2, 0x7fff, lo, 1u << 23);
	/* IR3's flag takes the lm = 0 range */
	if (o->mac3 != (s16)o->mac3)
		*flags |= 1u << 22;
	o->sz3 = lim_nb(flags, o->mac3, 0xffff, 0, 1u << 18);
	o->q = divide(flags, m->h, o->sz3);
	/* With Q < 2^16, IR * Q fits 32 bits; when the add does not overflow
	   either, MAC0 is in range and sets no flag. */
	s32 ax, ay;

	if (o->q <= 0xffff && !__builtin_add_overflow(m->ofx, o->ir1 * o->q, &ax)
			&& !__builtin_add_overflow(m->ofy, o->ir2 * o->q, &ay)) {
		o->sx = lim_nb(flags, ax >> 16, 0x3ff, -0x400, 1u << 14);
		o->sy = lim_nb(flags, ay >> 16, 0x3ff, -0x400, 1u << 13);
		return;
	}
	a = mac0_flags(flags, m->ofx + (s64)o->ir1 * o->q);
	o->sx = lim_nb(flags, (s32)(a >> 16), 0x3ff, -0x400, 1u << 14);
	a = mac0_flags(flags, m->ofy + (s64)o->ir2 * o->q);
	o->sy = lim_nb(flags, (s32)(a >> 16), 0x3ff, -0x400, 1u << 13);
}

static inline __attribute__((always_inline)) void rt_end(psxCP2Regs *regs, const struct rt_out *o, u32 flags, s32 lo)
{
	s32 m0;
	s64 mac0;

	/* DQA * Q fits 32 bits as IR * Q in rt_vertex() */
	if (o->q <= 0xffff && !__builtin_add_overflow(CS(28), C(27).sw.l * o->q, &m0))
		mac0 = m0;
	else
		mac0 = mac0_flags(&flags, CS(28) + (s64)C(27).sw.l * o->q);

	regs->CP2D.r[25] = o->mac1;
	regs->CP2D.r[26] = o->mac2;
	regs->CP2D.r[27] = o->mac3;
	D(9).sw.l = o->ir1;
	D(10).sw.l = o->ir2;
	D(11).sw.l = o->mac3 > 0x7fff ? 0x7fff : o->mac3 < lo ? lo : o->mac3;
	regs->CP2D.r[24] = (s32)mac0;
	D(8).sw.l = lim_nb(&flags, (s32)(mac0 >> 12), 0x1000, 0, 1u << 12);
	regs->CP2C.r[31] = final_flag(flags);
}

static inline __attribute__((always_inline)) void rtps(psxCP2Regs *regs, u32 code, s32 lo)
{
	struct rt m;
	struct rt_out o;
	u32 flags = 0;

	if (!rt_load(regs, &m)) {
		SLOW();
		gteGetHandler(code)(regs, code);
		return;
	}
	rt_vertex(&m, &o, &flags, D(0).sw.l, D(0).sw.h, D(1).sw.l, lo);
	D(16).w.l = D(17).w.l;
	D(17).w.l = D(18).w.l;
	D(18).w.l = D(19).w.l;
	D(19).w.l = o.sz3;
	regs->CP2D.r[12] = regs->CP2D.r[13];
	regs->CP2D.r[13] = regs->CP2D.r[14];
	D(14).sw.l = o.sx;
	D(14).sw.h = o.sy;
	rt_end(regs, &o, flags, lo);
}

static inline __attribute__((always_inline)) void rtpt(psxCP2Regs *regs, u32 code, s32 lo)
{
	struct rt m;
	struct rt_out o;
	u32 flags = 0;

	if (!rt_load(regs, &m)) {
		SLOW();
		gteGetHandler(code)(regs, code);
		return;
	}
	D(16).w.l = D(19).w.l;
	rt_vertex(&m, &o, &flags, D(0).sw.l, D(0).sw.h, D(1).sw.l, lo);
	D(17).w.l = o.sz3;
	D(12).sw.l = o.sx;
	D(12).sw.h = o.sy;
	rt_vertex(&m, &o, &flags, D(2).sw.l, D(2).sw.h, D(3).sw.l, lo);
	D(18).w.l = o.sz3;
	D(13).sw.l = o.sx;
	D(13).sw.h = o.sy;
	rt_vertex(&m, &o, &flags, D(4).sw.l, D(4).sw.h, D(5).sw.l, lo);
	D(19).w.l = o.sz3;
	D(14).sw.l = o.sx;
	D(14).sw.h = o.sy;
	rt_end(regs, &o, flags, lo);
}

static void rtps_lm0(psxCP2Regs *regs, u32 code) { rtps(regs, code, -0x8000); }
static void rtps_lm1(psxCP2Regs *regs, u32 code) { rtps(regs, code, 0); }
static void rtpt_lm0(psxCP2Regs *regs, u32 code) { rtpt(regs, code, -0x8000); }
static void rtpt_lm1(psxCP2Regs *regs, u32 code) { rtpt(regs, code, 0); }

/* MVMVA with matrix 0..2 and translation TR, BK or none. The matrix,
   V0..V2 and TR/BK come from the command; v3 selects IR1..IR3 and cv3
   no translation. */
static inline __attribute__((always_inline)) void mvmva(psxCP2Regs *regs, u32 code, int v3, int cv3,
	int sf, int lm, int nf)
{
	s32 vx, vy, vz, t1 = 0, t2 = 0, t3 = 0, p1, p2, p3, mac1, mac2, mac3;
	s32 lo = lm ? 0 : -0x8000;
	int m = code >> 14 & 0x18;
	const PAIR *mx = &regs->CP2C.p[m];
	const PAIR *vp = &regs->CP2D.p[code >> 14 & 6];
	const s32 *cv = (const s32 *)&regs->CP2C.r[(code >> 10 & 0x18) + 5];
	u32 flags = 0;

	if (!in_range(regs, RV32REC_GTE_MATRIX(m >> 3)
			| (cv3 ? 0 : RV32REC_GTE_VECTOR(code >> 13 & 3)))) {
		SLOW();
		(nf ? gteGetHandler_nf(code) : gteGetHandler(code))(regs, code);
		return;
	}
	if (!cv3) {
		t1 = cv[0];
		t2 = cv[1];
		t3 = cv[2];
	}
	if (v3) {
		vx = D(9).sw.l;
		vy = D(10).sw.l;
		vz = D(11).sw.l;
	} else {
		vx = vp[0].sw.l;
		vy = vp[0].sw.h;
		vz = vp[1].sw.l;
	}
	p1 = mx[0].sw.l * vx + mx[0].sw.h * vy + mx[1].sw.l * vz;
	p2 = mx[1].sw.h * vx + mx[2].sw.l * vy + mx[2].sw.h * vz;
	p3 = mx[3].sw.l * vx + mx[3].sw.h * vy + mx[4].sw.l * vz;
	if (sf) {
		mac1 = t1 + (p1 >> 12);
		mac2 = t2 + (p2 >> 12);
		mac3 = t3 + (p3 >> 12);
	} else {
		/* The low 32 bits of the 44-bit sums */
		mac1 = (u32)t1 * 4096 + (u32)p1;
		mac2 = (u32)t2 * 4096 + (u32)p2;
		mac3 = (u32)t3 * 4096 + (u32)p3;
	}
	regs->CP2D.r[25] = mac1;
	regs->CP2D.r[26] = mac2;
	regs->CP2D.r[27] = mac3;
	D(9).sw.l = lim(&flags, mac1, 0x7fff, lo, 1u << 24);
	D(10).sw.l = lim(&flags, mac2, 0x7fff, lo, 1u << 23);
	D(11).sw.l = lim(&flags, mac3, 0x7fff, lo, 1u << 22);
	if (!nf)
		regs->CP2C.r[31] = final_flag(flags);
}

/* The _nf forms do not compute FLAG: it is left as it was, or 0 through
   gte_nf.c when the ranges are out. They are only for commands whose
   FLAG generated code does not read before another command writes it. */
#define MV(v3, cv3, sf, lm) \
static void mvmva_##v3##cv3##sf##lm(psxCP2Regs *regs, u32 code) \
{ \
	mvmva(regs, code, v3, cv3, sf, lm, 0); \
} \
static void mvmva_nf_##v3##cv3##sf##lm(psxCP2Regs *regs, u32 code) \
{ \
	mvmva(regs, code, v3, cv3, sf, lm, 1); \
}
#define MV_LM(v3, cv3, sf)	MV(v3, cv3, sf, 0) MV(v3, cv3, sf, 1)
#define MV_SF(v3, cv3)		MV_LM(v3, cv3, 0) MV_LM(v3, cv3, 1)
MV_SF(0, 0) MV_SF(0, 1) MV_SF(1, 0) MV_SF(1, 1)

/* One vertex of NCCS/NCCT with sf = 1, written to RGB slot o: the light
   matrix, then the colour matrix with BK, then RGBC. The MAC and IR
   registers take the last vertex. */
static inline __attribute__((always_inline)) void ncc_vertex(psxCP2Regs *regs, u32 *flags, s32 vx, s32 vy,
	s32 vz, s32 lo, int o, int last)
{
	const PAIR *l = &regs->CP2C.p[8], *c = &regs->CP2C.p[16];
	s32 m1, m2, m3, i1, i2, i3;

	m1 = (l[0].sw.l * vx + l[0].sw.h * vy + l[1].sw.l * vz) >> 12;
	m2 = (l[1].sw.h * vx + l[2].sw.l * vy + l[2].sw.h * vz) >> 12;
	m3 = (l[3].sw.l * vx + l[3].sw.h * vy + l[4].sw.l * vz) >> 12;
	i1 = lim_nb(flags, m1, 0x7fff, lo, 1u << 24);
	i2 = lim_nb(flags, m2, 0x7fff, lo, 1u << 23);
	i3 = lim_nb(flags, m3, 0x7fff, lo, 1u << 22);
	m1 = CS(13) + ((c[0].sw.l * i1 + c[0].sw.h * i2 + c[1].sw.l * i3) >> 12);
	m2 = CS(14) + ((c[1].sw.h * i1 + c[2].sw.l * i2 + c[2].sw.h * i3) >> 12);
	m3 = CS(15) + ((c[3].sw.l * i1 + c[3].sw.h * i2 + c[4].sw.l * i3) >> 12);
	i1 = lim_nb(flags, m1, 0x7fff, lo, 1u << 24);
	i2 = lim_nb(flags, m2, 0x7fff, lo, 1u << 23);
	i3 = lim_nb(flags, m3, 0x7fff, lo, 1u << 22);
	/* gte.c's (colour * IR) << 4 >> 12: in [-32640, 32639], and not
	   negative with lm = 1, so IR equals it and no IR flag is set. */
	m1 = (D(6).b.l * i1) >> 8;
	m2 = (D(6).b.h * i2) >> 8;
	m3 = (D(6).b.h2 * i3) >> 8;
	D(20 + o).b.l = lim_nb(flags, m1 >> 4, 0xff, 0, 1u << 21);
	D(20 + o).b.h = lim_nb(flags, m2 >> 4, 0xff, 0, 1u << 20);
	D(20 + o).b.h2 = lim_nb(flags, m3 >> 4, 0xff, 0, 1u << 19);
	D(20 + o).b.h3 = D(6).b.h3;
	if (last) {
		regs->CP2D.r[25] = m1;
		regs->CP2D.r[26] = m2;
		regs->CP2D.r[27] = m3;
		D(9).sw.l = m1;
		D(10).sw.l = m2;
		D(11).sw.l = m3;
	}
}

/* Light and colour matrices and BK */
#define NCC_NEED	(RV32REC_GTE_MATRIX(1) | RV32REC_GTE_MATRIX(2) | RV32REC_GTE_VECTOR(1))

static int ncc_check(const psxCP2Regs *regs)
{
	CHECKED();
	if (!matrix_small(&regs->CP2C.r[8]) || !matrix_small(&regs->CP2C.r[16])
			|| !vector_small(CS(13), CS(14), CS(15)))
		return 0;
	rv32rec_gte_known |= NCC_NEED;
	return 1;
}

static inline __attribute__((always_inline)) int ncc_in_range(const psxCP2Regs *regs)
{
	verify_known(regs, NCC_NEED);
	return (NCC_NEED & ~rv32rec_gte_known) == 0 || ncc_check(regs);
}

static inline __attribute__((always_inline)) void nccs(psxCP2Regs *regs, u32 code, s32 lo)
{
	u32 flags = 0;

	if (!ncc_in_range(regs)) {
		SLOW();
		gteGetHandler(code)(regs, code);
		return;
	}
	regs->CP2D.r[20] = regs->CP2D.r[21];
	regs->CP2D.r[21] = regs->CP2D.r[22];
	ncc_vertex(regs, &flags, D(0).sw.l, D(0).sw.h, D(1).sw.l, lo, 2, 1);
	regs->CP2C.r[31] = final_flag(flags);
}

static inline __attribute__((always_inline)) void ncct(psxCP2Regs *regs, u32 code, s32 lo)
{
	u32 flags = 0;

	if (!ncc_in_range(regs)) {
		SLOW();
		gteGetHandler(code)(regs, code);
		return;
	}
	ncc_vertex(regs, &flags, D(0).sw.l, D(0).sw.h, D(1).sw.l, lo, 0, 0);
	ncc_vertex(regs, &flags, D(2).sw.l, D(2).sw.h, D(3).sw.l, lo, 1, 0);
	ncc_vertex(regs, &flags, D(4).sw.l, D(4).sw.h, D(5).sw.l, lo, 2, 1);
	regs->CP2C.r[31] = final_flag(flags);
}

static void nccs_lm0(psxCP2Regs *regs, u32 code) { nccs(regs, code, -0x8000); }
static void nccs_lm1(psxCP2Regs *regs, u32 code) { nccs(regs, code, 0); }
static void ncct_lm0(psxCP2Regs *regs, u32 code) { ncct(regs, code, -0x8000); }
static void ncct_lm1(psxCP2Regs *regs, u32 code) { ncct(regs, code, 0); }

/* Indexed by v = 3, cv = 3, sf and lm */
#define ME(v3, cv3, sf, lm)	[v3 << 3 | cv3 << 2 | sf << 1 | lm] = mvmva_##v3##cv3##sf##lm,
#define ME_LM(v3, cv3, sf)	ME(v3, cv3, sf, 0) ME(v3, cv3, sf, 1)
#define ME_SF(v3, cv3)		ME_LM(v3, cv3, 0) ME_LM(v3, cv3, 1)
static gte_handler *const mvmva_handlers[16] = {
	ME_SF(0, 0) ME_SF(0, 1) ME_SF(1, 0) ME_SF(1, 1)
};
#undef ME
#define ME(v3, cv3, sf, lm)	[v3 << 3 | cv3 << 2 | sf << 1 | lm] = mvmva_nf_##v3##cv3##sf##lm,
static gte_handler *const mvmva_nf_handlers[16] = {
	ME_SF(0, 0) ME_SF(0, 1) ME_SF(1, 0) ME_SF(1, 1)
};

gte_handler *rv32rec_gte_handler(u32 code)
{
	u32 sf = code >> 19 & 1, mx = code >> 17 & 3, v = code >> 15 & 3;
	u32 cv = code >> 13 & 3, lm = code >> 10 & 1;

	switch (code & 0x3f) {
	case GTEOP_RTPS:
		return sf ? (lm ? rtps_lm1 : rtps_lm0) : NULL;
	case GTEOP_RTPT:
		return sf ? (lm ? rtpt_lm1 : rtpt_lm0) : NULL;
	case GTEOP_NCCS:
		return sf ? (lm ? nccs_lm1 : nccs_lm0) : NULL;
	case GTEOP_NCCT:
		return sf ? (lm ? ncct_lm1 : ncct_lm0) : NULL;
	case GTEOP_MVMVA:
		/* mx = 3 and cv = 2 take gte.c's hardware quirks */
		if (mx == 3 || cv == 2)
			return NULL;
		return mvmva_handlers[(v == 3) << 3 | (cv == 3) << 2 | sf << 1 | lm];
	}
	return NULL;
}

gte_handler *rv32rec_gte_handler_nf(u32 code)
{
	u32 sf = code >> 19 & 1, mx = code >> 17 & 3, v = code >> 15 & 3;
	u32 cv = code >> 13 & 3, lm = code >> 10 & 1;

	if ((code & 0x3f) != GTEOP_MVMVA || mx == 3 || cv == 2)
		return NULL;
	return mvmva_nf_handlers[(v == 3) << 3 | (cv == 3) << 2 | sf << 1 | lm];
}
