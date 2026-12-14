/* Copyright (C) 2026 Midworld Kim
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Executable PSRAM for the RV32 recompiler. */

#include "rv32rec.h"

#include "esp_timer.h"
#include "../libpcsxcore/new_dynarec/rv32/selftest.h"

extern void *ndrc_rv32_p4_alloc_exec(size_t, void **);
extern void ndrc_rv32_p4_free_exec(void *, void *);
static void *backing;

void *rv32rec_exec_alloc(size_t size)
{
	return ndrc_rv32_p4_alloc_exec(size, &backing);
}

void rv32rec_exec_free(void *code)
{
	ndrc_rv32_p4_free_exec(code, backing);
	backing = NULL;
}

int rv32rec_exec_publish(void *code, size_t size)
{
	return ndrc_rv32_p4_publish(code, size) == 0;
}

int64_t rv32rec_now_us(void)
{
	return esp_timer_get_time();
}
