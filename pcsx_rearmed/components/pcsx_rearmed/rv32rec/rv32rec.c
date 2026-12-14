/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* RV32 recompiler. Translates blocks of guest RAM code and runs other
   code with the interpreter. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../include/compiler_features.h"
#include "../libpcsxcore/r3000a.h"
#include "../libpcsxcore/psxcounters.h"
#include "../libpcsxcore/gte.h"
#include "../libpcsxcore/gte_divider.h"
#include "../libpcsxcore/psxmem.h"
#include "../libpcsxcore/psxinterpreter.h"
#include "../libpcsxcore/psxhle.h"
#include "../libpcsxcore/psxevents.h"
#include "../libpcsxcore/psxbios.h"
#include "../libpcsxcore/new_dynarec/new_dynarec.h"
#include "rv32rec.h"
#include "../port_memory.h"
#include "rv32rec_decode.h"
#include "rv32rec_gte.h"

_Static_assert(RV32_HLE_COUNT == hleop_count_, "HLE op count");

#if defined(__riscv) && __riscv_xlen == 32
#define HAVE_JIT 1
#else
#define HAVE_JIT 0
#endif

/* frame.S owns psxRegs, the private cursor storage and GTE range words. */
_Static_assert(sizeof(psxRegisters) <= RV32REC_KNOWN_AT &&
	RV32REC_KNOWN_AT == 880 && RV32REC_LOW == 512 && RV32REC_SLOTS == 64,
	"Update frame.S for the new register layout");
Rcnt rcnts[4];


#define RAM_WORDS	(0x200000 / 4)
/* Blocks start in one page and may take the first SPILL_WORDS words of
   the next one, up to SPILL_MAX for a load or branch run (spill), so a
   load or branch near a page's end keeps the words it needs: a load whose
   user is a branch needs that branch's slot too. Invalidating a page drops
   every block that starts in it. */
#define PAGE_WORDS	1024
#define SPILL_WORDS	2
/* A load or branch run there takes up to SPILL_MAX words. */
#define SPILL_MAX	8
#define PAGES		(RAM_WORDS / PAGE_WORDS)
/* Dormant blocks are listed by the 64-word group of their first word. */
#define DGROUP_WORDS	64
#define DGROUPS		(RAM_WORDS / DGROUP_WORDS)
#ifndef RV32REC_CODE_KB
#define RV32REC_CODE_KB	2048
#endif
#define CODE_SIZE	(RV32REC_CODE_KB * 1024)
/* Link records, about as many as the code cache holds at a usual 3.5
   per KiB, at least 16384. A new exit without one stays unlinked until
   link_recover() frees records and builds its owner again. */
#ifdef RV32REC_LINKS
#define LINKS		RV32REC_LINKS	/* host tests */
#else
#define LINKS		(RV32REC_CODE_KB * 7 / 2 > 16384 ? RV32REC_CODE_KB * 7 / 2 : 16384)
#endif
#define NO_LINK		0xffffu
/* Link records by target pc: chain heads after the records */
#define TCHAINS		16384
/* Owners whose new exits found no record, for link_recover() */
#define LINK_LOST	64
#define TCHAIN(pc)	((((pc) >> 2) ^ ((pc) >> 14)) & (TCHAINS - 1))
#define link_chains()	((u16 *)(rec.links + LINKS))
#define link_chain(pc)	(link_chains()[TCHAIN(pc)])
/* Records held by the owners of each code region, after the chains */
#define region_links()	((u16 *)(link_chains() + TCHAINS))
/* LINK_LOST owners (id, gen) that lost an exit, after the region counts */
#define link_lost()	((u16 (*)[2])(region_links() + REGIONS_MAX))
#define LINKS_ALLOC	(LINKS * sizeof(struct link) + TCHAINS * sizeof(u16) \
			 + REGIONS_MAX * sizeof(u16) + LINK_LOST * 2 * sizeof(u16))
/* Step blocks for pcs entered with pending loads, direct-mapped by pc */
#define STEPS		256
/* Code regions, each with a copy of the shared routines at its start.
   The code after the copy is split into spans (struct span). One region
   flushes everything when full. */
#ifndef RV32REC_REGION_KB
#define RV32REC_REGION_KB	1024
#endif
#define REGIONS_MAX	64
/* Keep block check and body entries on the same cache line. */
#define BLOCK_ALIGN	128
/* Slow paths built on first use go below the top of the region being
   filled, which keeps this much room for them. Without room they go to
   a scratch slot per nesting depth. */
#define BUILD_RESERVE	(16 * 1024)
#define SCRATCH_SLOTS	8
/* The second word of a stub that was not patched (addi x0, x0, 0) */
#define RV32_NOP_WORD	0x00000013u

/* A link slot with a constant guest target, listed under the target page,
   under its target pc's chain and under its source (owner span). Records
   go with their owner. */
struct link {
	u8 *slot;
	u32 target;
	u16 next, prev;		/* in the target page's list */
	u16 tnext, tprev;	/* in the target pc's chain */
	u16 owner, gen;		/* source span and its generation */
	u16 out_next;		/* next link of the owner */
	u8 check;		/* enters the target at its event check */
	u8 linked;
	u16 prepare;
	u16 branch;		/* bytes from the body branch to the slot, or 0 */
};
#define NO_OUT		0xffffu
_Static_assert(LINKS < 0xfffe && LINKS < NO_OUT, "link index fits u16 below LINK_DETACHED");

/* Spans of code in address order within a region: free, an owner (block
   or step block) or a slow path built for an owner (child). A retired
   owner (SP_DEAD) is queued and freed with its children at depth 0. A
   block of an invalidated page is kept (SP_DORMANT, listed by the word
   group of its pc in bprev/bnext) with the guest words it was built
   from (struct saved), and runs again when those words are back;
   free neighbors join. Free spans are kept in bins by region and size
   class, except the cursor, the span new code goes to first. */
enum { SP_FREE, SP_BLOCK, SP_STEP, SP_CHILD, SP_DEAD, SP_DORMANT };
struct span {
	u32 start, size;	/* offset in rec.code, bytes */
	u32 pc;			/* owner's guest pc */
	u16 prev, next;		/* address order, 0 for none */
	u16 bprev, bnext;	/* bin list; retire queue (bnext) */
	u16 child;		/* owner: first child; child: next child */
	u16 out;		/* owner: first outgoing link, NO_OUT */
	u16 gen;
	u8 kind, region;
};
/* Span records per code byte; span id 0 is none */
#ifndef RV32REC_SPAN_BYTES
#define RV32REC_SPAN_BYTES	512
#endif
#define SPANS_MAX	0xffffu
/* Span of each 256-byte granule start */
#define GRAN_SHIFT	8
#define BINS		16
/* A free span taken as the cursor */
#define CURSOR_MIN	(64 * 1024)
/* Free spans kept for a translation's growth: holes are taken for the
   last size of the pc plus this */
#define HOLE_SLACK	(3 * RV32REC_INSN_ROOM + BLOCK_ALIGN)
#define HINTS		4096
/* Regions from which the last one holds saved words */
#ifndef RV32REC_DATA_REGIONS
#define RV32REC_DATA_REGIONS	10
#endif
/* The pc of a child span that holds saved words (struct saved) */
#define SAVED_PC	1u
/* A region retired within this many compiles of the one before starts
   as many compiles without dormant blocks (with RV32REC_PRESSURE_RETIRES
   1, any region retire does) */
#ifndef RV32REC_PRESSURE_COMPILES
#define RV32REC_PRESSURE_COMPILES	4096
#endif
#ifndef RV32REC_PRESSURE_RETIRES
#define RV32REC_PRESSURE_RETIRES	1
#endif
/* Dormant blocks give back link records when a block's exits would take
   the records over this share of LINKS (%): by default when they would
   run out */
#ifndef RV32REC_LINK_TRIM
#define RV32REC_LINK_TRIM	100
#endif
/* Region victim: see victim_region() */
#ifndef RV32REC_VICTIM_LIVE
#define RV32REC_VICTIM_LIVE	2
#endif

/* A step block, for a pc entered with pending loads */
struct step {
	u32 pc;
	u8 *body;	/* NULL: pc needs the interpreter */
	u8 valid;
	u8 recent;	/* used after the other entry of its set */
};

static struct {
	u8 *code, *code_start, *code_ptr, *code_end;
	u32 code_addr;		/* code as seen by generated code */
	rv32rec_enter enter;
	/* The callback entry (struct rv32rec_cb), or NULL; its offset in code */
	rv32rec_enter enter_cb;
	size_t cb_entry;
	/* RAM word -> block body address, 0 if none; read by generated code */
	u32 *blocks;
	u32 *code_bits;		/* RAM words read by translated blocks */
	u8 page_code[PAGES];	/* RV32REC_PAGE_* */
	u8 page_pair[PAGES];	/* page_code[p] | page_code[p + 1] */
	/* The next page's first words that blocks of the page cover (at
	   most SPILL_MAX); cleared only when the page is invalidated */
	u8 spill[PAGES];
	struct link *links;
	u16 link_head[PAGES];
	u32 link_free, link_used;
	u32 link_n;		/* records in use */
	struct span *spans;
	u16 *gran;
	struct hint { u32 pc, size; } *hints;
	u32 span_count, span_free_n;
	u16 span_free;		/* free span records, by bnext */
	u16 cursor;
	u16 dead_head, dead_tail;
	/* Free spans by region and size class; each region's first span.
	   Both after the span records. */
	u16 (*bins)[BINS];
	u16 *region_first;
	/* When the cursor last entered each region; the oldest is retired */
	u32 *region_age, age;
	u32 used;		/* bytes in owner and child spans */
	/* Translations to a hole, those that did not fit the hole, cursor
	   moves, owners retired, children built in a hole of their owner's
	   region, span records short */
	u32 hole_fits, hole_shorts, cursor_moves, retires, child_holes, span_short;
	/* Dormant blocks of each word group; their bytes; blocks revived,
	   and dormant blocks whose words changed */
	u16 *dormant;
	u8 *inv_seen;		/* pages invalidated since the flush */
	/* By T1_SIG_SLOT(block): mixes of the failed T1 guards recorded in
	   rec_t1_no for blocks of that slot (t1_sig()) */
	u32 *t1_sigs;
	u32 dormant_bytes, revivals, revive_misses, saved_total, link_full_n;
	/* An exit found no record since the last link_recover(); the owners
	   in link_lost() (link_lost_n of them, more when link_lost_over) */
	u8 link_short, link_lost_over;
	u16 link_lost_n;
	u32 link_recovers, link_retires;
	/* Bytes of saved words held; dormant blocks retired on a shortage */
	u32 saved_bytes, trim_retires;
	/* The last region holds only saved words when there are at least
	   rv32rec_data_regions regions (code_regions() fewer for code); 0
	   for none. Saved words not kept because it was full */
	u32 data_region, saved_full;
	/* Exits linked when blocks were revived, and links into them */
	u32 revive_links, revive_in, revive_visits;
	u32 walk_visits;	/* link records visited by walk_links(), link_to() */
	u32 link_sets;		/* link_set() calls */
	u32 dormant_page;	/* next page whose dormant blocks go on shortage */
	/* Compiles until which no block is kept dormant: set when a region
	   is retired, as the code then does not fit */
	u32 pressure_until;
	u32 retire_at;		/* compiles at the last region retire */
	struct rv32rec_env env;
	int enabled, failed;
	u32 full_flushes;	/* flushes because the code cache was full */
	u32 recycles;		/* regions dropped to make room */
	/* Region size asked for and used, region count, the cursor's region */
	u32 region_size, region_step, regions, region;
	/* The cursor span: translations go up from code_ptr, slow paths of
	   its region's owners down from build_ptr. */
	u8 *build_ptr;
	u8 *scratch;		/* SCRATCH_SLOTS slots of RV32REC_SLOW_MAX bytes */
	u32 scratch_slots;	/* slots in use, one per nesting depth */
	u32 builds, build_bytes, build_fallbacks, build_retries;
	u32 copy_size;		/* shared routine copy at each region start */
	u32 compiles;	/* blocks and step blocks translated */
	u32 block_count, guest_words, covered_words;	/* since the last flush */
	struct step steps[STEPS];
#ifdef RV32REC_STATS
	struct {
		u32 frames, enters, compiles, flushes, recycles, pages;
		u32 links, unlinks, link_full, publishes;
		u32 jrc_trains, jrc_fills;	/* JR and JALR code cache */
		u32 exits, reason[RV32REC_X_COUNT], vectors;
		u32 bare;	/* entries that execute no instruction before a request */
		/* Step blocks, their interpreter fallback, and entries with a
		   landing load applied for a normal block. */
		u32 steps, step_int, ready_entries;
		/* JIT callback loop completions (code/interpreter) and request
		   instructions; entry gates are not counted. */
		u32 cb_code, cb_int, cb_req, cb_cont;
#ifdef RV32REC_T1_TEST
		/* Loop fast-forward calls after a stall left a part of an
		   instruction in s3 */
		u32 ff_frac;
#endif
		/* Slow paths built, their bytes, built to a scratch slot, left to
		   the dispatcher */
		u32 builds, build_bytes, build_fallbacks, build_retries;
		/* Requests run without entering their block */
		u32 direct[RV32REC_X_COUNT];
		s64 publish_us;
	} stats;
#endif
} rec;

#ifdef RV32REC_STATS
#define STAT(name, n)	(rec.stats.name += (n))
/* Requests run, kept across frames for tests */
static u32 rec_execs, rec_syscalls, rec_hles;
#define RUN(name)	(rec_##name++)
#else
#define STAT(name, n)	((void)0)
#define RUN(name)	((void)0)
#endif

/* Set by invalidation; generated code exits after a store when set. */
static u8 rec_dirty;

/* Generated frames running. Code is not built and the interpreter does
   not run while one is. */
static int rec_depth;

/* See rec.data_region; tests set it before a flush. */
unsigned rv32rec_data_regions = RV32REC_DATA_REGIONS;

/* Regions for code: all but the saved word region */
static u32 code_regions(void)
{
	return rec.data_region ? rec.regions - 1 : rec.regions;
}

/* Callback ExecuteBlock calls running. Generated code then has a budget
   of 0, so every unit boundary leaves to C or to the callback entry. */
static int rec_callback;

/* Returns nonzero and the RAM word index for a cached or uncached RAM
   address, including mirrors. */
static int ram_word(u32 addr, u32 *word)
{
	switch (addr >> 29) {
	case 0: case 4: case 5:
		break;
	default:
		return 0;
	}
	addr &= 0x1fffffff;
	if (addr >= 0x800000)
		return 0;
	*word = (addr & 0x1fffff) >> 2;
	return 1;
}

static u32 block_pc(const u8 *body)
{
	return *(const u32 *)(body - RV32REC_BODY);
}

/* Each translation starts with a size word: its bytes from that word,
   with bit 0 set for step blocks. Blocks from compile() then have a word
   before the head: the exit of the request that the block only makes,
   or 0. */
#define SIZE_WORD	4
#define BLOCK_FIRST	4
#define STEP_BIT	1u

static int block_first(const u8 *body)
{
	return *(const int *)(body - RV32REC_BODY - BLOCK_FIRST);
}

static u32 code_addr(const u8 *p)
{
	return rec.code_addr + (u32)(p - rec.code);
}

/* Returns the block for guest pc, or NULL. */
static u8 *find_block(u32 pc)
{
	u32 word;
	u8 *body;

	if ((pc & 3) || !ram_word(pc, &word) || !rec.blocks[word])
		return NULL;
	body = rec.code + (rec.blocks[word] - rec.code_addr);
	return block_pc(body) == pc ? body : NULL;
}

/* Publishes patched or new generated code; publishes nothing once a
   publication failed (rec.failed). Callers set rec.failed on a failure,
   as their policy is. Init and the flush's routine copies call
   rv32rec_exec_publish() directly. */
static int publish(void *code, size_t size)
{
	return !rec.failed && rv32rec_exec_publish(code, size);
}

static void publish_slot_range(u8 *slot, unsigned prepare)
{
#ifdef RV32REC_STATS
	s64 t = rv32rec_now_us();
#endif
	/* The dispatcher drops all code after a failure. */
	if (!publish(slot - prepare, prepare + RV32REC_SLOT))
		rec.failed = 1;
	STAT(publishes, 1);
	STAT(publish_us, rv32rec_now_us() - t);
}

/* The body branch of l (l->branch) to to: the target, or the slot when
   the target is out of its reach. The slot is written and published
   first, so both ways lead to the same place. */
static void link_branch(const struct link *l, u8 *to, u32 *w)
{
	u8 *br = l->slot - l->branch;

	/* The branch went to the slot when built: that is in reach. */
	if (!rv32rec_branch_to(br, code_addr(br), code_addr(to), w)
	    && !rv32rec_branch_to(br, code_addr(br), code_addr(l->slot), w))
		abort();
}

static void link_branch_set(struct link *l, u8 *to)
{
	u8 *br = l->slot - l->branch;
	u32 w;

	link_branch(l, to, &w);
	if (w == ((u32)((u16 *)br)[0] | (u32)((u16 *)br)[1] << 16))
		return;
	{
#ifdef RV32REC_STATS
		s64 t = rv32rec_now_us();
#endif
		link_branch(l, to, NULL);
		if (!publish(br, 4))
			rec.failed = 1;
		STAT(publishes, 1);
		STAT(publish_us, rv32rec_now_us() - t);
	}
}

static void link_set(struct link *l, u8 *body)
{
	u8 *dest = l->check ? body - (RV32REC_BODY - RV32REC_CHECK) : body;

	(rec.env.rvc ? rv32rec_link_rvc : rv32rec_link)(l->slot, code_addr(l->slot),
		code_addr(dest));
	if (l->prepare)
		rv32rec_step_gate(l->slot - l->prepare, l->prepare, 1);
	publish_slot_range(l->slot, l->prepare);
	if (l->branch)
		link_branch_set(l, dest);
	l->linked = 1;
#ifdef RV32REC_STATS
	rec.link_sets++;
#endif
	STAT(links, 1);
}

/* Whether linked record l leads to body: its slot holds what link_set()
   would write. */
static int link_leads(const struct link *l, u8 *body)
{
	u8 *dest = l->check ? body - (RV32REC_BODY - RV32REC_CHECK) : body;
	u32 w[2];

	(rec.env.rvc ? rv32rec_link_rvc : rv32rec_link)(w, code_addr(l->slot),
		code_addr(dest));
	/* link_set() writes the body branch (l->branch) with the slot */
	return !memcmp(w, l->slot, sizeof(w));
}

static void link_clear(struct link *l)
{
	/* The body branch goes back to the slot before the slot unlinks */
	if (l->branch)
		link_branch_set(l, l->slot);
	if (l->prepare)
		rv32rec_step_gate(l->slot - l->prepare, l->prepare, 0);
	rv32rec_unlink(l->slot);
	publish_slot_range(l->slot, l->prepare);
	l->linked = 0;
	STAT(unlinks, 1);
}

static int link_live(const struct link *l)
{
	const struct span *o = &rec.spans[l->owner];

	return o->gen == l->gen && (o->kind == SP_BLOCK || o->kind == SP_STEP);
}

/* Sets the pending links to pc whose owner is live to body. */
static void link_to(u32 pc, u8 *body)
{
	struct link *l;

	for (u32 i = link_chain(pc); i != NO_LINK && !rec.failed; i = l->tnext) {
		l = &rec.links[i];
#ifdef RV32REC_STATS
		rec.walk_visits++;
#endif
		if (!l->linked && l->target == pc && link_live(l))
			link_set(l, body);
	}
}

/* Clears the links into a page from live owners. Dormant owners' links
   are out of the lists (link_detach()) and stay for revive() to check;
   retired owners are not entered again.
   Link patches stop at a failed publication (rec.failed), here and in
   link_to(): the dispatcher drops all code before any runs. */
static void walk_links(u32 page)
{
	struct link *l;

	for (u32 i = rec.link_head[page]; i != NO_LINK && !rec.failed; i = l->next) {
		l = &rec.links[i];
#ifdef RV32REC_STATS
		rec.walk_visits++;
#endif
		if (l->linked && link_live(l))
			link_clear(l);
	}
}

/* prev of a record out of its page list and chain: its owner is
   dormant (link_detach()) */
#define LINK_DETACHED	0xfffeu

/* Puts record i at the head of its target page's list and pc's chain. */
static void link_attach(u32 i)
{
	struct link *l = &rec.links[i];
	u32 word = 0;
	u16 *head;

	/* Records have RAM targets. */
	ram_word(l->target, &word);
	head = &rec.link_head[word / PAGE_WORDS];
	l->prev = NO_LINK;
	l->next = *head;
	if (*head != NO_LINK)
		rec.links[*head].prev = i;
	*head = i;
	head = &link_chain(l->target);
	l->tprev = NO_LINK;
	l->tnext = *head;
	if (*head != NO_LINK)
		rec.links[*head].tprev = i;
	*head = i;
}

/* Takes record i out of its page list and chain; the slot stays. */
static void link_detach(u32 i)
{
	struct link *l = &rec.links[i];
	u32 word = 0;

	if (l->prev == LINK_DETACHED)
		return;
	ram_word(l->target, &word);
	if (l->prev != NO_LINK)
		rec.links[l->prev].next = l->next;
	else
		rec.link_head[word / PAGE_WORDS] = l->next;
	if (l->next != NO_LINK)
		rec.links[l->next].prev = l->prev;
	if (l->tprev != NO_LINK)
		rec.links[l->tprev].tnext = l->tnext;
	else
		link_chain(l->target) = l->tnext;
	if (l->tnext != NO_LINK)
		rec.links[l->tnext].tprev = l->tprev;
	l->prev = LINK_DETACHED;
}

/* Drops record i, without touching the slot. */
static void link_del(u32 i)
{
	struct link *l = &rec.links[i];

	link_detach(i);
	region_links()[rec.spans[l->owner].region]--;
	l->next = rec.link_free;
	rec.link_free = i;
	rec.link_n--;
}

