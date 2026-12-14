/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef RV32REC_GTE_H
#define RV32REC_GTE_H

#include "../libpcsxcore/gte.h"
#include "rv32rec.h"
#include "../libpcsxcore/psxinterpreter.h"

enum { GTEOP_RTPS = 1, GTEOP_MVMVA = 0x12, GTEOP_NCCS = 0x1b,
       GTEOP_RTPT = 0x30, GTEOP_NCCT = 0x3f };
typedef void gte_handler(psxCP2Regs *, u32);

/* Our upstream revision decodes the command from the global instruction
 * word. Full FLAG computation is valid for the flag-dead fallback too. */
static inline void gteDispatch(psxCP2Regs *regs, u32 code)
{
	psxRegs.code = code;
	psxCP2[code & 63](regs);
}
static inline gte_handler *gteGetHandler(u32 code)
{
	(void)code;
	return gteDispatch;
}
#define gteGetHandler_nf gteGetHandler
#ifdef ESP_PLATFORM
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define RV32REC_GTE_CORE()	esp_cpu_get_core_id()
#define RV32REC_GTE_SELF()	((void *)xTaskGetCurrentTaskHandle())
#else
/* The running core and task on the host: tests set them */
extern int rv32rec_gte_core;
extern void *rv32rec_gte_self;
#define RV32REC_GTE_CORE()	rv32rec_gte_core
#define RV32REC_GTE_SELF()	rv32rec_gte_self
#endif

/* The task that runs generated code (rv32rec.c env_setup()) */
extern void *rv32rec_gte_task;

/* The handler generated code calls for a GTE command, or NULL for gte.c's.
   Results and FLAG are the same as gte.c's. */
gte_handler *rv32rec_gte_handler(u32 code);
/* The same with no FLAG result (MVMVA only; FLAG must be dead), or NULL */
gte_handler *rv32rec_gte_handler_nf(u32 code);

/* Ranges found since the last change (rv32rec.h RV32REC_GTE_MATRIX() and
   the other bits; the RTPS routine records OF and DQ). CP2C changes only
   through CTC2 and state loads: generated CTC2 clears the register's
   group (rv32rec_gte_group()), gte.c's CTC2 calls rv32rec_gte_ctc2()
   (GTE_CTC2_HOOK, interpreter and helpers), and flushes clear it after
   resets and state loads. */
extern u32 rv32rec_gte_known;
/* RV32REC_GTE_UNR, the divide's constant (the RTPS routines load it) */
extern u32 rv32rec_gte_unr;

/* GTE_CTC2_HOOK: gte.c's CTC2 wrote control register reg. */
void rv32rec_gte_ctc2(int reg);

static inline void rv32rec_gte_forget(void)
{
	rv32rec_gte_known = 0;
}

/* Clears the PIE rows bit (rv32rec.h RV32REC_GTE_Q). Only the task that
   runs generated code calls it, between its runs: PIE registers are per
   task, and another task's write here could undo a CTC2's clear. */
static inline void rv32rec_gte_q_forget(void)
{
	rv32rec_gte_known &= ~RV32REC_GTE_Q;
}

/* A PIE function ran: q4-q7 of this task may have changed */
static inline void rv32rec_gte_pie_used(void)
{
	/* Retro-Go assigns tasks differently from the standalone frontend. */
	if (RV32REC_GTE_SELF() == rv32rec_gte_task)
		rv32rec_gte_q_forget();
}

#ifdef RV32REC_STATS
/* Commands these handlers passed to gte.c, and range checks they ran */
extern u32 rv32rec_gte_slow, rv32rec_gte_checks;
#endif

#endif
