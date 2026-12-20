/*
 * ThumbyCraft — Retro-Go Main Entry Point.
 *
 * Links the ThumbyCraft raycasting voxel engine to the Retro-Go system
 * services: Display, Audio, Inputs, and Storage.
 *
 * Uses the split tick/render architecture from the original device code:
 *   Phase 1: craft_main_tick   — input + physics (core 0 only)
 *   Phase 2: craft_main_render — dual-core tile-based work-stealing raycaster
 *   Phase 3: craft_main_draw_hud — HUD overlay (core 0 only, after render done)
 */

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include "rg_system.h"
#include "rg_storage.h"

#include "craft_main.h"
#include "craft_world.h"
#include "craft_audio.h"
#include "craft_render.h"
#include "craft_save.h"
#include "craft_save_flash.h"
#include "craft_menu.h"
#include "craft_title.h"
#include "craft_blocks.h"
#include "craft_font.h"
#include "craft_settings.h"
#include "slot_layout.h"

#define AUDIO_BUF_SIZE 512

static rg_surface_t *update;
static rg_surface_t *surfaces[2];
static rg_app_t *app;

/* --- Dual-core tile-based work-stealing render ----------------------
 *
 * The screen is sliced into TILE_COUNT horizontal bands of TILE_H
 * rows each. Both cores grab tiles from a single atomic counter —
 * whichever core finishes its current tile first grabs the next one.
 * This matches the original RP2350 dual-core design exactly. */
#define TILE_H            8
#define TILE_COUNT        (CRAFT_FB_H / TILE_H)

static volatile uint32_t s_next_tile;
static volatile bool     s_render_done;
static SemaphoreHandle_t s_render_sem;

static void run_tiles(void) {
    for (;;) {
        uint32_t t = __atomic_fetch_add(&s_next_tile, 1, __ATOMIC_RELAXED);
        if (t >= TILE_COUNT) break;
        int y0 = (int)t * TILE_H;
        int y1 = y0 + TILE_H;
        if (y1 > CRAFT_FB_H) y1 = CRAFT_FB_H;
        craft_main_render_strip(y0, y1);
    }
}

/* Core 1 render worker task — pinned to core 1, sits waiting for work. */
static void render_worker_task(void *arg) {
    for (;;) {
        /* Wait for the main game thread to signal render work. */
        xSemaphoreTake(s_render_sem, portMAX_DELAY);
        run_tiles();
        s_render_done = true;
    }
}

/* Background audio synthesis task. Runs at 22050 Hz and feeds I2S.
 * Blocks on rg_audio_submit when the queue is full, self-throttling to
 * the exact physical playback speed of the hardware. */
