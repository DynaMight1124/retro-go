#include <string.h>
#include <stdio.h>
#include <stdatomic.h>

#include "rg_system.h"
#include "rg_settings.h"
#include "carma_profile.h"
#include "carma_dual_profile.h"

typedef struct {
    int64_t present_us;
    int64_t wait_us;
    int64_t copy_us;
    unsigned drops;
} presentation_t;

carma_raster_sample_t *carma_profile_active_raster;

static rg_task_t *raster_worker;
#if CONFIG_FREERTOS_UNICORE
static const bool dual_raster_enabled = false;
#else
static const bool dual_raster_enabled = true;
#endif

void carma_load_settings(void)
{
#ifdef CARMA_DIAGNOSTICS
    carma_profile_enabled = rg_settings_get_boolean(NS_APP, "RaceProfile", true);
#endif
}

bool carma_actor_queue_enabled(void)
{
    return false;
}

void *carma_actor_queue_alloc(size_t size)
{
    return rg_alloc(size, MEM_FAST | MEM_NOPANIC);
}

bool carma_optimized_actor_span_enabled(void)
{
    return true;
}

bool carma_subdivided_perspective_enabled(void)
{
    return true;
}
static atomic_uint worker_ready;
static atomic_uint worker_done;
static struct {
    void (*draw_rows)(void *, unsigned, unsigned);
    void *context;
    bool measure_split;
    int64_t worker_draw_us;
} worker_job;

typedef struct {
    int64_t game_draw_us;
    int64_t worker_draw_us;
    int64_t join_us;
} split_timing_t;

static split_timing_t current_split;


static void raster_worker_main(void *arg)
{
    (void)arg;
    atomic_store_explicit(&worker_ready, 1, memory_order_release);
    rg_task_msg_t message;
    while (rg_task_receive(&message, -1)) {
        int64_t start = worker_job.measure_split ? rg_system_timer() : 0;
        worker_job.draw_rows(worker_job.context, 1, 2);
        if (worker_job.measure_split)
            worker_job.worker_draw_us = rg_system_timer() - start;
        atomic_store_explicit(&worker_done, 1, memory_order_release);
    }
}

bool carma_dual_ready(void)
{
    if (!raster_worker) {
        static bool attempted;
        if (!attempted) {
            attempted = true;
#if !CONFIG_FREERTOS_UNICORE
            raster_worker = rg_task_create("carma_raster", raster_worker_main, NULL, 4096,
                                           1, RG_TASK_PRIORITY_1, 1);
#endif
        }
    }
    return atomic_load_explicit(&worker_ready, memory_order_acquire) != 0;
}

static bool StartRasterJob(void (*rows)(void *, unsigned, unsigned), void *context, bool measure_split)
{
    atomic_store_explicit(&worker_done, 0, memory_order_relaxed);
    worker_job.draw_rows = rows;
    worker_job.context = context;
    worker_job.measure_split = measure_split;
    const rg_task_msg_t message = {.type = 0};
    return rg_task_send(raster_worker, &message, 0);
}

bool carma_dual_start(void (*rows)(void *, unsigned, unsigned), void *context)
{
    return StartRasterJob(rows, context, false);
}

void carma_dual_wait(void)
{
    while (!atomic_load_explicit(&worker_done, memory_order_acquire))
        rg_task_yield();
}

bool carma_dual_run(void (*rows)(void *, unsigned, unsigned), void *context)
{
    if (!carma_profile_enabled) {
        if (!StartRasterJob(rows, context, false))
            return false;
        rows(context, 0, 2);
        carma_dual_wait();
        return true;
    }
    if (!StartRasterJob(rows, context, true))
        return false;
    int64_t game_start = rg_system_timer();
    rows(context, 0, 2);
    int64_t join_start = rg_system_timer();
    carma_dual_wait();
    int64_t end = rg_system_timer();
    current_split.game_draw_us += join_start - game_start;
    current_split.worker_draw_us += worker_job.worker_draw_us;
    current_split.join_us += end - join_start;
    return true;
}

