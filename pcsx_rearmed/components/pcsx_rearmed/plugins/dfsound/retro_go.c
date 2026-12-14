#include <stddef.h>

#include <string.h>
#include <rg_system.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "out.h"

/* Keep a single block in flight. A PAL tick is normally 882 stereo frames,
 * but the SPU can reap multiple mixer jobs together. Split larger bursts
 * without dropping samples or allowing the producer to run ahead. */
static rg_audio_frame_t block[1024];
static size_t block_count;
static SemaphoreHandle_t available, ready;
static bool attempted;
uint64_t retrogo_audio_wait_us;

static void audio_output(void *arg)
{
    for (;;) {
        xSemaphoreTake(ready, portMAX_DELAY);
        rg_audio_submit(block, block_count);
        xSemaphoreGive(available);
    }
}

void retrogo_audio_drain(void)
{
    if (available) {
        xSemaphoreTake(available, portMAX_DELAY);
        xSemaphoreGive(available);
    }
}

static void start_output(void)
{
    attempted = true;
    available = xSemaphoreCreateBinary();
    ready = xSemaphoreCreateBinary();
    /* Run briefly above the emulation task, then sleep in the audio driver.
     * The GPU and SPU mixer already share core 0. */
    if (available && ready &&
        rg_task_create("psx_audio", audio_output, NULL, 4096, 1, RG_TASK_PRIORITY_6, 1)) {
        xSemaphoreGive(available);
        RG_LOGI("Audio output: asynchronous, 44.1 kHz stereo");
        return;
    }
    if (available) vSemaphoreDelete(available);
    if (ready) vSemaphoreDelete(ready);
    available = ready = NULL;
    RG_LOGW("Audio output: using synchronous fallback");
}

static int retro_go_init(void)
{
    /* rg_system_init() owns and initializes the selected audio sink. */
    return 0;
}

static void retro_go_finish(void)
{
    retrogo_audio_drain();
}

static int retro_go_busy(void)
{
    /* Tempo adjustment is disabled for this frontend, so no queue-depth
     * approximation is required here. */
    return 1;
}

static void retro_go_feed(void *data, int bytes)
{
    if (!data || bytes < (int)sizeof(rg_audio_frame_t))
        return;
    if (!attempted)
        start_output();

    const rg_audio_frame_t *src = data;
    size_t count = (size_t)bytes / sizeof(*src);
    if (!available) {
        int64_t start = rg_system_timer();
        rg_audio_submit(src, count);
        retrogo_audio_wait_us += rg_system_timer() - start;
        return;
    }
    while (count) {
        int64_t start = rg_system_timer();
        xSemaphoreTake(available, portMAX_DELAY);
        retrogo_audio_wait_us += rg_system_timer() - start;
        block_count = count > RG_COUNT(block) ? RG_COUNT(block) : count;
        memcpy(block, src, block_count * sizeof(*src));
        src += block_count;
        count -= block_count;
        xSemaphoreGive(ready);
    }
}

void out_register_retro_go(struct out_driver *drv)
{
    drv->name = "retro-go";
    drv->init = retro_go_init;
    drv->finish = retro_go_finish;
    drv->busy = retro_go_busy;
    drv->feed = retro_go_feed;
}