/* Clears the links to the block at pc. */
static void unlink_block(u32 pc)
{
	u32 i;

	for (i = link_chain(pc); i != NO_LINK && !rec.failed; i = rec.links[i].tnext)
		if (rec.links[i].linked && rec.links[i].target == pc)
			link_clear(&rec.links[i]);
}

static void add_link_prepare(u8 *slot, u32 owner, u32 target, int check,
	unsigned prepare, unsigned branch)
{
	struct span *o = &rec.spans[owner];
	struct link *l;
	u32 word, i;
	u8 *body;

	if (rec.failed || (target & 3) || !ram_word(target, &word))
		return;
	if (rec.link_free != NO_LINK) {
		i = rec.link_free;
		rec.link_free = rec.links[i].next;
	} else if (rec.link_used < LINKS)
		i = rec.link_used++;
	else {
		rec.link_full_n++;
		STAT(link_full, 1);
		/* Built again with records after link_recover() */
		rec.link_short = 1;
		/* Once per owner: its exits come one after another */
		if (rec.link_lost_n && link_lost()[rec.link_lost_n - 1][0] == owner
		    && link_lost()[rec.link_lost_n - 1][1] == o->gen)
			;
		else if (rec.link_lost_n < LINK_LOST) {
			link_lost()[rec.link_lost_n][0] = owner;
			link_lost()[rec.link_lost_n++][1] = o->gen;
		} else
			rec.link_lost_over = 1;
		return;
	}
	rec.link_n++;
	region_links()[o->region]++;
	l = &rec.links[i];
	l->slot = slot;
	l->owner = owner;
	l->gen = o->gen;
	l->target = target;
	l->check = check;
	l->linked = 0;
	l->prepare = prepare;
	l->branch = branch;
	link_attach(i);
	l->out_next = o->out;
	o->out = i;
	body = find_block(target);
	if (body)
		link_set(l, body);
}

static void add_link(u8 *slot, u32 owner, u32 target, int check)
{
	add_link_prepare(slot, owner, target, check, 0, 0);
}

static u8 *region_start(u32 r)
{
	return rec.code_start + (size_t)r * rec.region_step;
}

static u8 *region_limit(u32 r)
{
	return r + 1 < rec.regions ? region_start(r + 1) : rec.code_end;
}

/* Where translations start in region r, after its routine copy */
static u8 *region_code(u32 r)
{
	return region_start(r) + rec.copy_size;
}

/* The routine copy that code in region r calls */
static u32 region_copy(u32 r)
{
	return rec.copy_size ? code_addr(region_start(r)) : 0;
}

#ifndef SPAN_FREED
#define SPAN_FREED(s)	((void)0)
#endif

static unsigned bin_class(u32 size)
{
	int c = 31 - __builtin_clz(size | 1) - 5;

	return c < 0 ? 0 : c >= BINS ? BINS - 1 : c;
}

static void bin_put(u32 id)
{
	struct span *s = &rec.spans[id];
	u16 *head = &rec.bins[s->region][bin_class(s->size)];

	s->bprev = 0;
	s->bnext = *head;
	if (*head)
		rec.spans[*head].bprev = id;
	*head = id;
}

/* Before the span's size changes */
static void bin_del(u32 id)
{
	struct span *s = &rec.spans[id];

	if (s->bprev)
		rec.spans[s->bprev].bnext = s->bnext;
	else
		rec.bins[s->region][bin_class(s->size)] = s->bnext;
	if (s->bnext)
		rec.spans[s->bnext].bprev = s->bprev;
}

static u32 span_new(void)
{
	u32 id = rec.span_free;

	if (id) {
		rec.span_free = rec.spans[id].bnext;
		rec.span_free_n--;
	}
	return id;
}

/* Changes with the page write map, T1 state, flushes, notes, translation
   and blocks leaving dispatch: what a resumed island's code relies on */
static u32 rec_epoch;

static void span_drop(u32 id)
{
	struct span *s = &rec.spans[id];

	s->gen++;
	s->kind = SP_FREE;
	s->size = 0;
	s->bnext = rec.span_free;
	rec.span_free = id;
	rec.span_free_n++;
}

/* Points the granules that start in [start, start + size) at span id. */
static void gran_set(u32 start, u32 size, u32 id)
{
	for (u32 g = (start + (1u << GRAN_SHIFT) - 1) >> GRAN_SHIFT;
	     g << GRAN_SHIFT < start + size; g++)
		rec.gran[g] = id;
}

/* The span holding code offset off, or 0 */
static u32 span_at(u32 off)
{
	u32 id = rec.gran[off >> GRAN_SHIFT];

	if (!id || rec.spans[id].start > off) {
		u32 r = (off - (u32)(rec.code_start - rec.code)) / rec.region_step;

		id = rec.region_first[r < rec.regions ? r : rec.regions - 1];
	}
	while (id && off >= rec.spans[id].start + rec.spans[id].size)
		id = rec.spans[id].next;
	return id && off >= rec.spans[id].start ? id : 0;
}

static void cursor_sync(void)
{
	const struct span *s = &rec.spans[rec.cursor];

	/* No cursor (span 0 has no bytes) until room_take() finds one */
	if (!rec.cursor) {
		rec.build_ptr = rec.code_ptr;
		return;
	}

	rec.code_ptr = rec.code + s->start;
	rec.build_ptr = rec.code_ptr + s->size;
	rec.region = s->region;
	rec.env.copy = region_copy(s->region);
}

/* Makes free span id the cursor; the old one goes to its bin. */
static void cursor_set(u32 id)
{
	u32 old = rec.cursor;

	if (old != id) {
		if (old && rec.spans[old].kind == SP_FREE && rec.spans[old].size)
			bin_put(old);
		bin_del(id);
		rec.cursor = id;
		if (rec.spans[id].region != rec.region)
			rec.region_age[rec.spans[id].region] = ++rec.age;
	}
	cursor_sync();
}

/* Splits n bytes off the front (or the back) of free span f, which is in
   no bin; returns the span of those bytes, f itself when n is its size.
   Needs a free span record when n is less. */
static u32 carve(u32 f, u32 n, int back)
{
	struct span *s = &rec.spans[f], *c;
	u32 id;

	if (n == s->size)
		return f;
	id = span_new();
	assert(id);
	c = &rec.spans[id];
	s = &rec.spans[f];
	c->region = s->region;
	c->size = n;
	c->pc = 0;
	c->child = 0;
	c->out = NO_OUT;
	c->kind = SP_FREE;
	if (!back) {
		c->start = s->start;
		s->start += n;
		c->prev = s->prev;
		c->next = f;
		if (s->prev)
			rec.spans[s->prev].next = id;
		else
			rec.region_first[s->region] = id;
		s->prev = id;
	} else {
		c->start = s->start + s->size - n;
		c->prev = f;
		c->next = s->next;
		if (s->next)
			rec.spans[s->next].prev = id;
		s->next = id;
	}
	s->size -= n;
	gran_set(c->start, n, id);
	return id;
}

/* Joins spans a and b, a ending where b starts; the larger keeps its
   record, so only the smaller one's granules are written. Returns the
   joined span. */
static u32 absorb(u32 a, u32 b)
{
	struct span *x = &rec.spans[a], *y = &rec.spans[b];

	if (x->size >= y->size) {
		x->size += y->size;
		x->next = y->next;
		if (y->next)
			rec.spans[y->next].prev = a;
		gran_set(y->start, y->size, a);
		span_drop(b);
		return a;
	}
	y->start = x->start;
	y->size += x->size;
	y->prev = x->prev;
	if (x->prev)
		rec.spans[x->prev].next = b;
	else
		rec.region_first[x->region] = b;
	gran_set(x->start, x->size, b);
	span_drop(a);
	return b;
}

/* Frees span id and joins it with its free neighbors. */
static void span_free(u32 id)
{
	struct span *s = &rec.spans[id];
	u32 p = s->prev, n;

	SPAN_FREED(s);
	if (s->kind != SP_FREE)
		rec.used -= s->size;
	if (s->kind == SP_CHILD && s->pc == SAVED_PC)
		rec.saved_bytes -= s->size;
	s->kind = SP_FREE;
	s->pc = 0;
	s->child = 0;
	s->out = NO_OUT;
	if (p && rec.spans[p].kind == SP_FREE) {
		int cursor = p == rec.cursor;

		if (!cursor)
			bin_del(p);
		id = absorb(p, id);
		if (cursor)
			rec.cursor = id;
	}
	n = rec.spans[id].next;
	if (n && rec.spans[n].kind == SP_FREE) {
		int cursor = n == rec.cursor || id == rec.cursor;

		if (n != rec.cursor)
			bin_del(n);
		id = absorb(id, n);
		if (cursor)
			rec.cursor = id;
	}
	if (id != rec.cursor)
		bin_put(id);
	else
		cursor_sync();
}

/* The smallest free span of at least need bytes in region r (all regions
   for r < 0), from the first entries of each bin; 0 if none */
static u32 bin_fit(int r, u32 need)
{
	u32 lo = r < 0 ? 0 : r, hi = r < 0 ? code_regions() : (u32)r + 1, best = 0;

	for (unsigned c = bin_class(need); c < BINS && !best; c++)
		for (u32 q = lo; q < hi; q++)
			for (u32 id = rec.bins[q][c], k = 0; id && k < 16;
			     id = rec.spans[id].bnext, k++)
				if (rec.spans[id].size >= need
				    && (!best || rec.spans[id].size < rec.spans[best].size))
					best = id;
	return best;
}

/* The largest free span of at least CURSOR_MIN bytes in the first
   region that has one, from the cursor's region on (near code links
   in fewer instructions); 0 if none */
static u32 cursor_find(void)
{
	u32 best = 0;

	for (u32 k = 0; k < code_regions() && !best; k++) {
		u32 q = (rec.region + k) % code_regions();

		for (int c = BINS - 1; c >= (int)bin_class(CURSOR_MIN); c--)
			for (u32 id = rec.bins[q][c]; id; id = rec.spans[id].bnext)
				if (rec.spans[id].size >= CURSOR_MIN
				    && (!best || rec.spans[id].size > rec.spans[best].size))
					best = id;
	}
	return best;
}

/* Takes used bytes from the front of free span id, a hole or the cursor,
   for a translation; returns their span. A cursor taken whole is no
   longer the cursor. */
static u32 take(u32 id, u32 used)
{
	u32 owner;

	if (id != rec.cursor) {
		bin_del(id);
		owner = carve(id, used, 0);
		if (owner != id)
			bin_put(id);
		rec.hole_fits++;
		return owner;
	}
	owner = carve(id, used, 0);
	if (owner == id)
		rec.cursor = 0;
	cursor_sync();
	return owner;
}

/* Owner span to an owner, used bytes */
static void span_own(u32 id, u8 kind, u32 pc)
{
	struct span *s = &rec.spans[id];

	s->kind = kind;
	s->pc = pc;
	s->child = 0;
	s->out = NO_OUT;
	rec.used += s->size;
}

/* The body of owner s */
static u8 *span_body(const struct span *s)
{
	u8 *p = rec.code + s->start;

	if (s->kind == SP_STEP)
		return p + SIZE_WORD + RV32REC_BODY;
	/* Padding is a record with the step bit */
	if (*(const u32 *)p & STEP_BIT)
		p += *(const u32 *)p & ~STEP_BIT;
	return p + SIZE_WORD + BLOCK_FIRST + RV32REC_BODY;
}

static struct step *step_set(u32 pc);

/* Guest words a block was built from, in a child span of the block
   (pc SAVED_PC) in the saved word region: the words it marks in
   code_bits. */
struct saved {
	u16 covered, count;	/* from the block's word */
	u16 ff_n;		/* ff words from ff_lo */
	u8 t1;			/* env.t1 at the build */
	u8 img;			/* env.img at the build */
	u32 ff_lo;		/* RAM word */
	u32 t1_sig;		/* t1_sig() of the pc at the build */
	u32 words[];		/* first words, then ff words */
};

/* The next page's words given past the covered ones (spill reads):
   [*lo, word + count) */
static u32 spill_n(u32 word, u32 covered, u32 count, u32 *lo)
{
	u32 end = (word / PAGE_WORDS + 1) * PAGE_WORDS;

	*lo = word + covered > end ? word + covered : end;
	return word + count > *lo ? word + count - *lo : 0;
}

/* Saved words: the covered ones, the spill reads, the ff words */
static u32 saved_n(u32 word, u32 covered, u32 count, u32 ff_n)
{
	u32 lo;

	return covered + spill_n(word, covered, count, &lo) + ff_n;
}

static void saved_put(u32 *dst, u32 word, u32 covered, u32 count, u32 ff_lo, u32 ff_n)
{
	const u32 *ram = (const u32 *)psxRegs.ptrs.psxM;
	u32 lo, n = spill_n(word, covered, count, &lo);

	memcpy(dst, ram + word, covered * 4);
	memcpy(dst + covered, ram + lo, n * 4);
	memcpy(dst + covered + n, ram + ff_lo, ff_n * 4);
}

static int saved_same(const struct saved *v, u32 word)
{
	const u32 *ram = (const u32 *)psxRegs.ptrs.psxM;
	u32 lo, n = spill_n(word, v->covered, v->count, &lo);

	return !memcmp(v->words, ram + word, v->covered * 4)
		&& !memcmp(v->words + v->covered, ram + lo, n * 4)
		&& !memcmp(v->words + v->covered + n, ram + v->ff_lo, v->ff_n * 4);
}

static u32 t1_sig(u32 pc);

/* Keeps the words block id was built from in a child span in the saved
   word region, apart from code. Without one or without room the block
   is not kept dormant later. */
static void saved_keep(u32 id, u32 word, u32 covered, u32 count, u32 ff_lo, u32 ff_n)
{
	struct span *o = &rec.spans[id];
	u32 size = sizeof(struct saved) + 4 * saved_n(word, covered, count, ff_n), f = 0, c;
	struct saved *v;

	if (!rec.data_region || rec.span_free_n < 2)
		return;
	if (!(f = bin_fit(rec.data_region, size))) {
		rec.saved_full++;
		return;
	}
	bin_del(f);
	c = carve(f, size, 0);
	if (c != f)
		bin_put(f);
	rec.spans[c].kind = SP_CHILD;
	rec.spans[c].pc = SAVED_PC;
	rec.spans[c].child = o->child;
	o->child = c;
	rec.used += size;
	rec.saved_total += size;
	rec.saved_bytes += size;
	v = (struct saved *)(rec.code + rec.spans[c].start);
	v->covered = covered;
	v->count = count;
	v->t1 = rec.env.t1;
	v->img = rec.env.img;
	v->t1_sig = t1_sig(o->pc);
	v->ff_lo = ff_lo;
	v->ff_n = ff_n;
	saved_put(v->words, word, covered, count, ff_lo, ff_n);
}

/* The saved words of block s, or NULL */
static struct saved *span_saved(const struct span *s)
{
	for (u32 c = s->child; c; c = rec.spans[c].child)
		if (rec.spans[c].pc == SAVED_PC)
			return (struct saved *)(rec.code + rec.spans[c].start);
	return NULL;
}

/* Bytes of dormant block s with its built paths, without saved words */
static u32 dormant_size(const struct span *s)
{
	u32 n = s->size;

	for (u32 c = s->child; c; c = rec.spans[c].child)
		if (rec.spans[c].pc != SAVED_PC)
			n += rec.spans[c].size;
	return n;
}

static void dormant_del(u32 id)
{
	struct span *s = &rec.spans[id];
	u32 word = 0;

	/* Dormant blocks have RAM pcs. */
	ram_word(s->pc, &word);
	if (s->bprev)
		rec.spans[s->bprev].bnext = s->bnext;
	else
		rec.dormant[word / DGROUP_WORDS] = s->bnext;
	if (s->bnext)
		rec.spans[s->bnext].bprev = s->bprev;
	rec.dormant_bytes -= dormant_size(s);
}

static void retire(u32 id, int unlinked);

/* Keeps block id of an invalidated page; the caller cleared the links
   into it. */
static void dormant(u32 id)
{
	struct span *s = &rec.spans[id];
	u16 *head;
	u32 word;

	if (!id || s->kind != SP_BLOCK || !ram_word(s->pc, &word))
		return;
	if (!span_saved(s) || (s32)(rec.compiles - rec.pressure_until) < 0) {
		retire(id, 1);
		return;
	}
	if (rec.blocks[word] == code_addr(span_body(s)))
		rec.blocks[word] = 0;
	s->kind = SP_DORMANT;
	rec_epoch++;
	/* Its links leave the lists that invalidations and new blocks walk;
	   revive() puts them back. */
	for (u32 i = s->out; i != NO_OUT; i = rec.links[i].out_next)
		link_detach(i);
	head = &rec.dormant[word / DGROUP_WORDS];
	s->bprev = 0;
	s->bnext = *head;
	if (*head)
		rec.spans[*head].bprev = id;
	*head = id;
	rec.dormant_bytes += dormant_size(s);
}

/* Retires owner id: takes it out of the block or step table and clears
   the links into it (unless the caller did: unlinked), so nothing new
   reaches it. Its bytes, children and outgoing link records stay until
   drain(): code may still run in it. */
static void retire(u32 id, int unlinked)
{
	struct span *s = &rec.spans[id];
	u8 *body;
	u32 word;

	if (!id || (s->kind != SP_BLOCK && s->kind != SP_STEP && s->kind != SP_DORMANT))
		return;
	body = span_body(s);
	if (s->kind == SP_DORMANT)
		dormant_del(id);
	else if (s->kind == SP_BLOCK) {
		if (ram_word(s->pc, &word) && rec.blocks[word] == code_addr(body)) {
			rec.blocks[word] = 0;
			if (!unlinked)
				unlink_block(s->pc);
		}
	} else {
		struct step *set = step_set(s->pc);

		for (int k = 0; k < 2; k++)
			if (set[k].valid && set[k].body == body)
				set[k].valid = 0;
	}
	s->kind = SP_DEAD;
	rec_epoch++;
	s->bnext = 0;
	if (rec.dead_tail)
		rec.spans[rec.dead_tail].bnext = id;
	else
		rec.dead_head = id;
	rec.dead_tail = id;
	rec.retires++;
}

/* Frees the retired owners, with their children and outgoing link
   records, when no generated code runs. After a failed publication the
   bytes stay; the dispatcher flushes. */
static void drain(void)
{
	u32 id;

	if (rec.failed || rec_depth)
		return;
	while ((id = rec.dead_head)) {
		struct span *s = &rec.spans[id];
		u32 c, n;

		rec.dead_head = s->bnext;
		if (!rec.dead_head)
			rec.dead_tail = 0;
		for (u32 i = s->out; i != NO_OUT; i = rec.links[i].out_next)
			link_del(i);
		for (c = s->child; c; c = n) {
			n = rec.spans[c].child;
			span_free(c);
		}
		span_free(id);
	}
}

/* Retires all owners of region r and frees them. */
static void region_retire(u32 r)
{
	for (u32 id = rec.region_first[r]; id; id = rec.spans[id].next)
		retire(id, 0);
	drain();
}

static u32 hint_get(u32 pc)
{
	const struct hint *h = &rec.hints[pc >> 2 & (HINTS - 1)];

	return h->pc == pc ? h->size : 0;
}

static void hint_put(u32 pc, u32 size)
{
	struct hint *h = &rec.hints[pc >> 2 & (HINTS - 1)];

	h->pc = pc;
	h->size = size;
}

/* Live bytes of region r: blocks, step blocks and built paths */
static u32 region_live(u32 r)
{
	u32 live = 0;

	for (u32 q = rec.region_first[r]; q; q = rec.spans[q].next)
		if (rec.spans[q].kind == SP_BLOCK || rec.spans[q].kind == SP_STEP
		    || (rec.spans[q].kind == SP_CHILD && rec.spans[q].pc != SAVED_PC))
			live += rec.spans[q].size;
	return live;
}

/* The code region to retire for room, not the cursor's: with
   RV32REC_VICTIM_LIVE 0 the one the cursor left longest ago; 1 the one
   with the fewest live bytes (dormant ones go first); 2 that among the
   older half. Ties go to the older one. */
static u32 victim_region(void)
{
	u32 n = code_regions(), id = (rec.region + 1) % n, best = ~0u;

	for (u32 r = 0; r < n; r++) {
		u32 live = 0, older = 0;

		if (r == rec.region)
			continue;
		if (RV32REC_VICTIM_LIVE == 2) {
			for (u32 q = 0; q < n; q++)
				older += q != rec.region && q != r && rec.region_age[q] < rec.region_age[r];
			/* Not among the older half of the n - 1 candidates */
			if (older >= n / 2)
				continue;
		}
		if (RV32REC_VICTIM_LIVE)
			live = region_live(r);
		if (live < best || (live == best && rec.region_age[r] < rec.region_age[id])) {
			best = live;
			id = r;
		}
	}
	return id;
}

/* The free span for a translation: the cursor when it has need bytes
   and the lazy reserve; else, with fit, a hole of fit bytes; else a new
   cursor: the largest free span, or the next region once its code is
   retired. Returns 0 when the cache must be flushed. */
static u32 room_take(size_t need, u32 fit)
{
	size_t reserve = rec.env.lazy ? BUILD_RESERVE : 0;
	u32 id;

	for (u32 tries = 0; tries <= rec.regions && !rec.failed; tries++) {
		if (rec.span_free_n >= 4) {
			if (rec.spans[rec.cursor].size >= need + reserve)
				return rec.cursor;
			if (fit && (id = bin_fit(-1, fit)))
				return id;
			if ((id = cursor_find())) {
				cursor_set(id);
				rec.cursor_moves++;
				continue;
			}
		} else
			rec.span_short++;
		if (code_regions() < 2)
			break;
		id = victim_region();
		region_retire(id);
		if (rec.failed)
			break;
		/* A region just emptied takes code without the lazy reserve. */
		reserve = 0;
		if (RV32REC_PRESSURE_RETIRES < 2
		    || rec.compiles - rec.retire_at < RV32REC_PRESSURE_COMPILES)
			rec.pressure_until = rec.compiles + RV32REC_PRESSURE_COMPILES;
		rec.retire_at = rec.compiles;
		rec.recycles++;
		STAT(recycles, 1);
		/* One free span unless a child outlived its owner */
		id = rec.region_first[id];
		if (rec.spans[id].kind == SP_FREE)
			cursor_set(id);
	}
	return 0;
}

