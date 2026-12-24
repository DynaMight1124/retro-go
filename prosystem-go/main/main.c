#include <rg_system.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Bios.h"
#include "BupChip.h"
#include "Cartridge.h"
#include "Database.h"
#include "Maria.h"
#include "Memory.h"
#include "Palette.h"
#include "Pokey.h"
#include "ProSystem.h"
#include "Region.h"
#include "Tia.h"

#if RG_SCREEN_PIXEL_FORMAT == 0
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_BE
#else
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_LE
#endif

#define SAVE_STATE_SIZE      49221
#define FAST_SAVE_STATE_SIZE 83968
#define AUDIO_RATE_NTSC      31440
#define AUDIO_RATE_PAL       31200

static rg_app_t *app;
static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_surface_t *lastCompleteUpdate;

static void *rom_data = NULL;
static bool rom_persistent = false;
static uint8_t *bank_cache_slots[2] = {NULL, NULL};
static int bank_cache_count = 0;
static uint8_t keyboard_data[17] = {0};
static rg_audio_frame_t *audioBuffer = NULL;

static int difficulty      = 1; // 1 = Beginner (B), 0 = Advanced (A)
static int low_pass_filter = 0;
static int32_t low_pass_prev = 0;

static bool start_held = false;
static bool start_long_fired = false;
static int64_t start_press_time = 0;
static int pause_pulse_frames = 0;

static const char *SETTING_DIFFICULTY = "difficulty";
static const char *SETTING_LOW_PASS   = "low_pass";

static void build_palette(void)
{
    for (int i = 0; i < 256; i++)
    {
        uint16_t r = palette_data[i * 3 + 0];
        uint16_t g = palette_data[i * 3 + 1];
        uint16_t b = palette_data[i * 3 + 2];
        uint16_t color = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
        if (FB_PIXEL_FORMAT == RG_PIXEL_PAL565_BE)
            color = (uint16_t)((color >> 8) | (color << 8));
        updates[0]->palette[i] = color;
        updates[1]->palette[i] = color;
    }
}

static rg_surface_t *create_indexed_surface(int width, int height, uint32_t alloc_flags)
{
    rg_surface_t *surface = rg_surface_create(width, height, FB_PIXEL_FORMAT, alloc_flags | MEM_NOPANIC);
    if (!surface && alloc_flags != MEM_SLOW)
        surface = rg_surface_create(width, height, FB_PIXEL_FORMAT, MEM_SLOW);
    if (!surface)
        RG_PANIC("Failed to allocate video surface");

    // If the surface landed in PSRAM (requested or via relaxed-capability fallback),
    // keep its 512-byte palette in internal RAM so the display task does not hit
    // PSRAM for per-pixel palette lookups.
    if (PTR_IN_SPIRAM(surface->palette))
    {
        uint16_t *fast_palette = rg_alloc(256 * sizeof(uint16_t), MEM_FAST | MEM_NOPANIC);
        if (fast_palette)
        {
            surface->palette = fast_palette;
            surface->free_palette = true;
        }
    }

    return surface;
}

static void init_video_surfaces(int width, int height)
{
    if (updates[0] || updates[1])
    {
        rg_display_sync();
        if (updates[0]) { rg_surface_free(updates[0]); updates[0] = NULL; }
        if (updates[1]) { rg_surface_free(updates[1]); updates[1] = NULL; }
    }

    // At 160px native width (160A/160B mode, ~95% of A7800 games), both surfaces
    // fit in internal RAM (35.6 KB x 2 NTSC / 43.5 KB x 2 PAL), eliminating all
    // PSRAM video traffic. At 320px width, keep primary in internal RAM and
    // secondary in PSRAM with an internal-RAM palette.
    uint32_t second_mem = (width <= 160) ? MEM_FAST : MEM_SLOW;
    updates[0] = create_indexed_surface(width, height, MEM_FAST);
    updates[1] = create_indexed_surface(width, height, second_mem);
    currentUpdate = updates[0];
    lastCompleteUpdate = NULL;
    maria_surface = (uint8_t *)currentUpdate->data;
    maria_surface_stride = (uint16_t)width;
    maria_surface_size = (uint32_t)(width * height);
    build_palette();
}

