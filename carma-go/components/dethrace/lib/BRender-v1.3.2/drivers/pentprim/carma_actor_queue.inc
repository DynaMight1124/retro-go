/* Ordered double-buffered batches scoped to one homogeneous BRender group. */
enum { ACTOR_BATCH_SPANS = 16 };

typedef struct {
    actor_span_t spans[ACTOR_BATCH_SPANS];
    unsigned count;
} actor_batch_t;

static actor_batch_t *actor_batches;
static actor_batch_t *pending_batch, *worker_batch;
static bool actor_queue_active;

void BR_ASM_CALL TriangleRender_ZTI_I8_D16_64(brp_block *, brp_vertex *, brp_vertex *, brp_vertex *);

void carma_actor_queue_begin(uintptr_t render)
{
    if (render != (uintptr_t)TriangleRender_ZTI_I8_D16_64 ||
        !carma_actor_queue_enabled() || !carma_optimized_actor_span_enabled() ||
        !carma_profile_actor_active() || !carma_dual_ready())
        return;
    if (!actor_batches)
        actor_batches = carma_actor_queue_alloc(2 * sizeof(*actor_batches));
    if (!actor_batches)
        return;

    pending_batch = &actor_batches[0];
    pending_batch->count = 0;
    worker_batch = NULL;
    actor_queue_active = true;
}

static void DrawActorBatch(void *context, unsigned first, unsigned stride)
{
    (void)first;
    (void)stride;
    actor_batch_t *batch = context;
    for (unsigned i = 0; i < batch->count; ++i)
        DrawCapturedActorSpan(&batch->spans[i]);
}

static void JoinActorBatch(void)
{
    if (!worker_batch)
        return;
    carma_dual_wait();
    worker_batch = NULL;
}

static void QueueActorSpan(uint32_t *minor, uint32_t step, int32_t *count, int dirn)
{
    actor_span_t *span = &pending_batch->spans[pending_batch->count++];
    *span = CaptureActorSpan(*minor, step, *count, dirn);
    AdvanceActorSpan(span, minor, count);
    if (pending_batch->count < ACTOR_BATCH_SPANS)
        return;

    JoinActorBatch();
    if (!carma_dual_start(DrawActorBatch, pending_batch)) {
        DrawActorBatch(pending_batch, 0, 1);
    } else {
        worker_batch = pending_batch;
        pending_batch = &actor_batches[pending_batch == &actor_batches[0] ? 1 : 0];
    }
    pending_batch->count = 0;
}

void carma_actor_queue_end(void)
{
    if (!actor_queue_active)
        return;
    actor_queue_active = false;
    JoinActorBatch();
    if (pending_batch->count) {
        DrawActorBatch(pending_batch, 0, 1);
    }
}