/* Splits the code area after the shared code into regions, writes a
   copy of the shared routines at each region start and makes each
   region's code one free span. */
static void regions_reset(void)
{
	size_t total = rec.code_end - rec.code_start;

	if (!rec.region_size)
		rec.region_size = RV32REC_REGION_KB * 1024;
	/* Equal regions of at most region_size, so that jal reaches the
	   routine copy from all code in a region */
	rec.regions = (total + rec.region_size - 1) / rec.region_size;
	if (rec.regions > REGIONS_MAX)
		rec.regions = REGIONS_MAX;
	rec.region_step = (total / rec.regions) & ~(size_t)3;
	rec.copy_size = 0;
	for (u32 r = 0; r < rec.regions; r++) {
		u8 *p = region_start(r);
		struct rv32rec_env e = rec.env;
		size_t n = rec.env.shared_size
			? rv32rec_shared(p, code_addr(p), region_limit(r) - p, &e) : 0;

		if (n && !rv32rec_exec_publish(p, n))
			rec.failed = 1;
		n = (n + 3) & ~(size_t)3;
		assert(!r || n == rec.copy_size);
		rec.copy_size = n;
	}
	memset(rec.gran, 0, (((rec.code_end - rec.code) >> GRAN_SHIFT) + 1) * sizeof(*rec.gran));
	memset(rec.bins, 0, REGIONS_MAX * sizeof(*rec.bins));
	rec.span_free = 0;
	rec.span_free_n = 0;
	for (u32 id = rec.span_count - 1; id; id--) {
		memset(&rec.spans[id], 0, sizeof(rec.spans[id]));
		span_drop(id);
	}
	for (u32 r = 0; r < rec.regions; r++) {
		u32 id = span_new();
		struct span *s = &rec.spans[id];

		s->start = region_code(r) - rec.code;
		s->size = region_limit(r) - region_code(r);
		s->region = r;
		s->prev = s->next = s->child = 0;
		s->out = NO_OUT;
		rec.region_first[r] = id;
		gran_set(s->start, s->size, id);
		if (r)
			bin_put(id);
	}
	rec.data_region = rec.regions >= rv32rec_data_regions && rec.regions > 1
		? rec.regions - 1 : 0;
	memset(rec.region_age, 0, REGIONS_MAX * sizeof(*rec.region_age));
	memset(rec.dormant, 0, DGROUPS * sizeof(*rec.dormant));
	memset(rec.inv_seen, 0, PAGES);
	rec.dormant_bytes = 0;
	rec.age = rec.region_age[0] = 1;
	rec.cursor = rec.region_first[0];
	rec.dead_head = rec.dead_tail = 0;
	rec.used = 0;
	rec.saved_bytes = 0;
	rec.pressure_until = rec.compiles;
	rec.retire_at = rec.compiles - RV32REC_PRESSURE_COMPILES;
	cursor_sync();
}

/* T1 guarded loads: on; failures since boot, the words of rebuilt
   blocks and the failures whose access page is clean while the next page
   has a tag (the pair tag fails a guard that may not reach that page);
   the failing block's pc and access pc (written by generated code); the
   failed guards (struct rv32rec_t1_no) */
#ifdef RV32REC_T1_TEST
int rv32rec_t1_on;	/* host tests choose it (RV32REC_TEST_T1) */
#else
int rv32rec_t1_on = 1;
#endif
#ifdef RV32REC_T1_TEST
static int rv32rec_img_on = 1;
static int rv32rec_store_bits_on = 1;
static int rv32rec_near_on = 1;
#else
#define rv32rec_img_on		1
#define rv32rec_store_bits_on	1
#endif
#ifdef RV32REC_T1_TEST
static int rv32rec_tick_on = 2;
#endif
static struct rv32rec_tick rec_tick = { .st = 1 };
#define tick_on()	(rec_tick.on)
#define tick_inline	inline __attribute__((always_inline))
unsigned rv32rec_t1_fails, rv32rec_t1_rewords, rv32rec_t1_pair_fails;
static u32 rec_t1_fail[2];
static EXT_RAM_BSS_ATTR struct rv32rec_t1_no rec_t1_no[RV32REC_T1_NO];
/* Failures per block (by pc hash); at T1_FAIL_MAX the whole block. A
   collision restarts the count. */
#define T1_COUNT_N	256
static struct {
	u32 block, n;
} rec_t1_count[T1_COUNT_N];
#define T1_FAIL_MAX	4
#define T1_COUNT_SLOT(pc)	(((pc) >> 2) * 0x9e3779b1u >> 24)
/* Slots of rec.t1_sigs */
#define T1_SIG_N	4096
#define T1_SIG_SLOT(pc)	(((pc) >> 2) * 0x9e3779b1u >> 20)
/* After more than T1_FLUSH_FAILS counted failures within T1_WINDOW
   compiles, new blocks have no T1 until the next flush. Counted: a block
   failing again, and a failure that replaces another block's entry in
   rec_t1_count or rec_t1_no (blocks that collide and fail in turn). */
#define T1_FLUSH_FAILS	32
#define T1_WINDOW	1024
static unsigned rec_t1_flush_fails, rec_t1_window;
static u8 rec_t1_off;
/* The block to drop outside generated code, and its rebuild */
static u32 rec_t1_drop, rec_t1_redo;
static u8 rec_t1_dropping, rec_t1_redoing;

/* Empties the failure memory; T1 on again. */
static void t1_reset(void)
{
	for (unsigned k = 0; k < RV32REC_T1_NO; k++)
		rec_t1_no[k].block = RV32REC_T1_EMPTY;
	if (rec.t1_sigs)
		memset(rec.t1_sigs, 0, T1_SIG_N * sizeof(*rec.t1_sigs));
	for (unsigned k = 0; k < T1_COUNT_N; k++)
		rec_t1_count[k].block = RV32REC_T1_EMPTY;
	rec_t1_flush_fails = rec_t1_window = 0;
	rec_t1_off = 0;
	rec_t1_dropping = rec_t1_redoing = 0;
}

/* A recorded failed guard in its block's t1_sigs entry */
static u32 t1_mix(u32 block, u32 at)
{
	return (block ^ at * 0x9e3779b1u) * 0x85ebca6bu + 1;
}

/* Records a failed guard; 1 when it replaced another entry. */
static int t1_no_put(u32 block, u32 at)
{
	struct rv32rec_t1_no *e = &rec_t1_no[RV32REC_T1_SLOT(block, at)];
	int lost = e->block != RV32REC_T1_EMPTY && (e->block != block || e->at != at);

	if (rec.t1_sigs) {
		if (e->block != RV32REC_T1_EMPTY)
			rec.t1_sigs[T1_SIG_SLOT(e->block)] ^= t1_mix(e->block, e->at);
		rec.t1_sigs[T1_SIG_SLOT(block)] ^= t1_mix(block, at);
	}
	e->block = block;
	e->at = at;
	return lost;
}

/* Records the failed guard at q of block p, which is dropped. */
static void t1_fail(u32 p, u32 q)
{
	unsigned c = T1_COUNT_SLOT(p);
	int counted = 0;
	u32 word;

	rec_epoch++;
	if (rec_t1_count[c].block != p) {
		counted = rec_t1_count[c].block != RV32REC_T1_EMPTY;
		rec_t1_count[c].block = p;
		rec_t1_count[c].n = 0;
	}
	if (++rec_t1_count[c].n >= 2)
		counted = 1;
	if (rec_t1_count[c].n >= T1_FAIL_MAX)
		q = RV32REC_T1_ALL;
	counted |= t1_no_put(p, q);
	/* The dispatcher runs the access and goes on at q + 4, whose block
	   would guard the same base again. */
	if (ram_word(rec_t1_fail[1], &word)) {
		u32 code = SWAPu32(((u32 *)psxRegs.ptrs.psxM)[word]), r = code >> 21 & 31;
		u32 a = psxRegs.GPR.r[r] + (s16)code, w;

		counted |= t1_no_put(rec_t1_fail[1] + 4, RV32REC_T1_BASE(r));
		if (ram_word(a, &w) && !rec.page_code[w / PAGE_WORDS]
		    && w / PAGE_WORDS + 1 < PAGES && rec.page_code[w / PAGE_WORDS + 1])
			rv32rec_t1_pair_fails++;
	}
	rec_t1_drop = p;
	rec_t1_dropping = 1;
	rv32rec_t1_fails++;
#ifdef PCSX_PORT_PROFILE
	SysPrintf("RV32 T1: guard failed in block %08x at %08x (%u, %u pair)\n", p,
		rec_t1_fail[1], rv32rec_t1_fails, rv32rec_t1_pair_fails);
#endif
	if (counted && ++rec_t1_flush_fails == T1_FLUSH_FAILS + 1) {
		rec_t1_off = 1;
		SysPrintf("RV32 T1: off until the next flush (%u failures)\n", T1_FLUSH_FAILS + 1);
	}
}

/* Drops the block of the last failed guard, outside generated code. */
static void t1_drop(void)
{
	u32 pc = rec_t1_drop, word;

	rec_epoch++;
	rec_t1_dropping = 0;
	if (!ram_word(pc, &word) || !find_block(pc))
		return;
	retire(span_at(rec.blocks[word] - rec.code_addr), 0);
	rec_t1_redo = pc;
	rec_t1_redoing = 1;
}

/* The only writer of page_code; it keeps page_pair. */
static void page_set(u32 p, u8 bits)
{
	if (rec.page_code[p] != bits)
		rec_epoch++;
	rec.page_code[p] = bits;
	rec.page_pair[p] = bits | (p + 1 < PAGES ? rec.page_code[p + 1] : 0);
	if (p)
		rec.page_pair[p - 1] = rec.page_code[p - 1] | bits;
}

static void flush_all(void)
{
	rec_epoch++;
	/* Also after a reset or a state load */
	rv32rec_gte_forget();
	if (!rec.enabled)
		return;
	regions_reset();
	memset(rec.blocks, 0, RAM_WORDS * sizeof(*rec.blocks));
	memset(rec.code_bits, 0, RAM_WORDS / 8);
	for (unsigned p = 0; p < PAGES; p++)
		page_set(p, rec.page_code[p] & ~RV32REC_PAGE_CODE);
	memset(rec.spill, 0, sizeof(rec.spill));
	memset(rec.link_head, 0xff, sizeof(rec.link_head));
	memset(link_chains(), 0xff, TCHAINS * sizeof(u16));
	rec.link_free = NO_LINK;
	rec.link_used = 0;
	rec.link_n = 0;
	memset(region_links(), 0, REGIONS_MAX * sizeof(u16));
	rec.link_short = rec.link_lost_over = 0;
	rec.link_lost_n = 0;
	t1_reset();
	rec.block_count = rec.guest_words = rec.covered_words = 0;
	memset(rec.steps, 0, sizeof(rec.steps));
	rec_dirty = 1;
	/* Linked code may still be running; its next branch exits. */
	psxRegs.next_interupt = psxRegs.cycle;
	STAT(flushes, 1);
}

static int dormant_trim(void);

/* Free records that link_recover() leaves: a block's worth, at least
   an eighth of the table */
#define LINK_ROOM	(RV32REC_MAX_EXITS > LINKS / 8 ? RV32REC_MAX_EXITS : LINKS / 8)

/* With no generated code running and no body held: when exits found no
   record (rec.link_short) or a block's worth is not free, retires the
   code region whose owners hold the most records, other than the
   cursor's, until LINK_ROOM are free; without one, flushes. Then the
   owners that lost an exit are retired, so that they are built again
   with records. */
static void link_recover(void)
{
	if (rec_depth || rec.failed
	    || (!rec.link_short && LINKS - rec.link_n >= RV32REC_MAX_EXITS))
		return;
	rec.link_recovers++;
	drain();
	/* Dormant blocks first, as compile() does */
	while (!rec.failed && LINKS - rec.link_n < LINK_ROOM && dormant_trim())
		;
	while (!rec.failed && LINKS - rec.link_n < LINK_ROOM) {
		u32 n = code_regions(), r = ~0u;

		for (u32 q = 0; q < n; q++)
			if (q != rec.region && region_links()[q]
			    && (r == ~0u || region_links()[q] > region_links()[r]))
				r = q;
		if (r == ~0u || rec.link_lost_over) {
			/* Also clears the lost owners */
			flush_all();
			return;
		}
		u32 before = rec.link_n;

		region_retire(r);
		rec.link_retires++;
		/* No record came back: stop with a flush */
		if (!rec.failed && rec.link_n >= before) {
			flush_all();
			return;
		}
	}
	if (rec.failed)
		return;
	if (rec.link_lost_over) {
		flush_all();
		return;
	}
	for (u32 k = 0; k < rec.link_lost_n && !rec.failed; k++) {
		u32 id = link_lost()[k][0];

		if (rec.spans[id].gen == link_lost()[k][1])
			retire(id, 0);
	}
	if (rec.failed)
		return;
	drain();
	rec.link_short = 0;
	rec.link_lost_n = 0;
}

_Static_assert(PSXM_SHIFT >= 12, "a LUT entry spans whole pages");

/* Sets RV32REC_PAGE_NOWRITE from the write LUT: on the pages that some
   alias in KUSEG, KSEG0 or KSEG1 does not write as RAM. */
static void page_write(void)
{
	static const u32 segs[] = { 0, 0x80000000, 0xa0000000 };
	const uintptr_t *lut = psxRegs.ptrs.memWLUT;
	uintptr_t ram = (uintptr_t)psxRegs.ptrs.psxM;
	u32 step = 1u << PSXM_SHIFT, n = step / (PAGE_WORDS * 4);

	for (u32 off = 0; off < 0x200000; off += step) {
		u32 page = off / (PAGE_WORDS * 4);
		u8 bit = 0;

		for (u32 m = 0; m < 0x800000; m += 0x200000)
			for (unsigned s = 0; s < 3; s++) {
				u32 a = segs[s] + m + off;

				if (!lut || lut[a >> PSXM_SHIFT] != ram + off - a)
					bit = RV32REC_PAGE_NOWRITE;
			}
		for (u32 p = page; p < page + n; p++)
			page_set(p, (rec.page_code[p] & RV32REC_PAGE_CODE) | bit);
	}
}

/* Keeps the blocks that start in page dormant and retires the step
   blocks of its pcs. Generated code may be running: their bytes stay. */
static void invalidate_page(u32 page)
{
	u32 *b = &rec.blocks[page * PAGE_WORDS];

	rec.inv_seen[page] = 1;
	for (u32 k = 0; k < PAGE_WORDS; k++)
		if (b[k]) {
			dormant(span_at(b[k] - rec.code_addr));
			b[k] = 0;
		}
	/* After the blocks: the links of the page's own blocks stay. */
	walk_links(page);
	memset(&rec.code_bits[page * PAGE_WORDS / 32], 0, PAGE_WORDS / 8);
	rec.spill[page] = 0;
	if (page && rec.spill[page - 1]) {
		/* Blocks of the page before still cover its first words: their
		   writes keep going through Clear. */
		rec.code_bits[page * PAGE_WORDS / 32] |= (1u << rec.spill[page - 1]) - 1;
	} else
		page_set(page, rec.page_code[page] & ~RV32REC_PAGE_CODE);
	for (unsigned s = 0; s < STEPS; s++) {
		u32 w;

		if (rec.steps[s].valid && ram_word(rec.steps[s].pc, &w)
		    && w / PAGE_WORDS == page) {
			if (rec.steps[s].body)
				retire(span_at(rec.steps[s].body - rec.code), 1);
			rec.steps[s].valid = 0;
		}
	}
	rec_dirty = 1;
	STAT(pages, 1);
}

/* Schedules an IRQ/Cause check at the next branch when needed. */
static void irq_check(psxRegisters *regs)
{
	int pending;

	pending = !!(psxHu32(0x1070) & psxHu32(0x1074));
	if ((pending && (regs->CP0.n.SR & 0x401) == 0x401)
	    || pending != !!(regs->CP0.n.Cause & 0x400)
	    /* The dispatcher drops code built for the old HLE vsync check. */
	    || regs->biosBranchCheck != rec.env.bios_check)
		regs->next_interupt = regs->cycle;
}

/* Cap the lookahead to keep the division 32-bit. */

/* Instructions to the next event or lookahead limit; at least 0. */
static s32 budget_of(const psxRegisters *regs)
{
	s32 d = regs->next_interupt - regs->cycle;
	u32 step = regs->subCycleStep;

	if (d <= 0)
		return 0;
	if (d > RV32REC_BUDGET_CYCLES)
		d = RV32REC_BUDGET_CYCLES;
	/* Ticks: s3 >= d << sh exactly when (s3 << q) + the low q bits of
	   subCycle reach d << 16, as they never carry */
	if (tick_on())
		return d << rec_tick.sh;
	/* The smallest n with subCycle + n * step >= d << 16 */
	return (((u32)d << 16) - regs->subCycle + step - 1) / step;
}

/* The budget for generated code: 0 in a callback, so that it leaves at
   every unit boundary. */
static s32 budget(const psxRegisters *regs)
{
	return rec_callback ? 0 : budget_of(regs);
}

/* Set by memory helpers for generated code. */
static s32 rec_budget;

/* Cycles that helpers added since the last entry (mem_done()) */
static u32 rec_moved;

/* Read by the callback entry; left > 0 selects it in enter(). */
static struct rv32rec_cb rec_cb;

/* Sets rec_budget, and in a callback the event budget that the callback
   entry checks at unit boundaries. */
static void budget_set(const psxRegisters *regs)
{
	rec_budget = budget(regs);
	if (rec_callback)
		rec_cb.budget = budget_of(regs);
}

/* A JR or JALR site's descriptor at its training exit, or 0 */
static u32 rec_jrc;

/* Set by an overflow exit in a delay slot */
static struct rv32rec_fault rec_fault;

/* Values of loads pending in generated code; see struct pend. Only
   generated code uses them: every exit moves pending loads to the
   interpreter slots, so they mean nothing outside generated frames. */
static u32 rec_pend[2];

/* Adds n instructions to the cycle count, as addCycle() does; negative n
   removes them again. */
static void add_insns(psxRegisters *regs, s32 n)
{
	s64 t = regs->subCycle + (s64)n * regs->subCycleStep;

	regs->cycle += (u32)(t >> 16);
	regs->subCycle = t & 0xffff;
}

/* Runs the instruction at pc as the interpreter does, without running
   further instructions for a pending load: the dispatcher runs those. */
static void exec_one(psxRegisters *regs)
{
	assert(!rec_depth);
	execIOne(regs);
	irq_check(regs);
}

/* The interpreter's instruction step up to its operation, for C that
   runs an instruction directly: the cycle, the load slot step and pc.
   Not with precise exceptions (breakpoint checks); 0, with nothing done,
   unless pc is in RAM and the fetched word's bits in mask are want. */
static int step_begin(psxRegisters *regs, u32 *code, u32 mask, u32 want)
{
	u32 word;

	if (Config.PreciseExceptions || regs != &psxRegs || !ram_word(regs->pc, &word))
		return 0;
	/* The word the interpreter would fetch */
	*code = regs->ptrs.intFetch(regs, regs->ptrs.memRLUT, regs->pc);
	if ((*code & mask) != want)
		return 0;
	/* As addCycle() */
	regs->subCycle += regs->subCycleStep;
	regs->cycle += regs->subCycle >> 16;
	regs->subCycle &= 0xffff;
	{
		int sel = regs->dloadSel;

		regs->GPR.r[regs->dloadReg[sel]] = regs->dloadVal[sel];
		regs->dloadVal[sel] = regs->dloadReg[sel] = 0;
		regs->dloadSel ^= 1;
		regs->GPR.r[0] = 0;
	}
	regs->pc += 4;
	regs->code = *code;
	return 1;
}

/* Applies both pending loads, as dloadFlush() */
static void loads_flush(psxRegisters *regs)
{
	regs->GPR.r[regs->dloadReg[0]] = regs->dloadVal[0];
	regs->GPR.r[regs->dloadReg[1]] = regs->dloadVal[1];
	regs->dloadVal[0] = regs->dloadVal[1] = 0;
	regs->dloadReg[0] = regs->dloadReg[1] = 0;
	regs->GPR.r[0] = 0;
}

/* SYSCALL at pc as psxSYSCALL() raises it: 0 when it needs the
   interpreter */
static int syscall_direct(psxRegisters *regs)
{
	u32 code;

	if (!step_begin(regs, &code, 0xfc00003f, 0x0c))
		return 0;
	/* As intException() */
	loads_flush(regs);
	regs->pc -= 4;
	psxException(R3000E_Syscall << 2, regs->branching, &regs->CP0);
	regs->branching = R3000A_BRANCH_NONE_OR_EXCEPTION;
	psxBranchTest();
	return 1;
}

/* MFC0 at pc as psxMFC0() runs it, its value in a load slot: 0 for other
   COP0 operations and registers that raise an exception */