static void resample_bupchip(const short *source, rg_audio_frame_t *target, uint32_t length)
{
    const uint32_t src_len = CORETONE_BUFFER_SAMPLES * 4;
    for (uint32_t i = 0; i < length; i++)
    {
        uint32_t pos = (i * src_len) / length;
        if (pos >= src_len)
            pos = src_len - 1;
        int32_t left = target[i].left + source[pos * 2 + 0];
        int32_t right = target[i].right + source[pos * 2 + 1];
        if (left > INT16_MAX) left = INT16_MAX;
        else if (left < INT16_MIN) left = INT16_MIN;
        if (right > INT16_MAX) right = INT16_MAX;
        else if (right < INT16_MIN) right = INT16_MIN;
        target[i].left = (int16_t)left;
        target[i].right = (int16_t)right;
    }
}

static void mix_audio(void)
{
    const uint32_t count = tia_size;
    if (low_pass_filter)
    {
        int32_t lp = low_pass_prev;
        const int32_t factor_a = (60 * 0x10000) / 100;
        const int32_t factor_b = 0x10000 - factor_a;

        if (cartridge_pokey_address)
        {
            for (uint32_t i = 0; i < count; i++)
            {
                int32_t raw = ((int32_t)tia_buffer[i] + (int32_t)pokey_buffer[i]) * 88;
                lp = ((lp * factor_a) + (raw * factor_b)) >> 16;
                audioBuffer[i].left = (int16_t)lp;
                audioBuffer[i].right = (int16_t)lp;
            }
        }
        else
        {
            for (uint32_t i = 0; i < count; i++)
            {
                int32_t raw = (int32_t)tia_buffer[i] << 8;
                lp = ((lp * factor_a) + (raw * factor_b)) >> 16;
                audioBuffer[i].left = (int16_t)lp;
                audioBuffer[i].right = (int16_t)lp;
            }
        }
        low_pass_prev = lp;
    }
    else if (cartridge_pokey_address)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            // TIA (0..120) + POKEY (0..248) <= 368; *88 keeps peak <= 32384 without wrapping
            int16_t sample = (int16_t)(((int32_t)tia_buffer[i] + (int32_t)pokey_buffer[i]) * 88);
            audioBuffer[i].left = sample;
            audioBuffer[i].right = sample;
        }
    }
    else
    {
        for (uint32_t i = 0; i < count; i++)
        {
            int16_t sample = (int16_t)(tia_buffer[i] << 8);
            audioBuffer[i].left = sample;
            audioBuffer[i].right = sample;
        }
    }

    if (cartridge_bupchip)
        resample_bupchip(bupchip_buffer, audioBuffer, count);
}

static void update_input(uint32_t joystick)
{
    keyboard_data[0]  = (joystick & RG_KEY_RIGHT)  ? 1 : 0;
    keyboard_data[1]  = (joystick & RG_KEY_LEFT)   ? 1 : 0;
    keyboard_data[2]  = (joystick & RG_KEY_DOWN)   ? 1 : 0;
    keyboard_data[3]  = (joystick & RG_KEY_UP)     ? 1 : 0;
    keyboard_data[4]  = (joystick & RG_KEY_B)      ? 1 : 0;
    keyboard_data[5]  = (joystick & RG_KEY_A)      ? 1 : 0;

    // Short press START = Console Pause, Long press START (>= 600ms) = Console Reset
    uint8_t console_reset = 0;
    uint8_t console_pause = 0;
    if (joystick & RG_KEY_START)
    {
        if (!start_held)
        {
            start_held = true;
            start_long_fired = false;
            start_press_time = rg_system_timer();
        }
        else if ((rg_system_timer() - start_press_time) >= 600000)
        {
            start_long_fired = true;
            console_reset = 1;
        }
    }
    else if (start_held)
    {
        if (!start_long_fired)
            pause_pulse_frames = 6;
        start_held = false;
        start_long_fired = false;
    }

    if (pause_pulse_frames > 0)
    {
        console_pause = 1;
        pause_pulse_frames--;
    }

    keyboard_data[12] = console_reset;
    keyboard_data[13] = (joystick & RG_KEY_SELECT) ? 1 : 0; // Console Select
    keyboard_data[14] = console_pause;
    keyboard_data[15] = difficulty;
    keyboard_data[16] = 0; // Right difficulty fixed at Advanced (A) — fixes Tower Toppler
}

