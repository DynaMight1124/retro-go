#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool carma_dual_ready(void);
bool carma_dual_enabled(void);
bool carma_dual_track_active(void);
void *carma_dual_alloc(size_t size);
bool carma_dual_run(void (*rows)(void *, unsigned, unsigned), void *context);

bool carma_subdivided_perspective_enabled(void);

bool carma_dual_start(void (*rows)(void *, unsigned, unsigned), void *context);
void carma_dual_wait(void);
bool carma_actor_queue_enabled(void);
void *carma_actor_queue_alloc(size_t size);
void carma_actor_queue_begin(uintptr_t render);
void carma_actor_queue_end(void);