static int mfc0_direct(psxRegisters *regs)
{
	u32 word, code, rt;
	int sel;

	if (!ram_word(regs->pc, &word))
		return 0;
	code = SWAPu32(((u32 *)regs->ptrs.psxM)[word]);
	/* The fetched word must be this one: its rd decides the exception */
	if ((code & 0xffe00000) != 0x40000000
	    || 0x00000417u >> (code >> 11 & 31) & 1
	    || !step_begin(regs, &code, ~0u, code))
		return 0;
	rt = code >> 16 & 31;
	sel = regs->dloadSel ^ 1;
	regs->dloadReg[sel] = rt;
	regs->dloadVal[sel] = rt ? regs->CP0.r[code >> 11 & 31] : 0;
	if (regs->dloadReg[sel ^ 1] == rt)
		regs->dloadVal[sel ^ 1] = regs->dloadReg[sel ^ 1] = 0;
	return 1;
}

/* A byte, halfword or word load or store at pc as the interpreter's
   psxLB() .. psxSW() run it, through the memory helpers: 0 for other
   words */
static int mem_direct(psxRegisters *regs)
{
	u32 word, code, op, rt, addr, v;
	int sel;

	if (!ram_word(regs->pc, &word))
		return 0;
	code = SWAPu32(((u32 *)regs->ptrs.psxM)[word]);
	op = code >> 26;
	/* LB LH LW LBU LHU SB SH SW */
	if (op < 0x20 || op > 0x2b || !(0x00000b3bu >> (op - 0x20) & 1)
	    || !step_begin(regs, &code, ~0u, code))
		return 0;
	rt = code >> 16 & 31;
	addr = regs->GPR.r[code >> 21 & 31] + (s16)code;
	switch (op) {
	case 0x28: psxMemWrite8(regs, addr, regs->GPR.r[rt]); return 1;
	case 0x29: psxMemWrite16(regs, addr, regs->GPR.r[rt]); return 1;
	case 0x2b: psxMemWrite32(regs, addr, regs->GPR.r[rt]); return 1;
	case 0x20: v = (s8)psxMemRead8(regs, addr); break;
	case 0x24: v = psxMemRead8(regs, addr); break;
	case 0x21: v = (s16)psxMemRead16(regs, addr & ~1); break;
	case 0x25: v = psxMemRead16(regs, addr & ~1); break;
	default: v = psxMemRead32(regs, addr & ~3); break;
	}
	sel = regs->dloadSel ^ 1;
	regs->dloadReg[sel] = rt;
	regs->dloadVal[sel] = rt ? v : 0;
	if (regs->dloadReg[sel ^ 1] == rt)
		regs->dloadVal[sel ^ 1] = regs->dloadReg[sel ^ 1] = 0;
	return 1;
}

/* The HLE BIOS exception vector at 0x80 and the handler at 0xc80 up to
   its HLE op, as psxbios.c installs them. */
#define VEC_HANDLER	0xc80
#define VEC_HLE		0xd30
#define VEC_INSNS	(4 + (VEC_HLE - VEC_HANDLER) / 4)

static const u32 vec_code[4] = {
	0x3c1a0000, 0x275a0000 + VEC_HANDLER, 0x03400008, 0,	/* j 0xc80 */
};
static const u32 handler_code[(VEC_HLE - VEC_HANDLER) / 4 + 1] = {
	[0x10 / 4] = 0x8c1a0108,	/* lw k0, 0x108(zero): PCB */
	[0x18 / 4] = 0x8f5a0000,	/* lw k0, 0(k0): TCB */
	[0x20 / 4] = 0x275a0008,	/* addiu k0, k0, 8 */
	[0x24 / 4] = 0xaf5f007c,	/* sw ra, 0x7c(k0) */
	[0x28 / 4] = 0xaf410004,	/* sw at, 4(k0) */
	[0x2c / 4] = 0xaf420008,	/* sw v0, 8(k0) */
	[0x30 / 4] = 0xaf43000c,	/* sw v1, 0xc(k0) */
	[0x60 / 4] = 0x40037000,	/* mfc0 v1, EPC */
	[0x64 / 4] = 0x40026800,	/* mfc0 v0, Cause */
	[0x6c / 4] = 0xaf430080,	/* sw v1, 0x80(k0) */
	[0xb0 / 4] = (0x3bu << 26) | hleop_exception,
};

/* Returns nonzero and the RAM byte offset when size bytes at addr are
   word-aligned RAM without a mirror wrap. */
static int ram_range(u32 addr, u32 size, u32 *off)
{
	u32 first, last;

	if ((addr & 3) || !ram_word(addr, &first)
	    || !ram_word(addr + size - 4, &last) || last != first + (size - 4) / 4)
		return 0;
	*off = first * 4;
	return 1;
}

static int overlap(u32 a, u32 asize, u32 b, u32 bsize)
{
	return a < b + bsize && b < a + asize;
}

/* After a SYSCALL exception for the HLE BIOS critical section calls
   (a0 = 1 or 2), runs the vector and handler code up to the HLE op with
   the guest's effects, then the HLE op. Returns 0 and changes nothing when
   the code differs, debug breakpoints are enabled, an event or the HLE
   vsync check could be due before the HLE op, or the TCB stores could reach that code, the PCB pointers
   or translated code. */
static void exec_hle(psxRegisters *regs, u32 code);

static int run_vector(psxRegisters *regs)
{
	u32 *ram = (u32 *)regs->ptrs.psxM;
	u32 pcb, pcb_off, tcb, tcb_off, check, i;
	s64 t;

	if (!Config.HLE || rec.env.precise || regs->stop
	    || regs->pc != 0x80000080 || regs->cpuInRecursion
	    || regs->dloadReg[0] || regs->dloadReg[1]
	    || (regs->CP0.n.Cause >> 2 & 31) != R3000E_Syscall
	    || (regs->CP0.n.SR & (1u << 16)) || (regs->CP0.n.DCIC & (1u << 23))
	    || regs->GPR.n.a0 - 1 > 1)
		return 0;
	/* Generated code would test events at the jr exit. */
	t = regs->subCycle + (s64)VEC_INSNS * regs->subCycleStep;
	if ((s32)(regs->cycle + (u32)(t >> 16) - regs->next_interupt) >= 0)
		return 0;
	check = regs->biosBranchCheck & 0x1fffffff;
	if (check - 0x80 < 0x10 || check - VEC_HANDLER <= VEC_HLE - VEC_HANDLER)
		return 0;
	for (i = 0; i < 4; i++)
		if (SWAPu32(ram[0x80 / 4 + i]) != vec_code[i])
			return 0;
	for (i = 0; i < sizeof(handler_code) / 4; i++)
		if (SWAPu32(ram[VEC_HANDLER / 4 + i]) != handler_code[i])
			return 0;
	pcb = SWAPu32(ram[0x108 / 4]);
	if (!ram_range(pcb, 4, &pcb_off))
		return 0;
	tcb = SWAPu32(ram[pcb_off / 4]);
	/* Stores reach TCB words 3 to 34. */
	if (!ram_range(tcb + 12, 0x80, &tcb_off)
	    || overlap(tcb_off, 0x80, 0x80, 0x10)
	    || overlap(tcb_off, 0x80, VEC_HANDLER, VEC_HLE + 4 - VEC_HANDLER)
	    || overlap(tcb_off, 0x80, 0x108, 4) || overlap(tcb_off, 0x80, pcb_off, 4)
	    || rec.page_code[tcb_off / 4 / PAGE_WORDS]
	    || rec.page_code[(tcb_off + 0x7c) / 4 / PAGE_WORDS])
		return 0;

	regs->GPR.n.k0 = tcb + 8;
	ram[tcb_off / 4 + 0x7c / 4 - 1] = SWAPu32(regs->GPR.n.ra);
	ram[tcb_off / 4] = SWAPu32(regs->GPR.n.at);
	ram[tcb_off / 4 + 1] = SWAPu32(regs->GPR.n.v0);
	ram[tcb_off / 4 + 2] = SWAPu32(regs->GPR.n.v1);
	regs->GPR.n.v1 = regs->CP0.n.EPC;
	regs->GPR.n.v0 = regs->CP0.n.Cause;
	ram[tcb_off / 4 + 0x80 / 4 - 1] = SWAPu32(regs->GPR.n.v1);
	add_insns(regs, VEC_INSNS);
	regs->pc = VEC_HLE;
	exec_hle(regs, handler_code[(VEC_HLE - VEC_HANDLER) / 4]);
	return 1;
}

/* SYSCALL at pc, with the HLE vector. */
static void exec_syscall(psxRegisters *regs)
{
	if (syscall_direct(regs))
		irq_check(regs);
	else
		exec_one(regs);
	if (run_vector(regs))
		STAT(vectors, 1);
}

/* Runs the HLE op at pc through the core's direct HLE entry. */
static void exec_hle(psxRegisters *regs, u32 code)
{
	u32 op = code & 0x03ffffff, fetched;

	assert(!rec_depth);
	/* As execIHle() and psxHLE() without a breakpoint */
	if (Config.HLE && op < hleop_count_
	    && (regs->CP0.n.DCIC & 0x01800000) != 0x01800000
	    && step_begin(regs, &fetched, ~0u, code)) {
		loads_flush(regs);
		psxHLEt[op]();
		regs->branchSeen = R3000A_BRANCH_HLE_RETURN;
	} else
		execIHle(regs, code);
	irq_check(regs);
}

/* How requests run SYSCALL and HLE ops; tests replace them. */
static void (*request_syscall)(psxRegisters *regs) = exec_syscall;
static void (*request_hle)(psxRegisters *regs, u32 code) = exec_hle;

_Static_assert(RV32REC_X_BRANCH < RV32REC_X_EXEC && RV32REC_X_DUE < RV32REC_X_EXEC
	&& RV32REC_X_CUT < RV32REC_X_EXEC && RV32REC_X_JUMP < RV32REC_X_EXEC
	&& RV32REC_X_JUMPL < RV32REC_X_EXEC && RV32REC_X_DIRTY < RV32REC_X_EXEC
	&& RV32REC_X_OV < RV32REC_X_EXEC && RV32REC_X_OVBD < RV32REC_X_EXEC,
	"exits that are not requests come before RV32REC_X_EXEC");

/* Raises the overflow exception of the instruction at pc after an exit
   with RV32REC_X_OV or, in a delay slot, RV32REC_X_OVBD, as
   intExceptionInsn() and doBranch() do. The code has added the cycles of
   the instruction (and of its branch) and set code, and in a slot
   branching and rec_fault. Generated code has no pending load. */
static void raise_ov(psxRegisters *regs, int slot)
{
	/* A branch test may run nested code that changes rec_fault. */
	u32 target = rec_fault.target;

	/* psxException() uses the global psxRegs. */
	assert(regs == &psxRegs);
	/* The overflow exit has committed its pending load, as dloadFlush()
	   does; other pending loads leave through other exits. */
	assert(!(regs->dloadReg[0] | regs->dloadReg[1]));
	assert(slot ? regs->branching >= R3000A_BRANCH_NOT_TAKEN
		: regs->branching == R3000A_BRANCH_NONE_OR_EXCEPTION);
	/* pc is the faulting instruction, for EPC and the GTE check. */
	if (slot)
		regs->branchSeen = regs->branching;
	psxException(R3000E_Ov << 2 | (regs->code & 0x0c000000) << 2,
		regs->branching, &regs->CP0);
	regs->branching = R3000A_BRANCH_NONE_OR_EXCEPTION;
	psxBranchTest();
	/* doBranch() then sets Target and tests again. */
	if (slot) {
		regs->CP0.n.Target = target;
		psxBranchTest();
	}
	irq_check(regs);
}

/* Runs the instruction at pc for an exit with reason RV32REC_X_EXEC or
   later. */
static int step_request(psxRegisters *regs);
static u8 *step_body(psxRegisters *regs);

/* Runs the request. With step set, returns the step block it needs
   instead of running it. */
static u8 *request(psxRegisters *regs, int reason, int step)
{
	u32 word, code;

	if (reason == RV32REC_X_SYSCALL) {
		RUN(syscalls);
		request_syscall(regs);
		return NULL;
	}
	/* The HLE op may have been changed since the block was built. */
	if (reason == RV32REC_X_HLE && ram_word(regs->pc, &word)
	    && (code = SWAPu32(((u32 *)regs->ptrs.psxM)[word])) >> 26 == 0x3b) {
		RUN(hles);
		request_hle(regs, code);
		return NULL;
	}
	RUN(execs);
	if (reason == RV32REC_X_COP0 && mfc0_direct(regs)) {
		irq_check(regs);
		return NULL;
	}
	if (reason == RV32REC_X_EXEC || reason == RV32REC_X_GUARD) {
		/* SYSCALL in a request word, or an access whose slow path was
		   not built or whose T1 guard failed: the memory helpers run a
		   plain access, a step block the others */
		if (reason == RV32REC_X_EXEC && ram_word(regs->pc, &word)
		    && (SWAPu32(((u32 *)regs->ptrs.psxM)[word]) & 0xfc00003f) == 0x0c
		    && syscall_direct(regs)) {
			irq_check(regs);
			return NULL;
		}
		if (mem_direct(regs)) {
			irq_check(regs);
			return NULL;
		}
		if (step) {
			u8 *body = step_body(regs);

			if (body)
				return body;
		} else if (step_request(regs))
			return NULL;
	}
	exec_one(regs);
	return NULL;
}

static void run_request(psxRegisters *regs, int reason)
{
	request(regs, reason, 0);
}

/* Memory access for generated code, as in the interpreter without
   precise exceptions. Only I/O can raise an interrupt. */
static int is_ram(u32 addr)
{
	return (addr & 0x1fffffff) < 0x800000;
}

/* The pending part of s3 (or of s3 plus pending instructions) from
   generated code, in s3's unit: with ticks, s3 started at subCycle >> q,
   which stays while the code runs (helpers remove what they add). */
static tick_inline s32 s3_rel(const psxRegisters *regs, u32 s3)
{
	return tick_on() ? (s32)(s3 - (regs->subCycle >> rec_tick.q)) : (s32)s3;
}

/* Adds that part of s3 to the cycle count, as add_insns() does, and
   returns it for add_units(). Ticks: the cycle count takes s3 >> sh and
   subCycle the rest; its low q bits stay. */
static tick_inline s32 units_in(psxRegisters *regs, u32 s3)
{
	u32 q, sub, hi;

	if (!tick_on()) {
		add_insns(regs, (s32)s3);
		return (s32)s3;
	}
	q = rec_tick.q;
	sub = regs->subCycle;
	hi = sub >> q;
	regs->cycle += s3 >> rec_tick.sh;
	regs->subCycle = sub - (hi << q) + ((s3 << q) & 0xffff);
	return (s32)(s3 - hi);
}

/* add_insns() for n in s3's unit (units_in()); n may be negative */
static tick_inline void add_units(psxRegisters *regs, s32 n)
{
	u32 q, sub, hi, v;

	if (!tick_on()) {
		add_insns(regs, n);
		return;
	}
	q = rec_tick.q;
	sub = regs->subCycle;
	hi = sub >> q;
	v = hi + (u32)n;
	regs->cycle += (u32)((s32)v >> rec_tick.sh);
	regs->subCycle = sub - (hi << q) + ((v << q) & 0xffff);
}

/* Helpers apply the pending count so I/O sees the cycle of the access. */
static void mem_done(psxRegisters *regs, u32 addr, u32 n, u32 cycle, u32 next)
{
	u32 moved;

	if (!is_ram(addr))
		irq_check(regs);
	add_units(regs, -(s32)n);
	if (regs->cycle != cycle || regs->next_interupt != next)
		budget_set(regs);
	/* Helpers that move the cycle (DMA6) end the block once the moves
	   since the entry reach 2^30: the code's busy facts and thresholds
	   assume short steps, and a 2^32 wrap can make an old multiply/divide
	   busy cycle ahead again. */
	moved = regs->cycle - cycle;
	if (moved >= (1u << 30) - rec_moved)
		rec_dirty = 1;
	else
		rec_moved += moved;
}

#define LOAD_HELPER(name, expr) \
static u32 name(psxRegisters *regs, u32 addr, u32 n) \
{ \
	u32 cycle = regs->cycle, next = regs->next_interupt, v; \
 \
	n = units_in(regs, n); \
	v = expr; \
	mem_done(regs, addr, n, cycle, next); \
	return v; \
}

LOAD_HELPER(load_lb, (s8)psxMemRead8(regs, addr))
LOAD_HELPER(load_lbu, psxMemRead8(regs, addr))
LOAD_HELPER(load_lh, (s16)psxMemRead16(regs, addr & ~1))
LOAD_HELPER(load_lhu, psxMemRead16(regs, addr & ~1))
LOAD_HELPER(load_lw, psxMemRead32(regs, addr & ~3))

/* Nonzero when a store of size bytes would write the bytes that memory
   holds: psxMemWrite*() then only writes them again and clears the
   word, and the store is dropped. Code pages send all their stores
   here; this keeps a same-value write from invalidating the page. */
static int store_same(psxRegisters *regs, u32 addr, u32 value, int size)
{
	u8 *p;

	/* Unaligned stores keep their path. */
	if ((addr & (size - 1)) || !psxm_(&p, regs, addr, 1))
		return 0;
	if (size == 1)
		return *p == (u8)value;
	if (size == 2)
		return *(u16 *)p == SWAPu16((u16)value);
	return *(u32 *)p == SWAPu32(value);
}

/* Stores return nonzero when the block must exit. */
#define STORE_HELPER(name, write, size) \
static int name(psxRegisters *regs, u32 addr, u32 value, u32 n) \
{ \
	u32 cycle = regs->cycle, next = regs->next_interupt; \
 \
	n = units_in(regs, n); \
	if (!store_same(regs, addr, value, size)) \
		write(regs, addr, value); \
	mem_done(regs, addr, n, cycle, next); \
	return rec_dirty | regs->stop; \
}

/* SWL and SWR with the writes of doSWL() and doSWR(): value is rt, read
   by the caller. Every write runs, also after one that sets rec_dirty or
   stop. */
static int store_swl(psxRegisters *regs, u32 addr, u32 val, u32 n)
{
	u32 cycle = regs->cycle, next = regs->next_interupt;

	n = units_in(regs, n);
	switch (addr & 3) {
	case 0: psxMemWrite8(regs, addr, val >> 24); break;
	case 1: psxMemWrite16(regs, addr & ~3, val >> 16); break;
	case 2:
		psxMemWrite16(regs, addr & ~3, (val >> 8) & 0xffff);
		psxMemWrite8(regs, addr, val >> 24);
		break;
	case 3: psxMemWrite32(regs, addr & ~3, val); break;
	}
	mem_done(regs, addr, n, cycle, next);
	return rec_dirty | regs->stop;
}

static int store_swr(psxRegisters *regs, u32 addr, u32 val, u32 n)
{
	u32 cycle = regs->cycle, next = regs->next_interupt;

	n = units_in(regs, n);
	switch (addr & 3) {
	case 0: psxMemWrite32(regs, addr, val); break;
	case 1:
		psxMemWrite8(regs, addr, val & 0xff);
		psxMemWrite16(regs, addr + 1, (val >> 8) & 0xffff);
		break;
	case 2: psxMemWrite16(regs, addr, val & 0xffff); break;
	case 3: psxMemWrite8(regs, addr, val & 0xff); break;
	}
	mem_done(regs, addr, n, cycle, next);
	return rec_dirty | regs->stop;
}

/* COP2 transfers as psxCOP2_stall() does them, without the load delay;
   regs is psxRegs, which gteCheckStall() uses. */
#define COP2_HELPER(name, expr) \
static u32 name(psxRegisters *regs, u32 value, u32 rd, u32 n) \
{ \
	u32 cycle = regs->cycle, next = regs->next_interupt, v; \
 \
	n = units_in(regs, n); \
	if (!Config.DisableStalls) \
		gteCheckStall(0); \
	v = expr; \
	add_units(regs, -(s32)n); \
	if (regs->cycle != cycle || regs->next_interupt != next) \
		budget_set(regs); \
	return v; \
}

COP2_HELPER(cop2_mfc2, MFC2(&regs->CP2, rd))
COP2_HELPER(cop2_cfc2, regs->CP2C.r[rd])
COP2_HELPER(cop2_mtc2, (MTC2(&regs->CP2, value, rd), 0))
COP2_HELPER(cop2_ctc2, (CTC2(&regs->CP2, value, rd), 0))

/* LWC2 and SWC2 as gteLWC2_stall() and gteSWC2_stall() run them, with
   the address unaligned as given; regs is psxRegs, which gteCheckStall()
   uses. SWC2 returns nonzero when the block must exit. */
static int cop2_lwc2(psxRegisters *regs, u32 addr, u32 rt, u32 n)
{
	u32 cycle = regs->cycle, next = regs->next_interupt;

	assert(regs == &psxRegs);
	n = units_in(regs, n);
	if (!Config.DisableStalls)
		gteCheckStall(0);
	MTC2(&regs->CP2, psxMemRead32(regs, addr), rt);
	mem_done(regs, addr, n, cycle, next);
	return 0;
}

static int cop2_swc2(psxRegisters *regs, u32 addr, u32 rt, u32 n)
{
	u32 cycle = regs->cycle, next = regs->next_interupt;

	assert(regs == &psxRegs);
	n = units_in(regs, n);
	if (!Config.DisableStalls)
		gteCheckStall(0);
	psxMemWrite32(regs, addr, MFC2(&regs->CP2, rt));
	mem_done(regs, addr, n, cycle, next);
	return rec_dirty | regs->stop;
}

/* The handler generated code calls for a command: rv32rec_gte.c's or the
   one gteDispatch() runs; gteDispatch() for commands without one */
static gte_handler *gte_select(u32 code)
{
	gte_handler *h = rv32rec_gte_handler(code);

	if (!h)
		h = gteGetHandler(code);
	return h ? h : gteDispatch;
}

static u32 gte_handler_addr(u32 code)
{
	return (uintptr_t)gte_select(code);
}

/* A handler for a command whose FLAG is not read before the next
   command: rv32rec_gte.c's flagless one, else gte_nf.c's when
   rv32rec_gte.c has none with FLAG either; 0 for the ordinary one */