// --- Retro-Go Handlers ---

static bool save_state_handler(const char *filename)
{
    char *data = rg_alloc(FAST_SAVE_STATE_SIZE, MEM_SLOW | MEM_NOPANIC);
    if (!data)
        return false;

    bool ret = false;
    if (prosystem_Save(data, true))
        ret = rg_storage_write_file(filename, data, FAST_SAVE_STATE_SIZE, RG_FILE_ATOMIC_WRITE);

    free(data);
    return ret;
}

static bool load_state_handler(const char *filename)
{
    size_t size = 0;
    void *data = NULL;
    if (!rg_storage_read_file(filename, &data, &size, 0))
        return false;

    bool ret = false;
    if (size == FAST_SAVE_STATE_SIZE)
        ret = prosystem_Load((const char *)data, true);
    else if (size == SAVE_STATE_SIZE)
        ret = prosystem_Load((const char *)data, false);

    if (ret)
        low_pass_prev = 0;

    free(data);
    return ret;
}

static bool reset_handler(bool hard)
{
    (void)hard;
    prosystem_Reset();
    build_palette();
    return true;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    rg_surface_t *src = lastCompleteUpdate ? lastCompleteUpdate : currentUpdate;
    return rg_surface_save_image_file(src, filename, width, height);
}

static rg_gui_event_t difficulty_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        difficulty ^= 1;
        rg_settings_set_number(NS_APP, SETTING_DIFFICULTY, difficulty);
    }
    strcpy(option->value, difficulty ? "Beginner (B)" : "Advanced (A)");
    return RG_DIALOG_VOID;
}

static rg_gui_event_t low_pass_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        low_pass_filter ^= 1;
        low_pass_prev = 0;
        rg_settings_set_number(NS_APP, SETTING_LOW_PASS, low_pass_filter);
    }
    strcpy(option->value, low_pass_filter ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *options)
{
    *options++ = (rg_gui_option_t){0, "Difficulty", "-", RG_DIALOG_FLAG_NORMAL, &difficulty_cb};
    *options++ = (rg_gui_option_t){0, "Audio LPF",  "-", RG_DIALOG_FLAG_NORMAL, &low_pass_cb};
    *options++ = (rg_gui_option_t)RG_DIALOG_END;
}

static void event_handler(int event, void *arg)
{
    (void)arg;
    if (event == RG_EVENT_REDRAW)
    {
        rg_surface_t *src = lastCompleteUpdate ? lastCompleteUpdate : currentUpdate;
        if (src)
            rg_display_submit(src, 0);
    }
    else if (event == RG_EVENT_SHUTDOWN)
    {
        rg_audio_set_mute(true);
        prosystem_Close(rom_persistent);
        bios_Release();
        for (int i = 0; i < bank_cache_count; i++)
        {
            free(bank_cache_slots[i]);
            bank_cache_slots[i] = NULL;
        }
        bank_cache_count = 0;
        free(rom_data);
        rom_data = NULL;
#ifdef ESP_PLATFORM
        free(memory_ram);
        memory_ram = NULL;
#endif
        free(memory_souper_ram);
        memory_souper_ram = NULL;
    }
}