static void audio_task(void *arg) {
    static int16_t mono_buf[AUDIO_BUF_SIZE];
    static rg_audio_frame_t stereo_buf[AUDIO_BUF_SIZE];
    while (1) {
        int samples = craft_audio_render(mono_buf, AUDIO_BUF_SIZE);
        if (samples > 0) {
            for (int i = 0; i < samples; i++) {
                stereo_buf[i].left = mono_buf[i];
                stereo_buf[i].right = mono_buf[i];
            }
            rg_audio_submit(stereo_buf, samples);
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

/* --- Edge-trigger state ------------------------------------------- */
typedef struct { bool prev; uint32_t pressed_at_ms; } EdgeState;
static EdgeState e_a, e_b, e_lb, e_rb, e_menu;

static void edge_update(EdgeState *e, bool now, uint32_t t_ms,
                        bool *pressed, bool *long_pressed) {
    *pressed = false;
    *long_pressed = false;
    if (now && !e->prev) { *pressed = true; e->pressed_at_ms = t_ms; }
    if (now && e->prev && t_ms - e->pressed_at_ms > 400) *long_pressed = true;
    e->prev = now;
}

/* --- Drain menu requests into platform actions -------------------- */
static void drain_requests(void) {
    if (craft_main_take_save_request()) {
        static uint8_t *buf = NULL;
        if (!buf) buf = rg_alloc(CRAFT_SAVE_MAX_BYTES, MEM_SLOW);
        int slot = craft_main_save_slot();
        size_t n = craft_main_save(buf, CRAFT_SAVE_MAX_BYTES);
        if (n > 0 && craft_save_flash_write_slot(
                         slot, craft_save_flash_pick_next_seq(),
                         buf, n, craft_main_thumb())) {
            craft_menu_toast("World saved");
        } else {
            craft_menu_toast("Save failed");
        }
    }
    if (craft_main_take_load_request()) {
        int slot = craft_main_save_slot();
        const uint8_t *blob;
        size_t blob_n = craft_save_flash_read_slot(slot, &blob);
        if (blob_n > 0) {
            if (craft_main_load(blob, blob_n)) {
                craft_settings_apply();
                craft_menu_toast("World loaded");
            } else {
                craft_menu_toast("Load failed");
            }
        } else {
            craft_menu_toast("No save found");
        }
    }
    (void)craft_main_take_new_world_request();   /* engine handles it */
}

/* Platform-random hook used by craft_main's next_seed(). */
uint32_t craft_platform_rand32(void) {
    return esp_random();
}

static bool screenshot_handler(const char *filename, int width, int height) {
    return rg_surface_save_image_file(surfaces[1] ? surfaces[1] : update,
                                      filename, width, height);
}

static bool save_state_handler(const char *filename) {
    rg_gui_alert("Not implemented", "Please use the in-game menu");
    return false;
}

static bool load_state_handler(const char *filename) {
    rg_gui_alert("Not implemented", "Please use the in-game menu");
    return false;
}

static bool reset_handler(bool hard) {
    rg_gui_alert("Not implemented", "Please use the in-game menu");
    return false;
}

static void event_handler(int event, void *arg) {
    if (event == RG_EVENT_REDRAW) {
        rg_display_submit(surfaces[1] ? surfaces[1] : update, 0);
    } else if (event == RG_EVENT_SHUTDOWN) {
        rg_audio_set_mute(true);
    }
}

static void game_task(void *arg) {
    uint16_t *g_fb = (uint16_t *)update->data;

    // Fill screen with splash color
    for (int i = 0; i < CRAFT_FB_W * CRAFT_FB_H; i++) {
        g_fb[i] = 0x8C71; /* dim slate */
    }
    craft_font_draw_2x(g_fb, "ThumbyCraft", 14, 50, 0xFFFF);
    craft_font_draw(g_fb, "loading...", 38, 70, 0xCE79);
    rg_display_submit(update, 0);

    craft_settings_set_root(RG_BASE_PATH_SAVES "/thumbycraft");
    craft_blocks_build_textures();
    craft_title_init(g_fb);

    // Run title screen picker
    CraftTitleAction act = CRAFT_TITLE_STILL;
    while (act == CRAFT_TITLE_STILL) {
        uint32_t gamepad = rg_input_read_gamepad();
        if (gamepad & RG_KEY_OPTION) {
            rg_gui_game_menu();
            continue;
        }
        CraftInput in_t = {0};
        in_t.up    = (gamepad & RG_KEY_UP) != 0;
        in_t.down  = (gamepad & RG_KEY_DOWN) != 0;
        in_t.left  = (gamepad & RG_KEY_LEFT) != 0;
        in_t.right = (gamepad & RG_KEY_RIGHT) != 0;
        in_t.a     = (gamepad & RG_KEY_A) != 0;
        in_t.b     = (gamepad & RG_KEY_B) != 0;
        in_t.lb    = (gamepad & (RG_KEY_SELECT | RG_KEY_L)) != 0;
        in_t.rb    = (gamepad & (RG_KEY_START | RG_KEY_R)) != 0;
        in_t.menu  = (gamepad & RG_KEY_MENU) != 0;

        act = craft_title_step(&in_t);
        /* This phase has one surface, so do not overwrite it while the
         * asynchronous display task is consuming the previous frame. */
        while (rg_display_is_busy()) taskYIELD();
        craft_title_draw();
        rg_display_submit(update, 0);
        
        // Feed watchdog/yield CPU to system tasks
        rg_task_yield();
    }

    // Set active region and initialize based on action
    if (act == CRAFT_TITLE_LOAD) {
        int slot = craft_title_chosen_slot();
        const uint8_t *blob;
        size_t blob_n = craft_save_flash_read_slot(slot, &blob);
        if (blob_n > 0) {
            uint32_t boot_seed = (uint32_t)blob[8]
                               | ((uint32_t)blob[9]  << 8)
                               | ((uint32_t)blob[10] << 16)
                               | ((uint32_t)blob[11] << 24);
            uint32_t chunks_nonce = (uint32_t)blob[CRAFT_SAVE_OFF_CHUNKS_NONCE + 0]
                                  | ((uint32_t)blob[CRAFT_SAVE_OFF_CHUNKS_NONCE + 1] << 8)
                                  | ((uint32_t)blob[CRAFT_SAVE_OFF_CHUNKS_NONCE + 2] << 16)
                                  | ((uint32_t)blob[CRAFT_SAVE_OFF_CHUNKS_NONCE + 3] << 24);
            craft_main_set_save_slot(slot);
            craft_main_set_slot_nonce(slot, chunks_nonce);
            craft_main_set_active_region(slot);
            craft_main_init(g_fb, boot_seed);
            craft_main_load(blob, blob_n);
        } else {
            craft_main_set_active_region(TBC_REGION_SCRATCH);
            craft_main_init(g_fb, esp_random());
        }
    } else {
        craft_main_set_active_region(TBC_REGION_SCRATCH);
        craft_main_init(g_fb, esp_random());
    }

    /* Apply persisted app settings after world init/load (since
     * craft_main_init resets invert Y and music). */
    craft_settings_apply();

    uint32_t last_time = rg_system_timer();
    int fps_value = 30;
    int fps_frames = 0;
    uint32_t fps_window = last_time;
    bool second_buffer_attempted = false;

    // Main Game Loop — split tick/render like the original device code
    while (1) {
        int64_t frame_start = rg_system_timer();
        /* The title and the single-buffer fallback submit the render surface
         * itself, so wait before reusing it. With a staging surface, rendering
         * can overlap the display transfer from the previous frame. */
        if (!surfaces[1]) {
            while (rg_display_is_busy()) taskYIELD();
        }
        update = surfaces[0];
        craft_main_set_framebuffer((uint16_t *)update->data);

        uint32_t now = (uint32_t)frame_start;
        float dt_actual = (now - last_time) * 1e-6f;
        float dt = dt_actual;
        if (dt > 0.1f) dt = 0.1f;
        last_time = now;

        uint32_t gamepad = rg_input_read_gamepad();

        // Retro-Go system menu (RG_KEY_MENU is passed through to ThumbyCraft)
        if (gamepad & RG_KEY_OPTION) {
            rg_gui_game_menu();
            /* Sync edge state so buttons held while closing the menu do not
             * fire a spurious press edge on the first gameplay frame. */
            uint32_t after = rg_input_read_gamepad();
            e_a.prev    = (after & RG_KEY_A) != 0;
            e_b.prev    = (after & RG_KEY_B) != 0;
            e_lb.prev   = (after & (RG_KEY_SELECT | RG_KEY_L)) != 0;
            e_rb.prev   = (after & (RG_KEY_START | RG_KEY_R)) != 0;
            e_menu.prev = (after & RG_KEY_MENU) != 0;
            last_time = rg_system_timer();
            continue;
        }

        uint32_t t_ms = now / 1000;
        CraftInput in = {0};
        in.up    = (gamepad & RG_KEY_UP) != 0;
        in.down  = (gamepad & RG_KEY_DOWN) != 0;
        in.left  = (gamepad & RG_KEY_LEFT) != 0;
        in.right = (gamepad & RG_KEY_RIGHT) != 0;
        in.a     = (gamepad & RG_KEY_A) != 0;
        in.b     = (gamepad & RG_KEY_B) != 0;
        in.lb    = (gamepad & (RG_KEY_SELECT | RG_KEY_L)) != 0;
        in.rb    = (gamepad & (RG_KEY_START | RG_KEY_R)) != 0;
        in.menu  = (gamepad & RG_KEY_MENU) != 0;

        bool dummy;
        edge_update(&e_a,    in.a,    t_ms, &in.a_pressed,    &in.a_long);
        edge_update(&e_b,    in.b,    t_ms, &in.b_pressed,    &dummy);
        edge_update(&e_lb,   in.lb,   t_ms, &in.lb_pressed,   &dummy);
        edge_update(&e_rb,   in.rb,   t_ms, &in.rb_pressed,   &dummy);
        edge_update(&e_menu, in.menu, t_ms, &in.menu_pressed, &in.menu_long);

        /* Phase 1: input + physics on core 0 only (no rendering). */
        craft_main_tick(&in, dt);
        drain_requests();
        craft_settings_poll();

        /* Phase 2a: compute camera basis (core 0 only — writes shared state). */
        craft_main_render_begin();

        /* Phase 2b: tile-based work-stealing render across both cores.
         * Reset the shared tile counter and release the render worker. */
        __atomic_store_n(&s_next_tile, 0, __ATOMIC_RELAXED);
        s_render_done = false;
        xSemaphoreGive(s_render_sem);  /* wake core 1 render worker */
        run_tiles();                   /* core 0 also renders tiles */
        while (!s_render_done) { taskYIELD(); }  /* wait for core 1 */

        /* Phase 3: HUD overlay — single-core, after both strips done. */
        craft_main_draw_hud(fps_value);

        /* Allocate presentation storage only after the first render, so the
         * z-buffer and lookup table get first claim on internal SRAM. It lives
         * in PSRAM: rendering remains on surfaces[0], while this buffer
         * receives one sequential copy before asynchronous display. */
        if (!second_buffer_attempted) {
            second_buffer_attempted = true;
            surfaces[1] = rg_surface_create(CRAFT_FB_W, CRAFT_FB_H,
                                             RG_PIXEL_565_LE,
                                             MEM_SLOW | MEM_NOPANIC);
        }

        int64_t wait_us = 0;
        rg_surface_t *present = update;
        if (surfaces[1]) {
            int64_t w0 = rg_system_timer();
            while (rg_display_is_busy()) taskYIELD();
            wait_us = rg_system_timer() - w0;
            memcpy(surfaces[1]->data, update->data,
                   (size_t)update->stride * update->height);
            present = surfaces[1];
        }
        rg_display_submit(present, 0);

        // Procedural Audio rendering is now handled by the background audio_task on Core 1.

        // FPS calculation window
        fps_frames++;
        if (now - fps_window > 1000000) {
            fps_value = fps_frames;
            fps_frames = 0;
            fps_window = now;
        }

        // Keep system ticking and processes running (excluding display wait)
        int64_t busy_us = (rg_system_timer() - frame_start) - wait_us;
        rg_system_tick(busy_us > 0 ? busy_us : 0);
    }
}

void app_main(void) {
    const rg_config_t config = {
        .sampleRate = 22050,
        .frameRate = 30,
        .storageRequired = true,
        .romRequired = false,
        .handlers = {
            .loadState = &load_state_handler,
            .saveState = &save_state_handler,
            .reset = &reset_handler,
            .screenshot = &screenshot_handler,
            .event = &event_handler,
        },
    };
    app = rg_system_init(&config);
    app->frameskip = -1; /* Disable auto frameskip */

    // Pre-allocate the world voxel array before surfaces and worker task stacks
    // fragment internal SRAM, maximizing the largest contiguous block.
    craft_world_blocks = rg_alloc(CRAFT_WORLD_VOXELS, MEM_FAST);

    // Create a 128x128 16-bit RGB565 surface
    update = rg_surface_create(CRAFT_FB_W, CRAFT_FB_H, RG_PIXEL_565_LE, MEM_FAST);
    surfaces[0] = update;
    if (!rg_settings_exists(NS_APP, "DispScaling"))
        rg_display_set_scaling(RG_DISPLAY_SCALING_FIT);
    if (!rg_settings_exists(NS_APP, "DispFilter"))
        rg_display_set_filter(RG_DISPLAY_FILTER_OFF);

    // Create the render synchronisation semaphore
    s_render_sem = xSemaphoreCreateBinary();

    // Match the display/audio task priority so a claimed tile is not starved
    // while core 0 waits at the frame barrier.
    xTaskCreatePinnedToCore(&render_worker_task, "render1", 12 * 1024,
                            NULL, 6, NULL, 1);

    // Initialise audio state with ambient hiss disabled before audio_task starts,
    // so the title screen is completely silent (music starts in craft_main_init).
    craft_audio_init();
    craft_audio_set_ambient(0.0f);

    // Spawn audio synthesis thread on core 1 at priority 6.
    // Pinning to Core 1 keeps it close to the hardware audio interrupts and off the game thread.
    xTaskCreatePinnedToCore(&audio_task, "audio_task", 4 * 1024,
                            NULL, 6, NULL, 1);

    // Spawn game thread on core 0
    rg_task_create("thumbycraft_game", &game_task, NULL, 16 * 1024, 1, RG_TASK_PRIORITY_5, 0);

    while (1) {
        rg_task_delay(1000);
    }
}