static gte_handler *gte_select_nf(u32 code)
{
	gte_handler *h = rv32rec_gte_handler_nf(code);

	if (!h && !rv32rec_gte_handler(code))
		h = gteGetHandler_nf(code);
	return h;
}

static u32 gte_handler_nf_addr(u32 code)
{
	return (uintptr_t)gte_select_nf(code);
}

STORE_HELPER(store_sb, psxMemWrite8, 1)
STORE_HELPER(store_sh, psxMemWrite16, 2)
STORE_HELPER(store_sw, psxMemWrite32, 4)

/* Generated code skips psxBranchTest() until an event is due. */
static int test_due(const psxRegisters *regs)
{
	return (s32)(regs->cycle - regs->next_interupt) >= 0
		|| regs->pc == regs->biosBranchCheck;
}

/* Runs the branch test, then sets next_interupt to the first pending
   event, or to now if one is already due. */
static void branch_test(psxRegisters *regs)
{
	s32 min = PSXCLK, dif;
	u32 irqs, i;

	psxBranchTest();
	for (i = 0, irqs = regs->interrupt; irqs; i++, irqs >>= 1) {
		if (!(irqs & 1))
			continue;
		dif = regs->event_cycles[i] - regs->cycle;
		if (dif < min)
			min = dif > 0 ? dif : 0;
	}
	regs->next_interupt = regs->cycle + min;
}

/* The smallest count from which the cycle is past busy: 0
   for a busy cycle in the past, all ones (no count) far ahead */
static tick_inline u32 busy_counts(const psxRegisters *regs, u32 busy)
{
	u32 ahead = busy - regs->cycle, step = regs->subCycleStep;

	if ((s32)ahead < 0)
		return 0;
	if (ahead >= 0x7fff)
		return ~0u;
	/* Ticks: the cycle count at s3 is past busy from this s3 on */
	if (tick_on())
		return (ahead + 1) << rec_tick.sh;
	return (((ahead + 1) << 16) - regs->subCycle + step - 1) / step;
}

extern uint8_t rv32rec_frame[];
uint8_t *rv32rec_low = rv32rec_frame;

/* s3 at an entry: 0, with ticks subCycle >> q (struct rv32rec_tick) */
static tick_inline u32 tick_s3(const psxRegisters *regs)
{
	return tick_on() ? regs->subCycle >> rec_tick.q : 0;
}

/* Runs generated code from body; returns the exit as rv32rec_enter does.
   A nested entry keeps the outer code's slots and pushes, which share
   the area under psxRegs. */
static u64 enter(psxRegisters *regs, u8 *body, s32 budget)
{
	u8 *low = rv32rec_low;
	u8 keep[RV32REC_LOW + RV32REC_SLOTS];
	int nested = rec_depth > 0;
	u64 r;

	/* C ran since the last exit: q4-q6 may have changed */
	rv32rec_gte_q_forget();
	/* sp in generated code is derived from regs */
	if (regs != &psxRegs) {
		SysPrintf("RV32 recompiler: entry with regs %p, not psxRegs\n", (void *)regs);
		abort();
	}
	if (nested)
		memcpy(keep, low, sizeof(keep));
	rec_depth++;
	/* A resume goes on with the facts of the code it left */
	if (body != rec.code + rv32rec_resume_body)
		rec_moved = 0;
	r = (rec_cb.left > 0 ? rec.enter_cb : rec.enter)(regs, body, budget,
		busy_counts(regs, regs->gteBusyCycle),
		busy_counts(regs, regs->muldivBusyCycle), tick_s3(regs));
	rec_depth--;
	if (nested)
		memcpy(low, keep, sizeof(keep));
	return r;
}

/* Runs generated code from body, then the branch test and the BIOS jump
   hook as after a guest branch. Returns the exit. With rec_cb.left > 0
   (the callback entry), *cont gets the units that went on in generated
   code. */
static void jrc_train(u32 desc, u32 target);

/* Test builds check that no C between an island exit and its resume
   changes GPR, LO or HI; resume_ok() relies on it */
#if defined(RV32REC_TEST) || defined(RV32REC_T1_TEST)
#define RV32REC_RESUME_CHECK 1
#endif

/* A due exit from an island goes on in its block after the branch test of
   the same dispatch when nothing that its code relies on has changed */
static struct {
	int valid;
	u32 token, pc, cycle, sub, step, gte, md, epoch;
#ifdef RV32REC_RESUME_CHECK
	/* GPR, LO and HI, for the test check */
	u32 gpr[34];
#endif
} resume;
/* Resumes, for tests */
static unsigned long long rec_resumes;

static u32 resume_epoch0;

static u32 *resume_slots(void)
{
	u8 *low = rv32rec_low;

	return (u32 *)low;
}

struct ready_load {
	u32 pc, value, previous;
	u8 slot, reg;
};

static int run_code_ready(psxRegisters *regs, u8 *body, u32 *cont,
	const struct ready_load *ready)
{
	s32 left = rec_cb.left, done;
	u64 r;
	int ret, restored;
#ifdef RV32REC_STATS
	/* The pc at entry: the resume routine has no block header to read */
	u32 pc0 = regs->pc;
#endif

	rec_dirty = 0;
	budget_set(regs);
	rec_jrc = 0;
	resume.valid = 0;
	if (body != rec.code + rv32rec_resume_body)
		resume_slots()[RV32REC_RESUME_WORDS - 1] = 0;
	/* Taken before the code runs: its own stores may invalidate it */
	resume_epoch0 = rec_epoch;
	r = enter(regs, body, rec_budget);
	ret = (int)r;
	/* Before any observer can enter generated code again */
	if (rec_jrc) {
		u32 d = rec_jrc;

		rec_jrc = 0;
		STAT(jrc_trains, 1);
		if (ret >> 1 == RV32REC_X_JUMP || ret >> 1 == RV32REC_X_JUMPL)
			jrc_train(d, regs->pc);
	}
	if (ret >> 1 == RV32REC_X_GUARD)
		t1_fail(rec_t1_fail[0], rec_t1_fail[1]);
	/* Taken before more C runs: the branch test and the jump hook can
	   start a nested callback. A branch exit at the boundary the code
	   went on from (an unlinked link after a due check) has not started
	   the unit after it. */
	if (left > 0) {
		u32 n = left - rec_cb.left;

		if (n && (ret & 1) && (u32)(r >> 32) == (u32)rec_cb.last)
			n--;
		*cont = n;
		rec_cb.left = 0;
	}
	done = units_in(regs, r >> 32);
	/* A guard or a failed slow path can leave before the first
	   instruction. Its fallback still performs the instruction step. */
	restored = ready && !done && regs->pc == ready->pc
		&& (ret >> 1 >= RV32REC_X_EXEC || ret >> 1 == RV32REC_X_DUE);
	if (restored) {
		regs->GPR.r[ready->reg] = ready->previous;
		regs->dloadSel = ready->slot;
		regs->dloadReg[ready->slot] = ready->reg;
		regs->dloadVal[ready->slot] = ready->value;
	}
	STAT(enters, 1);
	STAT(reason[ret >> 1], 1);
	STAT(bare, ret >> 1 >= RV32REC_X_EXEC && !done && regs->pc == pc0);
	/* Resume state: after the count is added, before the branch test */
	if (ret >> 1 == RV32REC_X_DUE && !restored && left <= 0 && !rec_depth
	    && !rec_callback && !rec_dirty && resume_slots()[RV32REC_RESUME_WORDS - 1]) {
		resume.valid = 1;
		resume.token = resume_slots()[RV32REC_RESUME_WORDS - 1];
		resume.pc = regs->pc;
		resume.cycle = regs->cycle;
		resume.sub = regs->subCycle;
		resume.step = regs->subCycleStep;
		resume.gte = regs->gteBusyCycle;
		resume.md = regs->muldivBusyCycle;
		resume.epoch = resume_epoch0;
#ifdef RV32REC_RESUME_CHECK
		memcpy(resume.gpr, regs->GPR.r, sizeof(resume.gpr));
#endif
	}
	if ((ret & 1) && test_due(regs))
		branch_test(regs);
	/* As after JR in the interpreter. */
	if (ret >> 1 == RV32REC_X_JUMP && !Config.HLE
	    && (regs->pc & 0x1fffff) <= 0xc0)
		psxJumpTest();
	return ret;
}

static int run_code(psxRegisters *regs, u8 *body, u32 *cont)
{
	return run_code_ready(regs, body, cont, NULL);
}

/* Runs what the exit ret leaves to the caller. */
static void run_exit(psxRegisters *regs, int ret)
{
	if (ret >> 1 >= RV32REC_X_EXEC)
		run_request(regs, ret >> 1);
	else if (ret >> 1 == RV32REC_X_OV || ret >> 1 == RV32REC_X_OVBD)
		raise_ov(regs, ret >> 1 == RV32REC_X_OVBD);
}

static void run_block(psxRegisters *regs, u8 *body)
{
	run_exit(regs, run_code(regs, body, NULL));
}

static u8 *compile_step(u32 pc, u32 word, int *keep);
/* Step blocks are kept in sets of two, indexed by a hash of the pc: they
   are mostly at page-end words, whose low pc bits are equal. */
static struct step *step_set(u32 pc)
{
	return &rec.steps[2 * ((pc >> 2 ^ pc >> 10) & (STEPS / 2 - 1))];
}

/* The step entry of pc, or NULL */
static struct step *step_find(u32 pc)
{
	struct step *set = step_set(pc);

	for (int k = 0; k < 2; k++)
		if (set[k].valid && set[k].pc == pc)
			return &set[k];
	return NULL;
}

/* Marks s as used after the other entry of its set. */
static void step_use(struct step *s)
{
	struct step *set = step_set(s->pc);

	set[0].recent = s == &set[0];
	set[1].recent = s == &set[1];
}

/* Runs the instruction at pc, entered with pending loads, and a branch's
   slot: its step block, an MFC0 in C, or one interpreter instruction.
   Returns the exit as run_code() does, or -1 when it ran without a step
   block. */
static int run_step(psxRegisters *regs)
{
	u32 pc = regs->pc, word;
	u8 *body = NULL;

	link_recover();
	if (!(pc & 3) && ram_word(pc, &word) && !rec.failed) {
		struct step *s = step_find(pc);

		if (!s) {
			int keep;

			body = compile_step(pc, word, &keep);
			/* An empty entry, else the one used least recently */
			s = step_set(pc);
			if (s[0].valid && (!s[1].valid || s[0].recent))
				s++;
			if (s->valid && s->body)
				retire(span_at(s->body - rec.code), 0);
			s->pc = pc;
			s->body = body;
			/* A failed publication tries again next time. */
			s->valid = keep && !rec.failed;
		} else
			body = s->body;
		step_use(s);
	}
	if (!body || rec.failed) {
		assert(!rec_depth);
		/* An MFC0 with loads pending runs here, as the interpreter would */
		if (mfc0_direct(regs)) {
			irq_check(regs);
			return -1;
		}
		STAT(step_int, 1);
		execIOne(regs);
		irq_check(regs);
		return -1;
	}
	STAT(steps, 1);
	return run_code(regs, body, NULL);
}

/* The pc whose request a step block runs, while its exit is handled:
   one that asks again for it goes to the interpreter. */
static u32 step_busy_pc = 1;

/* The step block of pc for a request, or NULL */
static u8 *step_body(psxRegisters *regs)
{
	u32 pc = regs->pc, word;
	struct step *s;
	u8 *body;
	int keep;

	link_recover();
	if ((pc & 3) || pc == step_busy_pc || !ram_word(pc, &word) || rec.failed)
		return NULL;
	/* The step block is built from RAM: the word the interpreter would
	   fetch must be that one. */
	if (regs->ptrs.intFetch(regs, regs->ptrs.memRLUT, pc)
	    != SWAPu32(((u32 *)regs->ptrs.psxM)[word]))
		return NULL;
	s = step_find(pc);
	if (!s) {
		body = compile_step(pc, word, &keep);
		s = step_set(pc);
		if (s[0].valid && (!s[1].valid || s[0].recent))
			s++;
		s->pc = pc;
		s->body = body;
		s->valid = keep && !rec.failed;
	}
	step_use(s);
	return rec.failed ? NULL : s->body;
}

/* Runs the requested instruction at pc in its step block. Returns 1 when
   it ran, or when a failed publication leaves it at pc for the
   dispatcher; 0, with nothing run, when there is no step block. A request
   that the block's exit makes runs in the loop here, not nested. */
static int step_request(psxRegisters *regs)
{
	u32 prev = step_busy_pc;
	u8 *body = step_body(regs);
	int ret;

	if (!body)
		return 0;
	do {
		/* A block whose T1 guard failed is not run again. After a failed
		   publication the dispatcher drops the code and runs the
		   request at pc. */
		if (rec_t1_dropping && !rec_depth) {
			t1_drop();
			if (rec.failed)
				break;
		}
		STAT(steps, 1);
		step_busy_pc = regs->pc;
		ret = run_code(regs, body, NULL);
		/* A callback unit ends at a guest branch, as the interpreter
		   shows it in branchSeen. */
		if (ret & 1)
			regs->branchSeen = R3000A_BRANCH_TAKEN;
		body = NULL;
		if (ret >> 1 >= RV32REC_X_EXEC)
			body = request(regs, ret >> 1, 1);
		else
			run_exit(regs, ret);
	} while (body);
	step_busy_pc = prev;
	return 1;
}

static u8 *compile(u32 pc, u32 word);

static void stall_select(void);

/* Drops code built for a different HLE vsync check, SR.CU2 or step. */
static tick_inline void env_check(psxRegisters *regs)
{
	if (regs->biosBranchCheck != rec.env.bios_check) {
		rec.env.bios_check = regs->biosBranchCheck;
		flush_all();
	}
	/* Translated COP2 transfers assume SR.CU2. COP0 writes end their
	   block, so the change is seen before more code runs. */
	if ((regs->CP0.n.SR >> 30 & 1) != rec.env.cu2) {
		rec.env.cu2 = regs->CP0.n.SR >> 30 & 1;
		flush_all();
	}
	/* Tick blocks embed the step: a state load may change it without
	   ApplyConfig() */
	if (rec.env.tick_live && regs->subCycleStep != rec.env.step)
		stall_select();
}

/* Returns the block for pc, built if needed, or NULL when the
   interpreter runs pc. */
static u8 *block_at(psxRegisters *regs)
{
	u32 word;
	u8 *code;

	if (!rec_depth) {
		if (rec_t1_dropping)
			t1_drop();
		link_recover();
		if (rec.dead_head)
			drain();
	}
	if (rec.failed || (regs->pc & 3) || !ram_word(regs->pc, &word))
		return NULL;
	code = find_block(regs->pc);
	return code ? code : compile(regs->pc, word);
}

static void interpret_block(psxRegisters *regs)
{
	assert(!rec_depth);
	regs->branchSeen = 0;
	do
		execI(regs);
	while (!regs->branchSeen && !regs->stop);
	/* An HLE op may have unmasked a pending IRQ for generated code. */
	irq_check(regs);
}

/* Fills a way of the JR or JALR site whose descriptor is at desc with the
   target the lookup found, if its block is still the source and the
   target passes the lookup's tests. The way is enabled only after its
   pc and link are published; the gate opens when every way is filled. */
static void jrc_train(u32 desc, u32 target)
{
	struct rv32rec_jrc d;
	u8 *p = rec.code + (desc - rec.code_addr), *start, *body, *way;
	u32 word, tw, k, full;

	assert(!rec_depth);
	if (rec.failed)
		return;
	memcpy(&d, p, sizeof(d));
	if (!ram_word(d.pc, &word) || !rec.blocks[word])
		return;
	body = rec.code + (rec.blocks[word] - rec.code_addr);
	start = body - RV32REC_BODY - BLOCK_FIRST - SIZE_WORD;
	if (block_pc(body) != d.pc || p < body || p >= start + *(u32 *)start)
		return;
	if (d.filled == (1u << d.ways) - 1 || (target & 3) || !ram_word(target, &tw)
	    || tw <= 0xc0 / 4 || target == rec.env.bios_check
	    || (target >> 29 && target >> 29 != 4 && target >> 29 != 5)
	    || (target & 0x1fffffff) >= 0x800000 || !find_block(target))
		return;
	for (k = 0; d.filled >> k & 1; k++)
		;
	way = p - d.way[k];
	rv32rec_jrc_way(way, target);
	if (!publish(way, 8)) {
		rec.failed = 1;
		return;
	}
	full = rec.link_full_n;
	add_link(way + RV32REC_JRC_SLOT, span_at(rec.blocks[word] - rec.code_addr),
		target, 1);
	/* Without a record the way stays unfilled; the source is built
	   again (link_recover()). */
	if (rec.failed || rec.link_full_n != full)
		return;
	d.filled |= 1u << k;
	memcpy(p, &d, sizeof(d));
	STAT(jrc_fills, 1);
	if (d.filled == (1u << d.ways) - 1) {
		rv32rec_jrc_open(p - d.gate);
		if (!publish(p - d.gate, 4))
			rec.failed = 1;
	}
}

static void mark_covered(u32 word, u32 covered);
static void mark_spill_reads(u32 word, u32 count);
static u32 block_words(u32 word);

#ifdef RV32REC_T1_TEST
size_t rv32rec_room_cap;
#endif

#ifndef RV32REC_DORMANT_HISTORY
#define RV32REC_DORMANT_HISTORY	0
#endif
/* Whether a block at word keeps the words it is built from: all, or with
   RV32REC_DORMANT_HISTORY only in pages invalidated before */
static int save_words(u32 word)
{
	return rec.data_region && (s32)(rec.compiles - rec.pressure_until) >= 0
		&& (!RV32REC_DORMANT_HISTORY || rec.inv_seen[word / PAGE_WORDS]);
}

/* On a link or span record shortage, retires the dormant blocks of the
   next page that has some; drain() frees their records. Returns 0 when
   there were none. */
static int dormant_trim(void)
{
	if (!rec.dormant_bytes)
		return 0;
	for (u32 k = 0; k < PAGES; k++) {
		u32 page = rec.dormant_page++ % PAGES, id, n = 0;
		u16 *g = &rec.dormant[page * (PAGE_WORDS / DGROUP_WORDS)];

		for (u32 j = 0; j < PAGE_WORDS / DGROUP_WORDS; j++)
			while ((id = g[j])) {
				retire(id, 1);
				rec.trim_retires++;
				n++;
			}
		if (!n)
			continue;
		drain();
		return 1;
	}
	return 0;
}

/* The failed T1 guards recorded for blocks in pc's slot, among them the
   ones pc's translation reads; 0 for none. A change for another block
   of the slot only stops a revival. */
static u32 t1_sig(u32 pc)
{
	return rec.t1_sigs[T1_SIG_SLOT(pc)];
}

/* Marks the ff words [lo, lo + n) as read. */
static void mark_words(u32 lo, u32 n)
{
	for (u32 w = lo; w < lo + n; w++)
		rec.code_bits[w / 32] |= 1u << (w % 32);
}

/* Runs the dormant block of pc again when the guest words it was built
   from are back, as compile() would leave a new one; drops it when they
   are not. Returns its body or NULL. */
static u8 *revive(u32 pc, u32 word)
{
	struct saved *v;
	struct span *s;
	u8 *body;
	u32 id, sets, visits;

	for (id = rec.dormant[word / DGROUP_WORDS]; id; id = rec.spans[id].bnext)
		if (rec.spans[id].pc == pc)
			break;
	if (!id)
		return NULL;
	s = &rec.spans[id];
	v = span_saved(s);
	/* T1: the failed guards of this block the same as at the build */
	if (v->t1 != (rv32rec_t1_on && !rec_t1_off)
	    || v->img != (rv32rec_img_on && rec.env.img_find)
	    || v->t1_sig != t1_sig(pc)
	    || !saved_same(v, word)) {
		retire(id, 1);
		rec.revive_misses++;
		return NULL;
	}
	dormant_del(id);
	s->kind = SP_BLOCK;
	for (u32 i = s->out; i != NO_OUT; i = rec.links[i].out_next)
		link_attach(i);
	body = span_body(s);
	/* A mirror address of the same code */
	if (rec.blocks[word])
		retire(span_at(rec.blocks[word] - rec.code_addr), 0);
	rec.blocks[word] = code_addr(body);
	mark_covered(word, v->covered);
	mark_spill_reads(word, v->count);
	mark_words(v->ff_lo, v->ff_n);
	/* Its exits to the blocks there are now; a link kept from before
	   that still leads to the right place is not written. */
	for (u32 i = s->out; i != NO_OUT && !rec.failed; i = rec.links[i].out_next) {
		struct link *l = &rec.links[i];
		u8 *to = find_block(l->target);

		if (!to) {
			if (l->linked)
				link_clear(l);
		} else if (!l->linked || !link_leads(l, to)) {
			link_set(l, to);
			rec.revive_links++;
		}
	}
	sets = rec.link_sets;
	visits = rec.walk_visits;
	link_to(pc, body);
	rec.revive_in += rec.link_sets - sets;
	rec.revive_visits += rec.walk_visits - visits;
	rec.revivals++;
	return body;
}