void *carma_dual_alloc(size_t size)
{
    return rg_alloc(size, MEM_SLOW | MEM_NOPANIC);
}

bool carma_dual_enabled(void)
{
    return dual_raster_enabled;
}

bool carma_profile_enabled;

static struct {
    int64_t start;
    int64_t render_start;
    int64_t render_end;
    int64_t present_before_render;
    int64_t present_after_render;
    presentation_t display;
    int64_t pass_us[CARMA_PASS_COUNT];
    carma_raster_sample_t raster[CARMA_RASTER_NONE];
    unsigned viewport_width;
    unsigned viewport_height;
} frame;

static struct {
    int64_t start;
    int64_t sim_us;
    int64_t busy_us, render_us, present_us, wait_us, copy_us, log_us;
    split_timing_t split;
    unsigned frames;
    unsigned renders;
    unsigned drops;
    int64_t pass_us[CARMA_PASS_COUNT];
    carma_raster_sample_t raster[CARMA_RASTER_NONE];
    unsigned max_width, max_height;
    uint64_t track_setup_cycles;
    unsigned track_hot_triangles, track_affine_triangles;
    unsigned sampled_pixels, rejected_pixels, sampled_rows, hidden_rows;
} window;

void carma_profile_depth_sample(unsigned pixels, unsigned rejected)
{
    window.sampled_pixels += pixels;
    window.rejected_pixels += rejected;
    window.sampled_rows++;
    window.hidden_rows += pixels == rejected;
}

void carma_profile_track_triangle(uint32_t setup, bool affine)
{
    window.track_hot_triangles++;
    window.track_affine_triangles += affine;
    window.track_setup_cycles += setup;
}

void carma_profile_reset(void)
{
    carma_profile_active_raster = NULL;
    frame.start = 0;
    window.start = 0;
}

void carma_profile_begin_frame(int64_t now)
{
    frame.start = now;
    current_split = (split_timing_t){0};
    frame.render_start = 0;
    frame.render_end = 0;
    frame.display = (presentation_t){0};
    memset(frame.pass_us, 0, sizeof(frame.pass_us));
    memset(frame.raster, 0, sizeof(frame.raster));
    frame.viewport_width = 0;
    frame.viewport_height = 0;
    if (carma_profile_enabled && window.start == 0) {
        memset(&window, 0, sizeof(window));
        window.start = now;
    }
}

void carma_profile_raster_pass(carma_raster_pass_t pass)
{
    carma_profile_active_raster = frame.start && pass != CARMA_RASTER_NONE
        ? &frame.raster[pass] : NULL;
}

bool carma_profile_track_active(void)
{
    return carma_profile_active_raster == &frame.raster[CARMA_RASTER_TRACK];
}

bool carma_dual_track_active(void)
{
    return dual_raster_enabled && carma_profile_track_active();
}

bool carma_profile_actor_active(void)
{
    return carma_profile_active_raster == &frame.raster[CARMA_RASTER_ACTORS];
}

void carma_profile_begin_render(void)
{
    frame.present_before_render = frame.display.present_us;
    frame.render_start = rg_system_timer();
}

void carma_profile_end_render(void)
{
    frame.render_end = rg_system_timer();
    frame.present_after_render = frame.display.present_us;
}

int64_t carma_profile_begin_present(void)
{
    return carma_profile_enabled && frame.start ? rg_system_timer() : 0;
}

void carma_profile_end_copy(int64_t start)
{
    if (start)
        frame.display.copy_us += rg_system_timer() - start;
}

void carma_profile_end_present(int64_t start)
{
    if (start)
        frame.display.present_us += rg_system_timer() - start;
}

void carma_profile_drop_present(void)
{
    if (frame.start)
        frame.display.drops++;
}