static void init_core_memory(void)
{
    if (!audioBuffer)
        audioBuffer = rg_alloc(TIA_BUFFER_SIZE * sizeof(rg_audio_frame_t), MEM_FAST);
#ifdef ESP_PLATFORM
    if (!memory_ram)
        memory_ram = rg_alloc(MEMORY_SIZE, MEM_FAST);
#endif
    memory_souper_ram = rg_alloc(MEMORY_SOUPER_EXRAM_SIZE, MEM_SLOW);
}

static void load_optional_bios(void)
{
    char bios_path[RG_PATH_MAX];
    const char *bios_name = (cartridge_region == REGION_PAL) ? "7800 BIOS (E).rom" : "7800 BIOS (U).rom";
    snprintf(bios_path, sizeof(bios_path), "%s/%s", RG_BASE_PATH_BIOS, bios_name);
    if (bios_Load(bios_path))
    {
        bios_enabled = true;
        RG_LOGI("Loaded BIOS: %s", bios_path);
    }
}

void app_main(void)
{
    app = rg_system_init(&(const rg_config_t){
        .sampleRate = AUDIO_RATE_NTSC,
        .frameRate = 60,
        .storageRequired = true,
        .romRequired = true,
        .handlers = {
            .loadState = load_state_handler,
            .saveState = save_state_handler,
            .reset = reset_handler,
            .screenshot = screenshot_handler,
            .event = event_handler,
            .options = options_handler,
        },
    });

    if (!rg_settings_exists(NS_APP, "DispScaling"))
        rg_display_set_scaling(RG_DISPLAY_SCALING_FULL);

    difficulty      = (int)rg_settings_get_number(NS_APP, SETTING_DIFFICULTY, 1);
    low_pass_filter = (int)rg_settings_get_number(NS_APP, SETTING_LOW_PASS, 0);

    init_core_memory();

    size_t rom_size = 0;
    if (rg_extension_match(app->romPath, "zip"))
    {
        if (!rg_storage_unzip_file(app->romPath, NULL, &rom_data, &rom_size, 0))
            RG_PANIC("Failed to unzip ROM");
    }
    else
    {
        if (!rg_storage_read_file(app->romPath, &rom_data, &rom_size, 0))
            RG_PANIC("Failed to read ROM");
    }

    // Keep ROM data in PSRAM so internal RAM stays available for hot video buffers.
    void *psram_rom = rg_alloc(rom_size, MEM_SLOW | MEM_NOPANIC);
    if (psram_rom)
    {
        memcpy(psram_rom, rom_data, rom_size);
        free(rom_data);
        rom_data = psram_rom;
    }

    bool loaded = false;
    if (rom_size >= 10 && memcmp(rom_data, "ProSystem", 9) == 0)
    {
        const char *last_slash = strrchr(app->romPath, '/');
        size_t dir_len = last_slash ? (size_t)(last_slash - app->romPath) : strlen(app->romPath);
        char *working_dir = malloc(dir_len + 1);
        if (working_dir)
        {
            memcpy(working_dir, app->romPath, dir_len);
            working_dir[dir_len] = '\0';
            loaded = cartridge_LoadFromCDF((const char *)rom_data, rom_size, working_dir);
            free(working_dir);
        }
    }
    else
    {
        loaded = cartridge_Load(true, (const uint8_t *)rom_data, (uint32_t)rom_size);
        rom_persistent = loaded;
    }

    if (!loaded)
        RG_PANIC("Failed to load Atari 7800 ROM");

    database_Load(cartridge_digest);
    load_optional_bios();

    // First reset initializes region_Reset() -> prosystem_frequency, scanlines,
    // maria_visibleArea, tia_size, and palette_data.
    maria_surface = NULL;
    maria_surface_size = 0;
    prosystem_Reset();

    const int video_width  = (int)Rect_GetLength(&maria_visibleArea);
    const int video_height = (int)((maria_visibleArea.bottom - maria_visibleArea.top) + 1);
    const int sample_rate  = (prosystem_frequency * prosystem_scanlines) << 1;

    RG_LOGI("Atari 7800: %s %dx%d @ %u Hz, audio %d Hz, pokey=0x%04x, type=%u",
            cartridge_region == REGION_PAL ? "PAL" : "NTSC",
            video_width, video_height, prosystem_frequency,
            sample_rate, cartridge_pokey_address, cartridge_type);

    rg_system_set_tick_rate(prosystem_frequency);
    if (sample_rate != AUDIO_RATE_NTSC)
        rg_audio_set_sample_rate(sample_rate);
    app->frameskip = 0;

    // Allocate permanent 16 KB bank-cache slots BEFORE video surfaces so freeing
    // and reallocating surfaces on 160<->320 mode switches never fragments DRAM.
    if (cartridge_type != CARTRIDGE_TYPE_NORMAL)
    {
        for (int i = 0; i < 2; i++)
        {
            uint8_t *slot = rg_alloc(16384, MEM_FAST | MEM_NOPANIC);
            if (!slot || PTR_IN_SPIRAM(slot))
            {
                free(slot);
                break;
            }
            bank_cache_slots[bank_cache_count++] = slot;
        }
        if (bank_cache_count > 0)
            cartridge_SetBankCache(bank_cache_slots, bank_cache_count);
    }

    // Use 160px native width when display scaling is FULL so both surfaces fit
    // in internal RAM; automatically upgrades to 320px if a game uses 320 mode
    // or if the user selects non-FULL scaling.
    int initial_width = (rg_display_get_scaling() == RG_DISPLAY_SCALING_FULL) ? 160 : video_width;
    init_video_surfaces(initial_width, video_height);

    if (app->bootFlags & RG_BOOT_RESUME)
        rg_emu_load_state(app->saveSlot);

    RG_LOGI("Starting emulation...");

    uint32_t skipFrames = 0;
    uint32_t non320_frames = 0;

    while (true)
    {
        uint32_t joystick = rg_input_read_gamepad();
        if (joystick & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            start_held = false;
            start_long_fired = false;
            pause_pulse_frames = 0;
            if (joystick & RG_KEY_MENU)
                rg_gui_game_menu();
            else
                rg_gui_options_menu();
            continue;
        }

        const int64_t startTime = rg_system_timer();
        const bool drawFrame = (skipFrames == 0);

        if (__builtin_expect(maria_surface_stride == 160 &&
            (maria_frame_rmode320 || rg_display_get_scaling() != RG_DISPLAY_SCALING_FULL), 0))
        {
            RG_LOGI("Switching video surface to %dx%d (rmode=%u)", video_width, video_height, maria_frame_rmode320);
            init_video_surfaces(video_width, video_height);
            non320_frames = 0;
        }
        else if (__builtin_expect(maria_surface_stride == 320 &&
                 non320_frames >= 120 && rg_display_get_scaling() == RG_DISPLAY_SCALING_FULL, 0))
        {
            RG_LOGI("Switching video surface to 160x%d", video_height);
            init_video_surfaces(160, video_height);
            non320_frames = 0;
        }

        update_input(joystick);
        maria_render_enabled = drawFrame;
        maria_surface = (uint8_t *)currentUpdate->data;
        if (drawFrame)
            maria_frame_rmode320 = 0;

        prosystem_ExecuteFrame(keyboard_data);

        if (drawFrame)
        {
            if (maria_frame_rmode320)
                non320_frames = 0;
            else if (maria_surface_stride == 320)
                non320_frames++;
        }

        mix_audio();

        if (drawFrame)
        {
            rg_display_submit(currentUpdate, 0);
            lastCompleteUpdate = currentUpdate;
            currentUpdate = updates[currentUpdate == updates[0]];
        }

        const uint32_t busy_us = (uint32_t)(rg_system_timer() - startTime);

        rg_system_tick(busy_us);

        if (skipFrames == 0)
        {
            if (app->frameskip > 0)
                skipFrames = app->frameskip;
            else if (busy_us > (app->frameTime + 1000))
                skipFrames = 1;
        }
        else
        {
            skipFrames--;
        }

        // Blocking audio submission paces the loop to real time.
        rg_audio_submit(audioBuffer, tia_size);
    }
}