static u8 *compile(u32 pc, u32 word)
{
	static EXT_RAM_BSS_ATTR struct rv32rec_exit exits[RV32REC_MAX_EXITS];
	u32 count = block_words(word);
	unsigned words, covered, nexits, e;
	u8 *out, *body, *allocation;
	size_t n, room, pad, used;
	u32 hint, id, owner, ff_lo, ff_n;
	int first, fit = 1;

	assert(!rec_depth);
	rec_epoch++;
	drain();
	if (rec.failed)
		return NULL;
	if (count > RV32REC_BLOCK_INSNS)
		count = RV32REC_BLOCK_INSNS;
	if ((body = revive(pc, word)) || rec.failed)
		return body;
	/* Dormant blocks give their records back first. */
	while ((rec.link_n + RV32REC_MAX_EXITS > LINKS * RV32REC_LINK_TRIM / 100
	        || rec.span_free_n < 64)
	       && !rec.failed
	       && dormant_trim())
		;
	hint = hint_get(pc);
	for (;;) {
		id = room_take(SIZE_WORD + BLOCK_FIRST + 4 * RV32REC_INSN_ROOM
			+ BLOCK_ALIGN - 4, fit && hint ? hint + HOLE_SLACK : 0);
		/* Retiring code unlinks it. */
		if (rec.failed)
			return NULL;
		if (!id) {
			SysPrintf("RV32 recompiler: code cache full, flushing\n");
			flush_all();
			rec.full_flushes++;
			id = rec.cursor;
		}
		allocation = rec.code + rec.spans[id].start;
		pad = -(code_addr(allocation) + SIZE_WORD + BLOCK_FIRST + RV32REC_CHECK)
			& (BLOCK_ALIGN - 1);
		out = allocation + pad + SIZE_WORD + BLOCK_FIRST;
		rec.env.t1 = rv32rec_t1_on && !rec_t1_off;
		rec.env.img = rv32rec_img_on && rec.env.img_find;
#ifdef RV32REC_T1_TEST
		rec.env.near = rv32rec_near_on;
#endif
		/* Loop analysis may read the whole page. */
		rv32rec_ff_page = (u32 *)psxRegs.ptrs.psxM + (word & ~(PAGE_WORDS - 1));
		rv32rec_ff_page_pc = pc & ~0xfffu;
		room = allocation + rec.spans[id].size - out;
#ifdef RV32REC_T1_TEST
		if (rv32rec_room_cap && room > rv32rec_room_cap)
			room = rv32rec_room_cap;
#endif
		rec.env.copy = region_copy(rec.spans[id].region);
		n = rv32rec_translate(out, room, &rec.env, pc,
			(u32 *)psxRegs.ptrs.psxM + word, count, &words, &covered, exits,
			&nexits, &first);
		rec.env.copy = region_copy(rec.region);
		rv32rec_ff_page = NULL;
		/* A hole takes only what ample room would give. */
		if (id == rec.cursor || (n && !rv32rec_room_short))
			break;
		rec.hole_shorts++;
		fit = 0;
	}
	if (!n) {
		SysPrintf("RV32 recompiler: block %08x out of branch range\n", pc);
		return NULL;
	}
	if (pad) {
		/* Span scans skip padding as an unmapped record. */
		*(u32 *)allocation = pad | STEP_BIT;
	}
	*(u32 *)(allocation + pad) = out + ((n + 3) & ~(size_t)3) - (allocation + pad);
	memcpy(allocation + pad + SIZE_WORD, &first, BLOCK_FIRST);
	if (!publish(allocation, pad + SIZE_WORD + BLOCK_FIRST + n)) {
		SysPrintf("RV32 recompiler: code publication failed\n");
		return NULL;
	}
	/* The next block head stays 4-byte aligned. */
	used = out + ((n + 3) & ~(size_t)3) - allocation;
	hint_put(pc, used - pad);
	ff_lo = rv32rec_ff_hi ? word + (s32)(rv32rec_ff_lo - pc) / 4 : 0;
	ff_n = rv32rec_ff_hi ? (rv32rec_ff_hi - rv32rec_ff_lo) / 4 : 0;
	owner = take(id, used);
	span_own(owner, SP_BLOCK, pc);
	body = out + RV32REC_BODY;
	if (save_words(word))
		saved_keep(owner, word, covered, count, ff_lo, ff_n);

	mark_covered(word, covered);
	mark_spill_reads(word, count);
	/* Words a skipped loop pass reads; they are in this page. */
	mark_words(ff_lo, ff_n);
	/* A mirror address of the same code */
	if (rec.blocks[word])
		retire(span_at(rec.blocks[word] - rec.code_addr), 0);
	rec.blocks[word] = code_addr(body);
	for (e = 0; e < nexits && !rec.failed; e++)
		add_link_prepare(out + exits[e].slot, owner, exits[e].target, exits[e].check, 0,
			exits[e].branch);
	link_to(pc, body);
	rec.block_count++;
	rec.guest_words += words;
	rec.covered_words += covered;
	rec.compiles++;
	if (++rec_t1_window >= T1_WINDOW) {
		rec_t1_window = 0;
		if (!rec_t1_off)
			rec_t1_flush_fails = 0;
	}
	if (rec_t1_redoing && pc == rec_t1_redo) {
		rv32rec_t1_rewords += words;
		rec_t1_redoing = 0;
	}
	STAT(compiles, 1);
	STAT(exits, nexits);
	return body;
}

/* Records n covered words of the page after page */
static void spill_set(u32 page, u32 n)
{
	if (rec.spill[page] < n)
		rec.spill[page] = n;
}

/* Marks the RAM words [word, word + covered) as read by a block starting
   in word's page, which may cover the next page's first words */
static void mark_covered(u32 word, u32 covered)
{
	u32 page = word / PAGE_WORDS, w;

	for (w = word; w < word + covered; w++)
		rec.code_bits[w / 32] |= 1u << (w % 32);
	page_set(page, rec.page_code[page] | RV32REC_PAGE_CODE);
	if (word + covered > (page + 1) * PAGE_WORDS) {
		spill_set(page, word + covered - (page + 1) * PAGE_WORDS);
		page_set(page + 1, rec.page_code[page + 1] | RV32REC_PAGE_CODE);
	}
}

/* The next page's words a translation of count words at word was given:
   the translator may read them (lookahead) even where the block stops
   before them, so they count as read. */
static void mark_spill_reads(u32 word, u32 count)
{
	u32 page = word / PAGE_WORDS, end = (page + 1) * PAGE_WORDS, w;

	if (word + count <= end)
		return;
	for (w = end; w < word + count; w++)
		rec.code_bits[w / 32] |= 1u << (w % 32);
	spill_set(page, word + count - end);
	page_set(page + 1, rec.page_code[page + 1] | RV32REC_PAGE_CODE);
}

/* Whether a word needs the one after it: a load, whose user follows
   (also MFC2 and CFC2, whose value lands as a load's does), or a branch or
   jump with its delay slot */
static int needs_next(u32 code)
{
	u32 op = code >> 26, rs = code >> 21 & 31;

	if (op == 0)
		return (code & 0x3e) == 0x08;
	if (op == 0x12 && (rs == 0 || rs == 2))
		return 1;
	return (op >= 0x01 && op <= 0x07) || (op >= 0x20 && op <= 0x26) || op == 0x32;
}

/* The words a block at word may cover: to its page end, and SPILL_WORDS
   of the next page, more while they end in a load or branch run (up to
   SPILL_MAX), unless the page is the last of RAM (no wrap into the
   mirror) */
static u32 block_words(u32 word)
{
	u32 count = PAGE_WORDS - (word & (PAGE_WORDS - 1)), end = word + count, n;
	const u32 *ram = (const u32 *)psxRegs.ptrs.psxM;

	if (word / PAGE_WORDS + 1 >= PAGES)
		return count;
	for (n = SPILL_WORDS; n < SPILL_MAX && needs_next(SWAPu32(ram[end + n - 1])); n++)
		;
	return count + n;
}

/* Builds the step block for pc; see rv32rec_translate_step(). Returns
   NULL when pc needs the interpreter; *keep is 0 when that is only
   because the publication failed. */
static u8 *compile_step(u32 pc, u32 word, int *keep)
{
	struct rv32rec_exit exits[3];
	u32 count = block_words(word), id = 0, owner;
	unsigned words, covered, nexits;
	u8 *start, *out;
	size_t n, need = SIZE_WORD + 4 * RV32REC_INSN_ROOM;
	int fit = 1;

	assert(!rec_depth);
	drain();
	if (count > 2)
		count = 2;
	while (!rec.failed) {
		id = room_take(need, fit ? need : 0);
		if (rec.failed)
			break;
		if (!id) {
			SysPrintf("RV32 recompiler: code cache full, flushing\n");
			flush_all();
			rec.full_flushes++;
			id = rec.cursor;
		}
		start = rec.code + rec.spans[id].start;
		out = start + SIZE_WORD;
		rec.env.copy = region_copy(rec.spans[id].region);
		n = rv32rec_translate_step_links(out, start + rec.spans[id].size - out,
			&rec.env, pc, (u32 *)psxRegs.ptrs.psxM + word, count, &words,
			&covered, exits, &nexits);
		rec.env.copy = region_copy(rec.region);
		if (id == rec.cursor || !rv32rec_room_short)
			break;
		rec.hole_shorts++;
		fit = 0;
	}
	if (rec.failed) {
		*keep = 0;
		return NULL;
	}
	*keep = 1;
	if (n)
		*(u32 *)start = (out + ((n + 3) & ~(size_t)3) - start) | STEP_BIT;
	if (n && !publish(start, SIZE_WORD + n)) {
		*keep = 0;
		return NULL;
	}
	/* The instruction and its slot decided it: changing them drops the
	   entry. */
	if (!n)
		covered = count;
	mark_covered(word, covered);
	mark_spill_reads(word, count);
	if (!n)
		return NULL;
	owner = take(id, out + ((n + 3) & ~(size_t)3) - start);
	span_own(owner, SP_STEP, pc);
	rec.compiles++;
	STAT(compiles, 1);
	for (unsigned e = 0; e < nexits && !rec.failed; e++)
		add_link_prepare(out + exits[e].slot, owner, exits[e].target,
			exits[e].check, exits[e].prepare, 0);
	STAT(exits, nexits);
	return out + RV32REC_BODY;
}

static void tables_free(void)
{
	free(rec.blocks);
	free(rec.code_bits);
	free(rec.links);
	free(rec.spans);
	free(rec.gran);
	free(rec.hints);
	rec.blocks = NULL;
	rec.code_bits = NULL;
	rec.links = NULL;
	rec.spans = NULL;
	rec.gran = NULL;
	rec.hints = NULL;
}

/* Sets up the code buffer at code, seen at addr by generated code. Host
   tests also call it without RV32 code generation support. */
static attr_unused int code_setup(u8 *code, u32 addr, size_t size)
{
	size_t n;

	if (rec.blocks) {
		/* Kept by jit_clear() */
		memset(rec.blocks, 0, RAM_WORDS * sizeof(*rec.blocks));
		memset(rec.code_bits, 0, RAM_WORDS / 8);
	} else {
		rec.blocks = calloc(RAM_WORDS, sizeof(*rec.blocks));
		rec.code_bits = calloc(RAM_WORDS / 32, sizeof(*rec.code_bits));
		rec.links = malloc(LINKS_ALLOC);
		rec.span_count = size / RV32REC_SPAN_BYTES + 2 * REGIONS_MAX;
		if (rec.span_count > SPANS_MAX)
			rec.span_count = SPANS_MAX;
		rec.spans = calloc(1, rec.span_count * sizeof(*rec.spans)
			+ REGIONS_MAX * (BINS + 1) * sizeof(u16) + REGIONS_MAX * sizeof(u32)
			+ DGROUPS * sizeof(u16) + PAGES + T1_SIG_N * sizeof(u32));
		rec.gran = calloc((size >> GRAN_SHIFT) + 1, sizeof(*rec.gran));
		rec.hints = pcsx_cold_alloc(HINTS * sizeof(*rec.hints));
		if (rec.hints)
			memset(rec.hints, 0, HINTS * sizeof(*rec.hints));
		if (!rec.blocks || !rec.code_bits || !rec.links || !rec.spans || !rec.gran
		    || !rec.hints) {
			tables_free();
			return 0;
		}
		rec.bins = (u16 (*)[BINS])(rec.spans + rec.span_count);
		rec.region_first = (u16 *)(rec.bins + REGIONS_MAX);
		rec.region_age = (u32 *)(rec.region_first + REGIONS_MAX);
		rec.dormant = (u16 *)(rec.region_age + REGIONS_MAX);
		rec.inv_seen = (u8 *)(rec.dormant + DGROUPS);
		rec.t1_sigs = (u32 *)(rec.inv_seen + PAGES);
	}
	rec.code = code;
	rec.code_addr = addr;
	rec.code_end = code + size;
	rec.env.code_host = (uintptr_t)code;
	rec.env.code_seen = addr;
	rec.env.tick_live = (uintptr_t)&rec_tick;
#ifdef RV32REC_T1_TEST
	if (!rv32rec_tick_on)
		rec.env.tick_live = 0;
	rec.env.tick_adds = rec.env.tick_live && rv32rec_tick_on > 1;
#endif
	n = rv32rec_stub(code, &rec.env, &rec.cb_entry);
	rec.code_start = rec.code_ptr = code + ((n + 3) & ~(size_t)3);
	rec.env.bios_check = psxRegs.biosBranchCheck;
	rec.env.page_code = (uintptr_t)rec.page_code;
	rec.env.page_pair = (uintptr_t)rec.page_pair;
	rec.env.code_bits = rv32rec_store_bits_on ? (uintptr_t)rec.code_bits : 0;
	page_write();
	rec.env.blocks = (uintptr_t)rec.blocks;
	return rv32rec_exec_publish(code, n);
}

/* Builds the resident SYSCALL routine after the shared stub, before the
   code that flush_all() drops. Without it, env.resident stays 0. */
static attr_unused void resident_setup(void)
{
	static struct rv32rec_resident words;
	size_t n;

	memcpy(words.vector, vec_code, sizeof(words.vector));
	words.handler_pc = VEC_HANDLER;
	_Static_assert(sizeof(words.handler) == sizeof(handler_code), "handler size");
	memcpy(words.handler, handler_code, sizeof(words.handler));
	words.callback_op = 0xec000000 | hleop_exc0_2_2;
	words.events = PSXINT_COUNT;
	rec.env.resident = 0;
	n = rv32rec_resident(rec.code_start, rec.code_end - rec.code_start, &rec.env, &words);
	if (!n || !rv32rec_exec_publish(rec.code_start, n))
		return;
	rec.env.resident = code_addr(rec.code_start);
	rec.code_start = rec.code_ptr = rec.code_start + ((n + 3) & ~(size_t)3);
}

/* Sets the step of new code: env.step, step1 and the tick state. */
static void env_step(u32 step)
{
	u32 q = step ? __builtin_ctz(step) : 0;

	if (q > 16)
		q = 16;
	rec.env.step1 = step >= 0x10000;
	rec.env.step = step;
	rec.env.tick = rec.env.tick_live && step && step <= RV32REC_STEP32
		&& q >= RV32REC_TICK_QMIN && step >> q <= RV32REC_TICK_STMAX;
	rec.env.tick_q = rec.env.tick ? q : 0;
	rec.env.tick_st = rec.env.tick ? step >> q : 1;
	rec_tick.on = rec.env.tick;
#ifdef RV32REC_T1_TEST
	rec.env.tick_add = rec.env.tick && rec.env.tick_adds;
	rec_tick.add = rec.env.tick_add;
#endif
	rec_tick.q = rec.env.tick_q;
	rec_tick.sh = 16 - rec.env.tick_q;
	rec_tick.st = rec.env.tick_st;
}

/* The stall routines for subCycleStep: 32-bit up to RV32REC_STEP32 */
static void stall_pick(void)
{
	int wide = psxRegs.subCycleStep > RV32REC_STEP32;

	rec.env.stall = rec.env.stall_at[wide];
	rec.env.stall_cmd = rec.env.stall_cmd_at[wide];
	env_step(psxRegs.subCycleStep);
}

/* Publishes shared routines after the resident code, outside the flushed
   region. Returns 0 on failure. */
static attr_unused int shared_setup(void)
{
	size_t n;

	memset(rec.env.io_read, 0, sizeof(rec.env.io_read));
	/* The img_find routine only with RAM image prediction */
	rec.env.img = rv32rec_img_on;
	n = rv32rec_shared(rec.code_start, code_addr(rec.code_start),
		rec.code_end - rec.code_start, &rec.env);

	if (!n || !rv32rec_exec_publish(rec.code_start, n))
		return 0;
	rec.env.shared = code_addr(rec.code_start);
	rec.env.shared_size = n;
	rec.code_start = rec.code_ptr = rec.code_start + ((n + 3) & ~(size_t)3);
	rec.scratch = rec.code_start;
	rec.scratch_slots = SCRATCH_SLOTS;
	rec.code_start = rec.code_ptr = rec.code_start + SCRATCH_SLOTS * RV32REC_SLOW_MAX;
	stall_pick();
	return 1;
}

/* Keeps the code buffer and tables across Init/Shutdown to avoid
   fragmenting PSRAM. They remain allocated while using the interpreter. */
static void jit_clear(void)
{
	u8 *code = rec.code;
	u32 *blocks = rec.blocks, *code_bits = rec.code_bits;
	struct link *links = rec.links;
	struct span *spans = rec.spans;
	u16 *gran = rec.gran;
	struct hint *hints = rec.hints;
	u32 span_count = rec.span_count;
	u16 (*bins)[BINS] = rec.bins, *region_first = rec.region_first;
	u32 *region_age = rec.region_age;
	u16 *dormant = rec.dormant;
	u8 *inv_seen = rec.inv_seen;
	u32 *t1_sigs = rec.t1_sigs;

	memset(&rec, 0, sizeof(rec));
	rec.code = code;
	rec.blocks = blocks;
	rec.code_bits = code_bits;
	rec.links = links;
	rec.spans = spans;
	rec.gran = gran;
	rec.hints = hints;
	rec.span_count = span_count;
	rec.bins = bins;
	rec.region_first = region_first;
	rec.region_age = region_age;
	rec.dormant = dormant;
	rec.inv_seen = inv_seen;
	rec.t1_sigs = t1_sigs;
}

#if HAVE_JIT

/* Runs a short program, then a changed one, from the code buffer. */
static int exec_test(void)
{
	static const u32 values[2] = { 0x123, 0x456 };
	u32 *code = (u32 *)rec.code;
	int i;

	/* Before the shared entry is written. */
	for (i = 0; i < 2; i++) {
		code[0] = values[i] << 20 | 0x513;	/* addi a0, zero, value */
		code[1] = 0x00008067;			/* ret */
		if (!rv32rec_exec_publish(rec.code, 8))
			return 0;
		if (((u32 (*)(void))rec.code)() != values[i])
			return 0;
	}
	return 1;
}

static u32 test_code[32];
static u32 test_base;

static u32 test_fetch(psxRegisters *regs, const uintptr_t *lut, u32 pc)
{
	return test_code[(pc - test_base) / 4];
}