void carma_profile_end_display_wait(int64_t start)
{
    if (start)
        frame.display.wait_us += rg_system_timer() - start;
}

int64_t carma_profile_begin_pass(void)
{
    // Exclude synchronous display and palette callbacks from render passes.
    return carma_profile_enabled && frame.start && frame.render_start && !frame.render_end
        ? rg_system_timer() - frame.display.present_us : 0;
}

void carma_profile_end_pass(carma_render_pass_t pass, int64_t start)
{
    carma_profile_checkpoint(pass, start);
}

int64_t carma_profile_checkpoint(carma_render_pass_t pass, int64_t start)
{
    if (!start)
        return 0;
    int64_t now = rg_system_timer();
    if (frame.render_start && !frame.render_end)
        now -= frame.display.present_us;
    frame.pass_us[pass] += now - start;
    return now;
}

void carma_profile_viewport(unsigned width, unsigned height)
{
    if (frame.start && frame.render_start && !frame.render_end) {
        frame.viewport_width = width;
        frame.viewport_height = height;
    }
}

void carma_profile_end_frame(int64_t now)
{
    if (!frame.start || !carma_profile_enabled) {
        frame.start = 0;
        return;
    }

    int64_t busy_us = now - frame.start;
    int64_t render_us = 0;
    for (size_t i = 0; i < CARMA_PASS_COUNT; i++)
        window.pass_us[i] += frame.pass_us[i];
    if (frame.render_end) {
        // The display callbacks run synchronously inside RenderAFrame.
        render_us = frame.render_end - frame.render_start
                  - (frame.present_after_render - frame.present_before_render);
        window.renders++;
        for (size_t i = 0; i < CARMA_RASTER_NONE; i++) {
            window.raster[i].cycles += frame.raster[i].cycles;
            window.raster[i].triangles += frame.raster[i].triangles;
            window.raster[i].faces += frame.raster[i].faces;
            window.raster[i].groups += frame.raster[i].groups;
            window.raster[i].empty_groups += frame.raster[i].empty_groups;
        }
        if (frame.viewport_width && frame.viewport_height) {
            if (frame.viewport_width > window.max_width)
                window.max_width = frame.viewport_width;
            if (frame.viewport_height > window.max_height)
                window.max_height = frame.viewport_height;
        }
    }
    window.frames++;
    int64_t render_and_present_us = render_us + frame.display.present_us;
    int64_t simulation_us = busy_us - render_and_present_us;
    window.sim_us += simulation_us;
    window.busy_us += busy_us;
    window.render_us += render_us;
    window.present_us += frame.display.present_us;
    window.wait_us += frame.display.wait_us;
    window.copy_us += frame.display.copy_us;
    window.split.game_draw_us += current_split.game_draw_us;
    window.split.worker_draw_us += current_split.worker_draw_us;
    window.split.join_us += current_split.join_us;
    window.drops += frame.display.drops;
    frame.start = 0;

    if (now - window.start >= 3000000) {
        int64_t log_start = rg_system_timer();
        const unsigned n = window.renders ? window.renders : 1;
        const unsigned mhz = rg_system_get_cpu_speed();
        const uint64_t divisor = (uint64_t)(mhz ? mhz : 1) * n;
        const carma_raster_sample_t *a = &window.raster[CARMA_RASTER_ACTORS];
        const carma_raster_sample_t *t = &window.raster[CARMA_RASTER_TRACK];
        // Bound the message including the Retro-Go prefix in its 300-byte log buffer.
        char line[244];
        snprintf(line, sizeof(line),
                 "PROFILE race_ms=%u frames=%u rendered=%u drop=%u %ux%u %c%c%c%c "
                 "sim=%u A=%u/%u/%u/%u T=%u/%u/%u/%u empty=%u/%u "
                 "Z=%u/%u/%u reject=%u/%u hidden=%u/%u cores=%u/%u/%u scale=%u",
                 (unsigned)((now - window.start) / 1000), window.frames, window.renders,
                 window.drops, window.max_width, window.max_height,
                 dual_raster_enabled ? 'D' : '-', carma_subdivided_perspective_enabled() ? 'S' : '-',
                 carma_optimized_actor_span_enabled() ? 'A' : '-', carma_actor_queue_enabled() ? 'Q' : '-',
                 (unsigned)(window.sim_us / window.frames),
                 (unsigned)(window.pass_us[CARMA_PASS_SCENE_ACTORS] / n),
                 (unsigned)(a->cycles / divisor), a->faces / n, a->triangles / n,
                 (unsigned)(window.pass_us[CARMA_PASS_SCENE_TRACK] / n),
                 (unsigned)(t->cycles / divisor), t->faces / n, t->triangles / n,
                 t->empty_groups, t->groups,
                 (unsigned)(window.track_setup_cycles / divisor),
                 window.track_hot_triangles, window.track_affine_triangles,
                 window.rejected_pixels, window.sampled_pixels,
                 window.hidden_rows, window.sampled_rows,
                 (unsigned)(window.split.game_draw_us / n),
                 (unsigned)(window.split.worker_draw_us / n),
                 (unsigned)(window.split.join_us / n),
                 (unsigned)(window.pass_us[CARMA_PASS_SCALE] / n));
        // Render buckets are per render. Display and loop costs are per game tick.
        const int64_t *pass = window.pass_us;
        int64_t setup = pass[CARMA_PASS_SCENE_SETUP] + pass[CARMA_PASS_SCENE_FINISH];
        int64_t other = window.render_us - setup - pass[CARMA_PASS_SCENE_ACTORS]
            - pass[CARMA_PASS_SCENE_TRACK] - pass[CARMA_PASS_SCALE] - pass[CARMA_PASS_CLEAR]
            - pass[CARMA_PASS_BACKGROUND] - pass[CARMA_PASS_SHADOWS] - pass[CARMA_PASS_MIRROR]
            - pass[CARMA_PASS_HUD] - pass[CARMA_PASS_SCENE_DEPTH_SKY] - pass[CARMA_PASS_SCENE_PARTICLES];
        int64_t gap = now - window.start - window.busy_us;
        unsigned ticks = window.frames;
        RG_LOGI("TIME us clear=%u bg=%u shadow=%u depth=%u fx=%u setup=%u mirror=%u hud=%u "
                "other=%d copy=%u wait=%u submit=%d gap=%d log=%u "
                "phys=%u ai=%u ped=%u force=%u wall=%u pairs=%u",
                (unsigned)(pass[CARMA_PASS_CLEAR] / n), (unsigned)(pass[CARMA_PASS_BACKGROUND] / n),
                (unsigned)(pass[CARMA_PASS_SHADOWS] / n), (unsigned)(pass[CARMA_PASS_SCENE_DEPTH_SKY] / n),
                (unsigned)(pass[CARMA_PASS_SCENE_PARTICLES] / n), (unsigned)(setup / n),
                (unsigned)(pass[CARMA_PASS_MIRROR] / n), (unsigned)(pass[CARMA_PASS_HUD] / n),
                (int)(other / n), (unsigned)(window.copy_us / ticks), (unsigned)(window.wait_us / ticks),
                (int)((window.present_us - window.copy_us - window.wait_us) / ticks),
                (int)((gap - window.log_us) / ticks), (unsigned)(window.log_us / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_PHYSICS] / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_OPPONENTS] / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_PEDESTRIANS] / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_FORCE] / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_WALL] / ticks),
                (unsigned)(pass[CARMA_PASS_SIM_PAIRS] / ticks));
        RG_LOGI("%s", line);
        // Include this report and the tick/delay after it in the next window.
        memset(&window, 0, sizeof(window));
        window.start = now;
        window.log_us = rg_system_timer() - log_start;
    }
}