static u32 test_rand(u32 *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static u32 test_insn(u32 *s)
{
	static const u8 special[] = {
		0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x21, 0x23, 0x24, 0x25,
		0x26, 0x27, 0x2a, 0x2b,
		0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1a, 0x1b,	/* interpreter */
	};
	u32 r = test_rand(s);
	/* Mostly low registers, so instructions depend on each other. */
	u32 rs = r & 8 ? r >> 8 & 31 : r >> 8 & 7;
	u32 rt = r & 16 ? r >> 13 & 31 : r >> 13 & 7;
	u32 rd = r >> 18 & 7;
	u32 imm = r & 32 ? test_rand(s) & 0xffff : (test_rand(s) & 0xfff) - 0x800;

	if (r & 1)
		return rs << 21 | rt << 16 | rd << 11 | (test_rand(s) & 31) << 6
			| special[test_rand(s) % sizeof(special)];
	return (9 + test_rand(s) % 7) << 26 | rs << 21 | rt << 16 | (imm & 0xffff);
}

/* Returns a forward branch at index i to an index in [i + 2, 32]. */
static u32 test_branch(u32 *s, unsigned i)
{
	static const u8 regimm[] = { 0x00, 0x01, 0x10, 0x11 };
	u32 r = test_rand(s), rs = r >> 8 & 7, rt = r >> 13 & 7;
	u32 to = i + 2 + test_rand(s) % (31 - i);
	u32 off = (to - i - 1) & 0xffff;

	switch (r % 4) {
	case 0:
		return (2 + (r >> 4 & 1)) << 26	/* J, JAL */
			| ((test_base + 4 * to) >> 2 & 0x3ffffff);
	case 1:
		return 1 << 26 | rs << 21 | regimm[r >> 16 & 3] << 16 | off;
	}
	return (4 + (r >> 20 & 3)) << 26 | rs << 21 | rt << 16 | off;
}

static int self_test_run(const psxRegisters *keep);

/* Compares translated code with the interpreter on random programs.
   Generated code runs on psxRegs only (its slots are under it): the test
   runs there and psxRegs is restored after. */
static int self_test(void)
{
	static EXT_RAM_BSS_ATTR psxRegisters keep;
	int ok;

	keep = psxRegs;
	ok = self_test_run(&keep);
	psxRegs = keep;
	return ok;
}

static int self_test_run(const psxRegisters *keep)
{
	static EXT_RAM_BSS_ATTR psxRegisters b;
	u32 *code = test_code, s = 0x2468ace1;
	static EXT_RAM_BSS_ATTR struct rv32rec_exit exits[RV32REC_MAX_EXITS];
	u32 end = 0x80010000 + 32 * 4;
	u8 *out;
	unsigned words, covered, nexits, n;
	int t, i, slot;

	test_base = 0x80010000;
	for (t = 0; t < 64; t++) {
		for (i = 0, slot = 0; i < 32; i++) {
			if (!slot && i <= 30 && !(test_rand(&s) & 7)) {
				code[i] = test_branch(&s, i);
				slot = 1;
			} else {
				code[i] = test_insn(&s);
				slot = 0;
			}
		}
		b = *keep;
		for (i = 1; i < 34; i++)
			b.GPR.r[i] = test_rand(&s) >> (test_rand(&s) & 31);
		b.GPR.r[0] = 0;
		b.pc = test_base;
		b.cycle = test_rand(&s);
		b.subCycle = test_rand(&s) & 0xffff;
		b.subCycleStep = 0x10000 + test_rand(&s) % 0x30000;
		if (!(t & 3))
			b.subCycleStep &= ~0xffff;
		/* The code is built for this step. */
		env_step(b.subCycleStep);
		b.muldivBusyCycle = b.cycle;
		b.dloadReg[0] = b.dloadReg[1] = 0;
		b.ptrs.intFetch = test_fetch;
		/* Branch tests find no event or interrupt. */
		b.CP0.n.SR = 0;
		b.interrupt = 0;
		b.psxNextsCounter = b.cycle;
		b.psxNextCounter = 0x40000000;
		b.next_interupt = b.cycle + 0x40000000;
		b.biosBranchCheck = ~0;
		psxRegs = b;

		/* Fallback branches leave the block. */
		for (n = 0; psxRegs.pc != end; n++) {
			u64 r;

			if (n == 64 || psxRegs.pc - test_base >= 32 * 4)
				break;
			/* Exits stay unlinked. */
			out = rec.code_start;
			i = (psxRegs.pc - test_base) / 4;
			if (!rv32rec_translate(out, RV32REC_INSN_ROOM * 32, &rec.env, psxRegs.pc,
				code + i, 32 - i, &words, &covered, exits, &nexits, NULL)
			    || !rv32rec_exec_publish(out, RV32REC_INSN_ROOM * 32))
				return 0;
			r = enter(&psxRegs, out + RV32REC_BODY, budget(&psxRegs));
			units_in(&psxRegs, r >> 32);
			if ((int)r >> 1 >= RV32REC_X_EXEC)
				run_request(&psxRegs, (int)r >> 1);
			else if ((int)r >> 1 == RV32REC_X_OV || (int)r >> 1 == RV32REC_X_OVBD)
				raise_ov(&psxRegs, (int)r >> 1 == RV32REC_X_OVBD);
		}
		while (b.pc != end)
			execI(&b);

		if (memcmp(&psxRegs.GPR, &b.GPR, sizeof(psxRegs.GPR)) || psxRegs.pc != b.pc
		    || psxRegs.cycle != b.cycle || psxRegs.subCycle != b.subCycle) {
			SysPrintf("RV32 recompiler: self-test %d failed\n", t);
			for (i = 0; i < 34; i++)
				if (psxRegs.GPR.r[i] != b.GPR.r[i])
					SysPrintf("  r%d %08x != %08x\n", i, psxRegs.GPR.r[i], b.GPR.r[i]);
			SysPrintf("  pc %08x/%08x cycle %08x/%08x sub %04x/%04x\n",
				psxRegs.pc, b.pc, psxRegs.cycle, b.cycle, psxRegs.subCycle, b.subCycle);
			for (i = 0; i < 32; i++)
				SysPrintf("  %08x\n", code[i]);
			env_step(keep->subCycleStep);
			return 0;
		}
	}
	env_step(keep->subCycleStep);
	return 1;
}

static void jit_free(void)
{
	if (rec.code)
		rv32rec_exec_free(rec.code);
	tables_free();
	memset(&rec, 0, sizeof(rec));
}

static void jit_init(void)
{
	if (!rec.code)
		rec.code = rv32rec_exec_alloc(CODE_SIZE);
	if (!rec.code) {
		SysPrintf("RV32 recompiler: out of memory, using the interpreter\n");
		return;
	}
	if (!exec_test()) {
		SysPrintf("RV32 recompiler: self-test failed, using the interpreter\n");
		jit_free();
		return;
	}
	if (!code_setup(rec.code, (u32)(uintptr_t)rec.code, CODE_SIZE)) {
		SysPrintf("RV32 recompiler: out of memory, using the interpreter\n");
		jit_free();
		return;
	}
	rec.enter = (rv32rec_enter)rec.code;
	rec.enter_cb = rec.cb_entry ? (rv32rec_enter)(rec.code + rec.cb_entry) : NULL;
	resident_setup();
	if (!shared_setup()) {
		SysPrintf("RV32 recompiler: code publication failed, using the interpreter\n");
		jit_free();
		return;
	}
	if (!self_test()) {
		SysPrintf("RV32 recompiler: self-test failed, using the interpreter\n");
		jit_free();
		return;
	}
	rec.enabled = 1;
	flush_all();
	SysPrintf("RV32Rec self-test passed: %d KiB code cache\n", CODE_SIZE / 1024);
}

#else

static void jit_init(void)
{
	SysPrintf("RV32 recompiler: not an RV32 host, using the interpreter\n");
}

/* Host tests free the tables. */
static attr_unused void jit_free(void)
{
	tables_free();
	memset(&rec, 0, sizeof(rec));
}

#endif

/* Code bytes in the regions */
/* Code bytes of live blocks and their built paths: without dormant
   blocks and saved words */
static u32 code_used(void)
{
	return rec.used - rec.dormant_bytes - rec.saved_bytes;
}

void rv32rec_code_usage(uint32_t *used, uint32_t *size, uint32_t *flushes, uint32_t *drops,
	uint32_t *compiles)
{
	*drops = rec.recycles;
	*used = rec.enabled ? code_used() : 0;
	*size = rec.enabled ? rec.code_end - rec.code_start : 0;
	*flushes = rec.full_flushes;
	*compiles = rec.compiles;
}

/* Loop fast-forward for generated code (env.ff): skips whole passes of the
   loop in struct rv32rec_ff up to the pass before the next event check
   that would fire, or before a pass that leaves the loop, with the result
   of running them. Returns s3 unchanged when it skips nothing. A site
   whose memory does not qualify stops calling. */

enum { FFM_NONE, FFM_RAM, FFM_COUNTER, FFM_GPU };

struct ff {
	psxRegisters *regs;
	const struct rv32rec_ff *d;
	u32 s3;
	/* The counter word in host memory, or NULL */
	const u8 *cp;
	/* Each word's memory, found in the first pass: addresses do not
	   change between passes */
	struct {
		u8 kind;
		const u8 *p;
	} m[RV32REC_FF_MAX];
	/* GPU loads: word index and address */
	u8 gat[RV32REC_FF_MAX];
	u32 ga[RV32REC_FF_MAX];
	unsigned ng;
};

/* subCycle plus the ticks left after counting whole instructions. */
static u32 ff_subc;

/* The cycle after x instructions from the cycle count in regs */
static u32 ff_cycle(const psxRegisters *regs, u64 x)
{
	return regs->cycle + (u32)((ff_subc + x * regs->subCycleStep) >> 16);
}

/* The fewest instructions after which the cycle reaches c */
static u64 ff_insns(const psxRegisters *regs, u32 c)
{
	u64 need = ((u64)(c - regs->cycle) << 16) - ff_subc;

	return (need + regs->subCycleStep - 1) / regs->subCycleStep;
}

/* GPUSTAT as a load from addr reads it at cycle c */
static u32 ff_gpu(psxRegisters *regs, u32 addr, u32 c)
{
	u32 save = regs->cycle, v;

	regs->cycle = c;
	v = psxMemRead32(regs, addr);
	regs->cycle = save;
	return v;
}

/* Finds the memory of the load at word i from its address. */
static int ff_find(struct ff *f, unsigned i, u32 addr)
{
	u32 op = f->d->code[i] >> 26;
	u32 size = op == 0x20 || op == 0x24 ? 1 : op == 0x21 || op == 0x25 ? 2 : 4;
	u8 *p;

	if (!(addr & (size - 1)) && psxm_(&p, f->regs, addr, 0)) {
		/* Host bytes: an alias or mirror of the counter word counts */
		if (f->cp && (uintptr_t)p < (uintptr_t)f->cp + 4
		    && (uintptr_t)f->cp < (uintptr_t)p + size)
			return 0;
		f->m[i].kind = FFM_RAM;
		f->m[i].p = p;
		return 1;
	}
	if (op != 0x23 || (addr != 0x1f801814 && addr != 0x9f801814 && addr != 0xbf801814))
		return 0;
	f->m[i].kind = FFM_GPU;
	f->ga[f->ng] = addr;
	f->gat[f->ng++] = i;
	return 1;
}

/* Runs pass j (from 1) on r with the counter word *cw. GPU loads read
   gv, or, while finding the memory (pass 1), the value at their cycle.
   Returns 1 when the pass continues, 0 when it leaves, -1 when the loop
   does not qualify. */
static int ff_pass(struct ff *f, u64 j, u32 *r, u32 *cw, u32 *gv, int find)
{
	const struct rv32rec_ff *d = f->d;
	unsigned g = 0;

	for (unsigned i = 0; i < d->n; i++) {
		u32 c = d->code[i], op = c >> 26, rs = c >> 21 & 31, rt = c >> 16 & 31;
		u32 rd = c >> 11 & 31, sa = c >> 6 & 31, a = r[rs], b = r[rt], v;
		s32 imm = (s16)c;
		int taken;

		switch (op) {
		case 0x00:
			switch (c & 63) {
			case 0x00: v = b << sa; break;
			case 0x02: v = b >> sa; break;
			case 0x03: v = (u32)((s32)b >> sa); break;
			case 0x04: v = b << (a & 31); break;
			case 0x06: v = b >> (a & 31); break;
			case 0x07: v = (u32)((s32)b >> (a & 31)); break;
			case 0x21: v = a + b; break;
			case 0x23: v = a - b; break;
			case 0x24: v = a & b; break;
			case 0x25: v = a | b; break;
			case 0x26: v = a ^ b; break;
			case 0x27: v = ~(a | b); break;
			case 0x2a: v = (s32)a < (s32)b; break;
			case 0x2b: v = a < b; break;
			default: return -1;
			}
			if (rd)
				r[rd] = v;
			continue;
		case 0x01: taken = rt ? (s32)a >= 0 : (s32)a < 0; break;
		case 0x02: continue;
		case 0x04: taken = a == b; break;
		case 0x05: taken = a != b; break;
		case 0x06: taken = (s32)a <= 0; break;
		case 0x07: taken = (s32)a > 0; break;
		case 0x09: v = a + imm; goto write;
		case 0x0a: v = (s32)a < imm; goto write;
		case 0x0b: v = a < (u32)imm; goto write;
		case 0x0c: v = a & (c & 0xffff); goto write;
		case 0x0d: v = a | (c & 0xffff); goto write;
		case 0x0e: v = a ^ (c & 0xffff); goto write;
		case 0x0f: v = c << 16; goto write;
		case 0x2b: *cw = b; continue;
		default:
			if (find && f->m[i].kind == FFM_NONE && !ff_find(f, i, a + imm))
				return -1;
			if (f->m[i].kind == FFM_COUNTER)
				v = *cw;
			else if (f->m[i].kind == FFM_GPU) {
				if (find)
					gv[g] = ff_gpu(f->regs, a + imm, ff_cycle(f->regs,
						f->s3 + (j - 1) * d->n + i + 1));
				v = gv[g++];
			} else switch (op) {
			case 0x20: v = (s8)*f->m[i].p; break;
			case 0x21: v = (s16)SWAP16(*(const u16 *)f->m[i].p); break;
			case 0x23: v = SWAP32(*(const u32 *)f->m[i].p); break;
			case 0x24: v = *f->m[i].p; break;
			case 0x25: v = SWAP16(*(const u16 *)f->m[i].p); break;
			default: return -1;
			}
			goto write;
		}
		if (taken != (int)(d->taken >> i & 1))
			return 0;
		continue;
write:
		if (rt)
			r[rt] = v;
	}
	return 1;
}

/* The smallest j with (j - 1) * delta == t mod 2^32, or 0 */
static u64 ff_solve(u32 delta, u32 t)
{
	unsigned z = __builtin_ctz(delta);
	u32 x = delta >> z;

	if (z && t & ((1u << z) - 1))
		return 0;
	for (int k = 0; k < 5; k++)
		x *= 2 - (delta >> z) * x;
	x = (t >> z) * x;
	if (z)
		x &= 0xffffffffu >> z;
	return (u64)x + 1;
}

/* Reads the GPU loads of pass j. */
static void ff_gpus(struct ff *f, u64 j, u32 *gv)
{
	for (unsigned q = 0; q < f->ng; q++)
		gv[q] = ff_gpu(f->regs, f->ga[q], ff_cycle(f->regs,
			f->s3 + (j - 1) * f->d->n + f->gat[q] + 1));
}

/* The loop cannot be skipped at this site: no more calls from it */
static u32 ff_off(struct rv32rec_ff *d, u32 s3)
{
	/* rv32rec_ff_off() writes the patch: not after a failure */
	if (!rec.failed && !publish(rv32rec_ff_off(d), 4))
		rec.failed = 1;
	return s3;
}

static u32 ff_run(psxRegisters *regs, u32 pass, u32 s3, u32 s4)
{
	static struct ff f;
	struct rv32rec_ff *d = (void *)(rec.code + (pass - rec.code_addr));
	u32 r[32], t[32], gv[RV32REC_FF_MAX], c0 = 0, cw, k, step;
	u8 *cp = NULL;
	u64 kdue, jexit = ~0ull, j;
	int pending, cont;
	/* Passes count instructions. Keep ticks left over from stalls in
	   ff_subc. */
	u32 st = rec_tick.st, s3t = s3;

	if ((s32)(s4 - s3) <= (s32)(d->n * st) || rec_callback || regs->stop)
		return s3;
	kdue = (s4 - s3 - 1) / (d->n * st);
	ff_subc = regs->subCycle;
	if (tick_on()) {
		s3 = s3_rel(regs, s3);
#ifdef RV32REC_T1_TEST
		assert(rec_tick.add || !(s3 % st));
		STAT(ff_frac, s3 % st != 0);
#endif
		ff_subc += (s3 % st) << rec_tick.q;
		s3 /= st;
	}
	/* No event may be forced, as irq_check() would. */
	pending = !!(psxHu32(0x1070) & psxHu32(0x1074));
	if ((pending && (regs->CP0.n.SR & 0x401) == 0x401)
	    || pending != !!(regs->CP0.n.Cause & 0x400)
	    || regs->biosBranchCheck != rec.env.bios_check)
		return s3t;
	memset(f.m, 0, sizeof(f.m[0]) * d->n);
	f.ng = 0;
	f.regs = regs;
	f.d = d;
	f.s3 = s3;
	f.cp = NULL;
	memcpy(r, regs->GPR.r, sizeof(r));
	step = (u32)d->delta;
	if (d->counter == RV32REC_FF_WORD) {
		u32 a = r[d->reg] + d->off, w;
		u8 *rp;

		/* The store's fast path: mapped, aligned, no page_code bit */
		if ((a & 3) || !ram_word(a, &w) || rec.page_code[w / PAGE_WORDS]
		    || !psxm_(&cp, regs, a, 1) || !psxm_(&rp, regs, a, 0) || rp != cp)
			return ff_off(d, s3t);
		f.cp = cp;
		c0 = SWAP32(*(u32 *)cp);
		for (unsigned i = 0; i < d->n; i++) {
			u32 c = d->code[i];

			if (c >> 26 >= 0x20 && (c >> 21 & 31) == d->reg && (s16)c == d->off)
				f.m[i].kind = FFM_COUNTER;
		}
	} else if (d->counter == RV32REC_FF_REG)
		c0 = r[d->reg];
	/* The first pass that leaves through the counter */
	for (unsigned e = 0; e < d->nexit; e++) {
		u64 x = ff_solve(step, r[d->exit[e].reg] - (u32)d->exit[e].add - c0);

		if (x && x < jexit)
			jexit = x;
	}
	/* Pass 1 finds the memory. Then a GPUSTAT value is constant between
	   the cycles where the sign of gpuIdleAfter - cycle changes (nBUSY)
	   and where cycle bit 11 changes (LCF; psxHwReadGpuSR()); passes
	   between continue alike. */
	for (j = 1; j <= kdue && j < jexit; ) {
		u32 gi = regs->gpuIdleAfter;
		u64 next = ~0ull;

		cw = c0 + (u32)(j - 1) * step;
		memcpy(t, r, sizeof(t));
		if (d->counter == RV32REC_FF_REG)
			t[d->reg] = cw;
		if (j > 1)
			ff_gpus(&f, j, gv);
		cont = ff_pass(&f, j, t, &cw, gv, j == 1);
		if (cont < 0)
			return ff_off(d, s3t);
		if (!cont) {
			jexit = j;
			break;
		}
		for (unsigned q = 0; q < f.ng; q++) {
			u64 x = s3 + (j - 1) * d->n + f.gat[q] + 1, y;
			u32 c = ff_cycle(regs, x);
			u32 at[2] = {
				(s32)(gi - c) >= 0 ? gi + 1 : gi + 0x80000001u,
				(c | 2047) + 1,
			};

			for (unsigned a = 0; a < 2; a++) {
				y = ff_insns(regs, at[a]);
				if (y <= x)
					continue;
				y = (y - f.gat[q] - 1 - s3 + d->n - 1) / d->n + 1;
				if (y < next)
					next = y;
			}
		}
		if (next == ~0ull)
			break;
		j = next > j ? next : j + 1;
	}
	k = (u32)(jexit - 1 < kdue ? jexit - 1 : kdue);
	if (!k)
		return s3t;
	/* The state after pass k */
	cw = c0 + (k - 1) * step;
	if (d->counter == RV32REC_FF_REG)
		r[d->reg] = cw;
	ff_gpus(&f, k, gv);
	if (ff_pass(&f, k, r, &cw, gv, 0) != 1)
		return s3t;
	memcpy(&regs->GPR.r[1], &r[1], sizeof(r) - 4);
	if (d->counter == RV32REC_FF_WORD)
		*(u32 *)cp = SWAP32(cw);
	return s3t + k * d->n * st;
}

/* slow_build_fn: builds the slow path of the stub entered at ret - 4
   and makes the stub jump there; returns the path's code address.
   Generated code is running, so nothing is dropped here. A path is a
   child span of the stub's block in the block's region (below the
   cursor's top, or a free span there) and goes with the block. */
/* For a slow path that cannot run from new code (no slot for this depth,
   or a failed publication): generated code leaves before the access with
   the load pending during it, and the dispatcher runs the access.
   Returns 0 for slow_build. */
static u32 slow_retry(const u8 *stub, const u32 *frame)
{
	unsigned pending, dload, dword;
	u32 pc;

	rv32rec_slow_spill(stub, frame, psxRegs.GPR.r);
	rv32rec_slow_site(stub, &pc, &pending, &dload, &dword);
	psxRegs.pc = pc;
	if (dload) {
		u8 sel = psxRegs.dloadSel ^ 1;

		psxRegs.dloadReg[sel] = dload;
		psxRegs.dloadVal[sel] = rec_pend[dword];
	}
	rec.build_retries++;
	STAT(build_retries, 1);
	return 0;
}

/* Points the stub at its built path, which is published. The second
   word goes first: while the first word still calls slow_build, the
   second never runs, so no instruction view mixes old and new words.
   Each word is one aligned store. A failed publication stops there and
   sets rec.failed; the stub still calls slow_build or jumps to the
   path. */
static void stub_patch(u8 *stub, const u8 *out)
{
	u32 w[2];

	(rec.env.rvc ? rv32rec_link_rvc : rv32rec_link)(w, code_addr(stub), code_addr(out));
	*(u32 *)(stub + 4) = w[1];
	if (!publish(stub + 4, 4)) {
		rec.failed = 1;
		return;
	}
	*(u32 *)stub = w[0];
	if (!publish(stub, 4))
		rec.failed = 1;
}

static u32 rec_slow_build(u32 ret, const u32 *frame)
{
	u8 *stub = rec.code + (ret - 4 - rec.code_addr), *out, *top;
	u32 owner = span_at(stub - rec.code), f = 0, c;
	struct span *o = &rec.spans[owner];
	size_t n, m;

	assert(rec_depth > 0);
	/* After a failed publication nothing is built or patched again: a
	   stub may be seen half old, so its access goes to the dispatcher,
	   which then drops all code. A stub whose second word is no longer
	   the nop was patched already and is not patched again. */
	if (rec.failed || *(const u32 *)(stub + 4) != RV32_NOP_WORD)
		return slow_retry(stub, frame);
	/* A path goes to its owner's region: below the cursor's top, or to a
	   free span there. Nothing is freed while generated code runs. A
	   retired owner gets none. */
	if ((o->kind == SP_BLOCK || o->kind == SP_STEP) && rec.span_free_n >= 2) {
		if (o->region == rec.region && rec.build_ptr - rec.code_ptr > RV32REC_SLOW_MAX)
			f = rec.cursor;
		else
			f = bin_fit(o->region, RV32REC_SLOW_MAX);
	}
	if (f) {
		struct rv32rec_env e = rec.env;

		e.copy = region_copy(o->region);
		top = rec.code + rec.spans[f].start + rec.spans[f].size;
		/* A built path has the same size anywhere: sized below the
		   top, then written at the top. */
		n = rv32rec_slow_build(top - RV32REC_SLOW_MAX, RV32REC_SLOW_MAX, &e, stub);
		if (!n)
			return slow_retry(stub, frame);
		m = (n + 3) & ~(size_t)3;
		out = top - m;
		n = rv32rec_slow_build(out, m, &e, stub);
		if (!n)
			return slow_retry(stub, frame);
		if (f != rec.cursor) {
			bin_del(f);
			c = carve(f, m, 1);
			if (c != f)
				bin_put(f);
			rec.child_holes++;
		} else {
			c = carve(f, m, 1);
			cursor_sync();
		}
		rec.spans[c].kind = SP_CHILD;
		rec.spans[c].pc = 0;
		rec.spans[c].child = o->child;
		o->child = c;
		rec.used += m;
		if (!publish(out, n)) {
			rec.failed = 1;
			return slow_retry(stub, frame);
		}
		stub_patch(stub, out);
		rec.builds++;
		rec.build_bytes += n;
		STAT(builds, 1);
		STAT(build_bytes, n);
		return code_addr(out);
	}
	/* No room: the path runs from the slot of this nesting depth, and
	   the stub builds again next time. */
	if (rec_depth > rec.scratch_slots)
		return slow_retry(stub, frame);
	out = rec.scratch + (rec_depth - 1) * RV32REC_SLOW_MAX;
	n = rv32rec_slow_build(out, RV32REC_SLOW_MAX, &rec.env, stub);
	if (!n)
		return slow_retry(stub, frame);
	if (!publish(out, n)) {
		rec.failed = 1;
		return slow_retry(stub, frame);
	}
	rec.build_fallbacks++;
	STAT(build_fallbacks, 1);
	return code_addr(out);
}

static void env_setup(void)
{
	rec.env.dirty = (uintptr_t)&rec_dirty;
	rec.env.load[0] = (uintptr_t)load_lb;
	rec.env.load[1] = (uintptr_t)load_lbu;
	rec.env.load[2] = (uintptr_t)load_lh;
	rec.env.load[3] = (uintptr_t)load_lhu;
	rec.env.load[4] = (uintptr_t)load_lw;
	rec.env.store[0] = (uintptr_t)store_sb;
	rec.env.store[1] = (uintptr_t)store_sh;
	rec.env.store[2] = (uintptr_t)store_sw;
	rec.env.ff = (uintptr_t)ff_run;
	rec.env.cop2[0] = (uintptr_t)cop2_mfc2;
	rec.env.cop2[1] = (uintptr_t)cop2_cfc2;
	rec.env.cop2[2] = (uintptr_t)cop2_mtc2;
	rec.env.cop2[3] = (uintptr_t)cop2_ctc2;
	rec.env.gte_handler = gte_handler_addr;
	rec.env.gte_handler_nf = gte_handler_nf_addr;
#ifdef PCSX_CPU0_STACK_REGS
	/* Generated code reaches both from sp */
	if ((u8 *)&rv32rec_gte_known != (u8 *)&psxRegs + RV32REC_KNOWN_AT
	    || &rv32rec_gte_unr != &rv32rec_gte_known + 1) {
		SysPrintf("RV32 recompiler: rv32rec_gte_known not at psxRegs + %u\n",
			(unsigned)RV32REC_KNOWN_AT);
		abort();
	}
#endif
	rv32rec_gte_unr = RV32REC_GTE_UNR;
	/* PIE functions clear the q4-q6 rows bit in this task only */
	rv32rec_gte_task = RV32REC_GTE_SELF();
	rec.env.gte_nclip = 1;
	/* Projection uses scalar RV32IM instructions on all P4 revisions. */
	rec.env.gte_rtps = 1;
	rec.env.gte_divtab = (uintptr_t)gte_divider_table;
	rec.env.gte_cycles = gte_cycletab;
	rec.env.rvc = 1;
	rec.env.store_partial[0] = (uintptr_t)store_swl;
	rec.env.store_partial[1] = (uintptr_t)store_swr;
	rec.env.cop2_mem[0] = (uintptr_t)cop2_lwc2;
	rec.env.cop2_mem[1] = (uintptr_t)cop2_swc2;
	rec.env.stalls = !Config.DisableStalls;
	rec.env.budget = (uintptr_t)&rec_budget;
	rec.env.slots = (uintptr_t)rv32rec_frame + RV32REC_LOW;
	rec.env.cb = (uintptr_t)&rec_cb;
	rec.env.fault = (uintptr_t)&rec_fault;
	rec.env.pend = (uintptr_t)rec_pend;
	rec.env.t1_fail = (uintptr_t)rec_t1_fail;
	rec.env.t1_no = (uintptr_t)rec_t1_no;
#ifndef RV32REC_JRC_ANY
#define RV32REC_JRC_ANY	1
#endif
#ifndef RV32REC_JRC_WAYS
#define RV32REC_JRC_WAYS	1
#endif
	_Static_assert(RV32REC_JRC_WAYS <= 2, "JR ra code cache ways");
	rec.env.jrc_ways = RV32REC_JRC_WAYS;
	rec.env.jrc_any = RV32REC_JRC_ANY;
	rec.env.jrc_site = (uintptr_t)&rec_jrc;
	/* Guest RAM may move between Shutdown() and Init(). */
	rec.env.ram = (uintptr_t)psxRegs.ptrs.psxM;
	rec.env.hw = (uintptr_t)psxRegs.ptrs.psxH;
	rec.env.gpr = (uintptr_t)psxRegs.GPR.r;
	rec.env.peek_ram = (uintptr_t)psxRegs.ptrs.psxM;
	rec.env.peek_spad = (uintptr_t)psxRegs.ptrs.psxH;
	rec.env.rcnts = (uintptr_t)rcnts;
	rec.env.precise = Config.PreciseExceptions;
	rec.env.hle = !!Config.HLE;
	/* Emit memory slow paths with their parent block. Avoid generating
	 * and publishing a slow path from within an active JIT frame. */
	rec.env.lazy = 0;
	rec.env.slow_build_fn = (uintptr_t)rec_slow_build;
}

static int rec_init(void)
{
	int ret = psxInt.Init();

	jit_clear();
	env_setup();
	if (ret == 0)
		jit_init();
	return ret;
}

static void rec_reset(void)
{
	rec_epoch++;
	flush_all();
	page_write();
	psxInt.Reset();
}

#ifdef RV32REC_STATS
static void stats_frame(void)
{
	if (++rec.stats.frames < 128)
		return;
#ifndef RV32REC_STATS_QUIET
	SysPrintf("RV32 recompiler: %u frames: %u enters, %u compiles, %u exits, "
		"%u links, %u unlinks, %u full, %u publishes %lld us, %u pages, "
		"%u flushes, %u region drops, code %u KiB, %u blocks, %u guest words, "
		"%u covered words, "
		"%u link entries, %u bare requests, callbacks %u code %u interpreter "
		"%u request steps, "
		"pending entries %u: %u step, %u interpreter, "
		"slow paths built %u (%u bytes), %u in scratch, %u left to the dispatcher\n",
		rec.stats.frames, rec.stats.enters, rec.stats.compiles,
		rec.stats.exits, rec.stats.links, rec.stats.unlinks,
		rec.stats.link_full, rec.stats.publishes,
		(long long)rec.stats.publish_us, rec.stats.pages,
		rec.stats.flushes, rec.stats.recycles, code_used() / 1024,
		rec.block_count, rec.guest_words, rec.covered_words, rec.link_used,
		rec.stats.bare, rec.stats.cb_code, rec.stats.cb_int, rec.stats.cb_req,
		rec.stats.steps + rec.stats.step_int, rec.stats.steps, rec.stats.step_int,
		rec.stats.builds, rec.stats.build_bytes, rec.stats.build_fallbacks,
		rec.stats.build_retries);
	SysPrintf("RV32 recompiler: %u revived (%u misses, %u links, %u incoming, "
		"%u walk visits), %u KiB dormant, %u KiB saved words, %u dormant retired "
		"on a shortage, %u not saved (region full), %u link records, %u link full, "
		"%u link recoveries (%u regions)\n",
		rec.revivals, rec.revive_misses, rec.revive_links, rec.revive_in,
		rec.revive_visits, rec.dormant_bytes / 1024, rec.saved_bytes / 1024,
		rec.trim_retires, rec.saved_full, rec.link_n, rec.link_full_n,
		rec.link_recovers, rec.link_retires);
	SysPrintf("RV32 recompiler: JR ra cache %u ways, %u training exits, %u fills\n",
		rec.env.jrc_ways, rec.stats.jrc_trains, rec.stats.jrc_fills);
	SysPrintf("RV32 recompiler: exits branch %u due %u cut %u jump %u jumpl %u "
		"dirty %u ov %u ovbd %u exec %u hle %u syscall %u (vector %u) jr %u jalr %u "
		"slot %u cop0 %u end %u\n",
		rec.stats.reason[RV32REC_X_BRANCH], rec.stats.reason[RV32REC_X_DUE],
		rec.stats.reason[RV32REC_X_CUT], rec.stats.reason[RV32REC_X_JUMP],
		rec.stats.reason[RV32REC_X_JUMPL], rec.stats.reason[RV32REC_X_DIRTY],
		rec.stats.reason[RV32REC_X_OV], rec.stats.reason[RV32REC_X_OVBD],
		rec.stats.reason[RV32REC_X_EXEC],
		rec.stats.reason[RV32REC_X_HLE], rec.stats.reason[RV32REC_X_SYSCALL],
		rec.stats.vectors, rec.stats.reason[RV32REC_X_JR],
		rec.stats.reason[RV32REC_X_JALR], rec.stats.reason[RV32REC_X_SLOT],
		rec.stats.reason[RV32REC_X_COP0], rec.stats.reason[RV32REC_X_END]);
	SysPrintf("RV32 recompiler: direct exec %u hle %u syscall %u jr %u jalr %u "
		"slot %u cop0 %u end %u\n",
		rec.stats.direct[RV32REC_X_EXEC], rec.stats.direct[RV32REC_X_HLE],
		rec.stats.direct[RV32REC_X_SYSCALL], rec.stats.direct[RV32REC_X_JR],
		rec.stats.direct[RV32REC_X_JALR], rec.stats.direct[RV32REC_X_SLOT],
		rec.stats.direct[RV32REC_X_COP0], rec.stats.direct[RV32REC_X_END]);
	SysPrintf("RV32 recompiler: GTE commands passed to gte.c %u\n", rv32rec_gte_slow);
#endif
	memset(&rec.stats, 0, sizeof(rec.stats));
	rv32rec_gte_slow = 0;
}
#endif

#ifdef RV32REC_RESUME_CHECK
/* Test builds: a resume after GPR, LO or HI changed aborts, unless a test
   expects it (then it is counted) */
int rv32rec_resume_watch_expect;
unsigned rv32rec_resume_watch_breaks;
#endif

/* The island exit's state still holds for its code. Blocks are reached
   only from the block table and links, which retire() and dormant() clear
   with the epoch: the same epoch since before the entry keeps the island's
   block the one dispatch finds. */
static int resume_cheap(const psxRegisters *regs)
{
	return resume.valid && !rec_depth && !rec_callback && !rec.failed && !regs->stop
		&& !rec.env.precise && rec_cb.left <= 0
		&& !(regs->dloadReg[0] | regs->dloadReg[1])
		&& regs->pc == resume.pc && regs->cycle == resume.cycle
		&& regs->subCycle == resume.sub && regs->subCycleStep == resume.step
		&& regs->gteBusyCycle == resume.gte && regs->muldivBusyCycle == resume.md
		&& rec_epoch == resume.epoch && resume_slots()[RV32REC_RESUME_WORDS - 1] == resume.token;
}

/* And still after the dispatcher's housekeeping */
static int resume_ok(const psxRegisters *regs)
{
	if (!resume_cheap(regs))
		return 0;
#ifdef RV32REC_RESUME_CHECK
	if (memcmp(regs->GPR.r, resume.gpr, sizeof(resume.gpr))) {
		if (!rv32rec_resume_watch_expect) {
			fprintf(stderr, "RV32 recompiler: resume at %08x after a GPR change\n", regs->pc);
			abort();
		}
		rv32rec_resume_watch_breaks++;
	}
#endif
	return 1;
}

/* Applies a landing load before entering a normal body. A step or a
   request applies its own load step. */
static u8 *ready_body(psxRegisters *regs, struct ready_load *ready)
{
	int sel = regs->dloadSel;
	u8 *body;

	if (!regs->dloadReg[sel] || regs->dloadReg[sel ^ 1]
	    || regs->pc == rec.env.bios_check || regs->pc == 0x80000080
	    || (rec_callback && regs->pc == 0x80001000))
		return NULL;
	body = block_at(regs);
	if (!body || rec.failed || block_first(body))
		return NULL;
	ready->slot = sel;
	ready->reg = regs->dloadReg[sel];
	ready->pc = regs->pc;
	ready->value = regs->dloadVal[sel];
	ready->previous = regs->GPR.r[ready->reg];
	regs->GPR.r[ready->reg] = ready->value;
	regs->dloadReg[sel] = 0;
	regs->dloadVal[sel] = 0;
	regs->dloadSel = sel ^ 1;
	STAT(ready_entries, 1);
	return body;
}

static void rec_execute(psxRegisters *regs)
{
	u8 *code;
	int ret;

	resume.valid = 0;
	if (!rec.enabled) {
		psxInt.Execute(regs);
		return;
	}
	while (!regs->stop) {
		if (rec.failed) {
			SysPrintf("RV32 recompiler: code publication failed\n");
			flush_all();
			rec.enabled = 0;
			psxInt.Execute(regs);
			return;
		}
		env_check(regs);
		/* Generated code has no breakpoint checks; the interpreter checks
		   execution breakpoints in precise mode. */
		if (rec.env.precise
		    && (regs->CP0.n.DCIC & 0x01800000) == 0x01800000) {
			interpret_block(regs);
			continue;
		}
		/* Blocks start without a pending load; step blocks take it. */
		if (regs->dloadReg[0] | regs->dloadReg[1]) {
			struct ready_load ready;

			code = ready_body(regs, &ready);
			if (code) {
				run_exit(regs, run_code_ready(regs, code, NULL, &ready));
			} else {
				ret = run_step(regs);
				resume.valid = 0;
				if (ret >= 0)
					run_exit(regs, ret);
			}
			continue;
		}
		if (resume.valid && resume_cheap(regs)) {
			/* As block_at() before it enters code */
			if (rec_t1_dropping)
				t1_drop();
			link_recover();
			if (rec.dead_head)
				drain();
			if (resume_ok(regs)) {
				rec_resumes++;
				run_block(regs, rec.code + rv32rec_resume_body);
				continue;
			}
		}
		resume.valid = 0;
		code = block_at(regs);
		/* The loop test drops the code after a failed publication. */
		if (rec.failed)
			continue;
		if (!code) {
			interpret_block(regs);
			continue;
		}
		/* A block that only makes a request: run it without entering. */
		if ((ret = block_first(code))) {
			STAT(direct[ret >> 1], 1);
			run_exit(regs, ret);
			continue;
		}
		run_block(regs, code);
	}
#ifdef RV32REC_STATS
	stats_frame();
#endif
}

/* HLE BIOS callbacks run ExecuteBlock units: guest code up to the end of
   the first guest branch or HLE op, as intExecuteBlock() does. A unit
   that ends at a due check with nothing due goes on into the next one in
   generated code (the callback entry) while ExecuteBlocks allows more;
   other ends leave to C. A requested instruction runs in C or a step
   block (run_request()), then generated code continues unless it ended
   the unit. Code outside
   RAM or a failed publication finish the unit in the interpreter. With
   pending loads, a step block or one interpreter instruction runs the
   next one.
   Other callers, precise mode and debug breakpoints use the interpreter:
   generated code has no breakpoint checks. */

/* Runs one ExecuteBlock unit in the interpreter unless generated code may
   run it. Returns 1 when it ran. */
static int run_unit_int(psxRegisters *regs, enum blockExecCaller caller)
{
	if (rec.enabled && !rec.failed && caller == EXEC_CALLER_HLE
	    && !rec.env.precise && !(regs->CP0.n.DCIC & (1u << 23)))
		return 0;
	psxInt.ExecuteBlock(regs, caller);
	/* The next call may run generated code. */
	if (rec.enabled)
		irq_check(regs);
	return 1;
}

/* Runs a callback unit as intExecuteBlock() does, and with max > 1 up to
   max - 1 more that start at unit boundaries in generated code (the
   callback entry). Returns the units run. */
static u32 run_units(psxRegisters *regs, u32 max)
{
	u8 *code;
	u32 units = 1;
	int ret;

	regs->branchSeen = 0;
	rec_callback++;
	for (;;) {
		struct ready_load ready;
		const struct ready_load *landing = NULL;

		env_check(regs);
		code = NULL;
		if ((regs->dloadReg[0] | regs->dloadReg[1]) && !(code = ready_body(regs, &ready))) {
			ret = run_step(regs);
			/* One instruction ran without a step block. */
			if (ret < 0) {
				if (regs->branchSeen) {
					STAT(cb_int, 1);
					break;
				}
				continue;
			}
		} else {
			if (code)
				landing = &ready;
			else
				code = block_at(regs);
			/* Publication can fail while code is built or linked. */
			if (rec.failed)
				code = NULL;
			if (!code) {
				STAT(cb_int, 1);
				psxInt.ExecuteBlock(regs, EXEC_CALLER_HLE);
				/* An HLE op may have unmasked a pending IRQ. */
				irq_check(regs);
				break;
			}
			/* A block that only makes a request: its exit, without
			   entering. */
			if ((ret = block_first(code)))
				STAT(direct[ret >> 1], 1);
			else {
				u32 cont = 0;

				rec_cb.left = rec.enter_cb ? max - units : 0;
				rec_cb.last = tick_s3(regs);
				ret = run_code_ready(regs, code, &cont, landing);
				units += cont;
				STAT(cb_cont, cont);
			}
		}
		/* A guest branch ended. */
		if (ret & 1) {
			STAT(cb_code, 1);
			break;
		}
		/* An overflow in a delay slot ends the branch, as branchSeen is
		   set; one outside a slot continues at the vector. */
		if (ret >> 1 == RV32REC_X_OV || ret >> 1 == RV32REC_X_OVBD) {
			raise_ov(regs, ret >> 1 == RV32REC_X_OVBD);
			if (ret >> 1 == RV32REC_X_OVBD) {
				STAT(cb_code, 1);
				break;
			}
			continue;
		}
		/* A branch or an HLE op ends the call, as in intExecuteBlock(). */
		if (ret >> 1 >= RV32REC_X_EXEC) {
			STAT(cb_req, 1);
			run_request(regs, ret >> 1);
			if (regs->branchSeen) {
				STAT(cb_int, 1);
				break;
			}
		}
	}
	rec_callback--;
	return units;
}

static void rec_execute_block(psxRegisters *regs, enum blockExecCaller caller)
{
	assert(!rec_depth);
	if (!run_unit_int(regs, caller))
		run_units(regs, 1);
}

/* R3000Acpu.ExecuteBlocks: up to n units of a callback, while it has not
   ended */
static u32 rec_execute_blocks(psxRegisters *regs, u32 n)
{
	u32 done = 0;

	assert(!rec_depth && n > 0);
	do
		done += run_unit_int(regs, EXEC_CALLER_HLE) ? 1 : run_units(regs, n - done);
	while (done < n && !psxBiosSoftcallEnded());
	return done;
}

/* Drops blocks in the bytes [addr, addr + size * 4). The range wraps at
   the RAM mirror boundary. */
static void rec_clear(u32 addr, u32 size)
{
	u32 word, n, page, w, left;

	if (!rec.enabled || !size || !ram_word(addr, &word))
		return;
	if (size > RAM_WORDS)
		size = RAM_WORDS;
	n = ((addr & 3) + size * 4 + 3) / 4;
	if (n > RAM_WORDS)
		n = RAM_WORDS;
	while (n) {
		page = word / PAGE_WORDS;
		left = PAGE_WORDS - word % PAGE_WORDS;
		if (left > n)
			left = n;
		/* The first words of a page that blocks of the page before cover */
		if (page && word % PAGE_WORDS < rec.spill[page - 1])
			invalidate_page(page - 1);
		if (rec.page_code[page] & RV32REC_PAGE_CODE) {
			for (w = word; w < word + left; w++) {
				if (rec.code_bits[w / 32] & (1u << (w % 32))) {
					invalidate_page(page);
					break;
				}
			}
		}
		n -= left;
		word = (word + left) % RAM_WORDS;
	}
}

static void rec_notify(enum R3000Anote note, void *data)
{
	rec_epoch++;
	/* The interpreter may run an instruction before a save. */
	assert(note != R3000ACPU_NOTIFY_BEFORE_SAVE || !rec_depth);
	switch (note) {
	case R3000ACPU_NOTIFY_CACHE_ISOLATED:
	case R3000ACPU_NOTIFY_CACHE_UNISOLATED:
		/* psxMemOnIsolate() changes the write LUT before this. */
		page_write();
		break;
	case R3000ACPU_NOTIFY_AFTER_LOAD:
		/* HLE calls pass data around their nested execution. */
		if (data == NULL)
			flush_all();
		/* Events may have changed; test at the next branch. */
		psxRegs.next_interupt = psxRegs.cycle;
		break;
	case R3000ACPU_NOTIFY_AFTER_LOAD_STATE:
		flush_all();
		page_write();
		psxRegs.next_interupt = psxRegs.cycle;
		break;
	default:
		break;
	}
	psxInt.Notify(note, data);
	/* Instructions that ran there may have unmasked a pending IRQ. */
	if (note == R3000ACPU_NOTIFY_BEFORE_SAVE && rec.enabled)
		irq_check(&psxRegs);
}

/* After a subCycleStep change: generated code holds the stall routines'
   addresses and relies on the step, so another step drops blocks. */
static void stall_select(void)
{
	uintptr_t stall = rec.env.stall;
	u32 step = rec.env.step;
	u8 tick = rec.env.tick;
#ifdef RV32REC_T1_TEST
	u8 add = rec.env.tick_add;
#endif

	stall_pick();
	if (rec.env.stall != stall || rec.env.step != step
	    || rec.env.tick != tick
#ifdef RV32REC_T1_TEST
	    || rec.env.tick_add != add
#endif
	    )
		flush_all();
}

static void rec_apply_config(void)
{
	if (rec.env.precise != Config.PreciseExceptions) {
		flush_all();
		rec.env.precise = Config.PreciseExceptions;
	}
	if (rec.env.stalls != !Config.DisableStalls) {
		flush_all();
		rec.env.stalls = !Config.DisableStalls;
	}
	if (rec.env.hle != !!Config.HLE) {
		flush_all();
		rec.env.hle = !!Config.HLE;
	}
	psxInt.ApplyConfig();
	stall_select();
}

static void rec_shutdown(void)
{
	jit_clear();
	psxInt.Shutdown();
}

R3000Acpu psxRecRv32 = {
	rec_init,
	rec_reset,
	rec_execute,
	rec_execute_block,
	rec_clear,
	rec_notify,
	rec_apply_config,
	rec_shutdown,
	rec_execute_blocks
};
