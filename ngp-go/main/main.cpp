#include <rg_system.h>
#include <inttypes.h>
#include <string.h>
#include <malloc.h>

#include "../components/race/race-memory.h"
#include "../components/race/types.h"
#include "../components/race/tlcs900h.h"
#include "../components/race/input.h"
#include "../components/race/flash.h"
#include "../components/race/neopopsound.h"
#include "../components/race/graphics.h"
#include "../components/race/state.h"

// Constants
#define AUDIO_SAMPLE_RATE 22050
#define AUDIO_BUFFER_CAPACITY ((AUDIO_SAMPLE_RATE + 59) / 60)
#define NGP_WIDTH  160
#define NGP_HEIGHT 152
#define NGP_STATE_MAGIC 0x5350474EU /* "NGPS" in little endian */
#define NGP_STATE_VERSION 2

// Globals for Retro-Go
static rg_app_t *app;
static rg_surface_t *updates[2];
static uint32_t surface_pal_ver[2];
static rg_surface_t *last_complete_surface;
static int current_update;
static rg_audio_sample_t *audio_buffer;
static char *battery_path;
static bool emu_active;
static size_t rom_size;
static int opt_auto_frameskip = 0;
static int opt_language = 1;
static int opt_dark_filter = 0;

static const char *SETTING_AUTO_FRAMESKIP = "AutoFrameskip";
static const char *SETTING_LANGUAGE = "Language";
static const char *SETTING_DARK_FILTER = "DarkFilter";

// Task Synchronization
static rg_task_t *audio_task_handle;
static volatile bool audio_task_running;
static volatile bool audio_task_busy;
static volatile bool audio_paused;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t payload_size;
    uint32_t rom_size;
    uint32_t payload_checksum;
    uint8_t rom_signature[0x40];
} ngp_state_header_t;

static void map_vdp_tables(void);

static rg_surface_t *get_complete_surface(void) {
    return last_complete_surface ? last_complete_surface : updates[current_update];
}

static uint32_t state_checksum(const void *data, size_t size) {
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t hash = 2166136261U;
    while (size--)
        hash = (hash ^ *bytes++) * 16777619U;
    return hash;
}

// RACE Core Global Variables
extern "C" {
    EMUINFO m_emuInfo;
    int tipo_consola = 1; 
    int m_bIsActive = 1;
    int gfx_hacks = 0;
    volatile unsigned g_frame_ready = 0;
    bool s_interlace_parity = false;

    unsigned char *sprite_table = NULL;
    unsigned char *pattern_table = NULL;
    unsigned short *patterns = NULL;
    unsigned short *tile_table_front = NULL;
    unsigned short *tile_table_back = NULL;
    unsigned short *palette_table = NULL;
    unsigned char *bw_palette_table = NULL;
    unsigned char *sprite_palette_numbers = NULL;
    unsigned char *scanlineY = NULL;
    unsigned char *frame0Pri = NULL;
    unsigned char *frame1Pri = NULL;
    unsigned char *wndTopLeftX = NULL;
    unsigned char *wndTopLeftY = NULL;
    unsigned char *wndSizeX = NULL;
    unsigned char *wndSizeY = NULL;
    unsigned char *scrollSpriteX = NULL;
    unsigned char *scrollSpriteY = NULL;
    unsigned char *scrollFrontX = NULL;
    unsigned char *scrollFrontY = NULL;
    unsigned char *scrollBackX = NULL;
    unsigned char *scrollBackY = NULL;
    unsigned char *bgSelect = NULL;
    unsigned short *bgTable = NULL;
    unsigned char *oowSelect = NULL;
    unsigned short *oowTable = NULL;
    unsigned char *color_switch = NULL;
    unsigned char *rasterY = NULL;
    unsigned char *drawBuffer = NULL;

    extern unsigned char *my_pc;
    extern int finscan;
    void audio_dac_init(void);
    int Cz80_allocate_flag_tables(void);
    void flashStartup(void);
    void tlcs_init(void);
    void tlcs_reinit(void);
    void Z80_Init(void);
    void Z80_Reset(void);
    int sound_allocate_state(void);
    void cz80_bind_memory(void);
}

// Background Audio Task
static void IRAM_ATTR audio_task(void *arg) {
    (void)arg;
    rg_task_msg_t msg;
    static uint16_t psg_buf[AUDIO_BUFFER_CAPACITY];
    static uint16_t dac_buf[AUDIO_BUFFER_CAPACITY];

    audio_task_running = true;
    while (rg_task_receive(&msg, -1)) {
        if (msg.type == RG_TASK_MSG_STOP)
            break;

        audio_task_busy = true;
        if (!audio_paused) {
            const size_t sample_count = msg.dataInt;
            sound_update(psg_buf, sample_count * sizeof(uint16_t));
            dac_update(dac_buf, sample_count * sizeof(uint16_t));

            for (size_t i = 0; i < sample_count; i++) {
                int32_t sample = (int16_t)psg_buf[i] + (int16_t)dac_buf[i];
                if (sample > 32767) sample = 32767;
                if (sample < -32768) sample = -32768;
                audio_buffer[i].left = audio_buffer[i].right = (int16_t)sample;
            }
            rg_audio_submit(audio_buffer, sample_count);
        }
        audio_task_busy = false;
    }
    audio_task_busy = false;
    audio_task_running = false;
}

static void pause_audio_task(bool pause) {
    audio_paused = pause;
    if (pause && audio_task_handle) {
        while (audio_task_busy || rg_task_messages_waiting(audio_task_handle) != 0)
            rg_task_delay(1);
        sound_flush_writes();
    }
}

static void stop_audio_task(void) {
    if (!audio_task_handle)
        return;

    pause_audio_task(true);
    rg_task_msg_t stop_msg = {};
    stop_msg.type = RG_TASK_MSG_STOP;
    rg_task_send(audio_task_handle, &stop_msg, -1);
    while (audio_task_running)
        rg_task_delay(1);
    audio_task_handle = NULL;
}

// Utils
static void set_defaults_after_boot(void) {
    switch (tlcsMemReadW(0x00200020)) {
        case 0x0059:
        case 0x0061:
            tlcsMemWriteB(0x0020001F, 0xFF);
            break;
    }
    tlcsMemWriteB(0x00006F91, tlcsMemReadB(0x00200023));
    tlcsMemWriteB(0x00006F87, opt_language ? 0x01 : 0x00);
    tlcsMemWriteB(0x00006F84, 0x40);
    tlcsMemWriteB(0x00006F85, 0x00);
    tlcsMemWriteB(0x00006F86, 0x00);
    tlcsMemWriteB(0x00004000, 0xC0);
    if (frame0Pri) *frame0Pri |= 0x80 | 0x40;
    /* Leave bgSelect (0x8118) at power-on default (0x07, disabled) so B&W NGP
     * games default to white background until they explicitly enable BG color. */

    // ROM specific scanline timing hack from master branch
    finscan = 198;
    if (mainrom[0x000020] == 0x65 || mainrom[0x000020] == 0x93) finscan = 199;
}

static void load_battery() {
    size_t size = 0;
    void *data = NULL;
    if (rg_storage_read_file(battery_path, &data, &size, 0)) {
        if (data && size > 0)
            flashApplySaveData(data, size);
        free(data);
        return;
    }

    /* Migrate SRAM written by early ngp-go builds, which used
     * Saves/<rom-basename>.sav instead of Retro-Go's per-ROM SRAM path. */
    const char *basename = strrchr(app->romPath, '/');
    basename = basename ? basename + 1 : app->romPath;
    char legacy_path[RG_PATH_MAX + 1];
    const int prefix_len = snprintf(legacy_path, sizeof(legacy_path),
        "%s/%s", RG_BASE_PATH_SAVES, basename);
    if (prefix_len <= 0 || (size_t)prefix_len >= sizeof(legacy_path))
        return;
    char *extension = strrchr(legacy_path, '.');
    char *suffix = extension ? extension : legacy_path + prefix_len;
    if ((size_t)(suffix - legacy_path) + sizeof(".sav") > sizeof(legacy_path))
        return;
    strcpy(suffix, ".sav");

    data = NULL;
    size = 0;
    if (rg_storage_read_file(legacy_path, &data, &size, 0)) {
        if (data && size > 0) {
            flashApplySaveData(data, size);
            size_t out_size = 0;
            void *out_buf = flashBuildSaveData(&out_size);
            if (out_buf && out_size > 0) {
                const bool migrated = rg_storage_write_file(
                    battery_path, out_buf, out_size, RG_FILE_ATOMIC_WRITE);
                if (migrated)
                    RG_LOGI("Migrated legacy SRAM to '%s'", battery_path);
                needToWriteFile = migrated ? 0 : 1;
                free(out_buf);
            }
        }
        free(data);
    }
}

static void save_battery() {
    if (ngpSaveBufActive && needToWriteFile) {
        size_t out_size = 0;
        void *out_buf = flashBuildSaveData(&out_size);
        if (out_buf && out_size > 0) {
            if (rg_storage_write_file(battery_path, out_buf, out_size, RG_FILE_ATOMIC_WRITE)) {
                needToWriteFile = 0;
                ngpSaveBufDirty = 0;
            }
            free(out_buf);
        }
    }
}

// Retro-Go Handlers
static bool load_state_handler(const char *filename) {
    size_t size = 0;
    void *data = NULL;
    const size_t payload_size = (size_t)state_get_size();
    const size_t expected_size = sizeof(ngp_state_header_t) + payload_size;

    if (!rg_storage_read_file(filename, &data, &size, 0))
        return false;

    bool success = false;
    if (data && size == expected_size) {
        const ngp_state_header_t *header = (const ngp_state_header_t *)data;
        if (header->magic == NGP_STATE_MAGIC &&
            header->version == NGP_STATE_VERSION &&
            header->header_size == sizeof(*header) &&
            header->payload_size == payload_size &&
            header->rom_size == (uint32_t)rom_size &&
            memcmp(header->rom_signature, mainrom, sizeof(header->rom_signature)) == 0) {
            void *payload = (uint8_t *)data + sizeof(*header);
            success = header->payload_checksum == state_checksum(payload, payload_size) &&
                state_restore_mem(payload) != 0;
            if (success) {
                my_pc = (unsigned char *)get_address(gen_regsPC);
                audio_dac_init();
                ngp_palette_dirty = 1;
                g_frame_ready = 0;
                s_interlace_parity = false;
            }
            success = success && my_pc != NULL;
        }
    }

    if (!success)
        RG_LOGE("Invalid, incompatible, or wrong-ROM NGP save state");
    free(data);
    return success;
}

static bool save_state_handler(const char *filename) {
    const size_t payload_size = (size_t)state_get_size();
    const size_t size = sizeof(ngp_state_header_t) + payload_size;
    ngp_state_header_t *header = (ngp_state_header_t *)rg_alloc(size, MEM_SLOW);
    if (!header)
        return false;

    memset(header, 0, sizeof(*header));
    header->magic = NGP_STATE_MAGIC;
    header->version = NGP_STATE_VERSION;
    header->header_size = (uint16_t)sizeof(*header);
    header->payload_size = (uint32_t)payload_size;
    header->rom_size = (uint32_t)rom_size;
    memcpy(header->rom_signature, mainrom, sizeof(header->rom_signature));

    void *payload = (uint8_t *)header + sizeof(*header);
    bool success = state_store_mem(payload) != 0;
    if (success) {
        header->payload_checksum = state_checksum(payload, payload_size);
        success = rg_storage_write_file(filename, header, size, RG_FILE_ATOMIC_WRITE);
    }
    free(header);
    return success;
}

static bool reset_handler(bool hard) {
    (void)hard;
    ngp_mem_init();
    map_vdp_tables();
    tlcs_init();
    Z80_Reset();
    sound_init(AUDIO_SAMPLE_RATE);
    audio_dac_init();
    g_frame_ready = 0;
    s_interlace_parity = false;
    ngpInputState = 0;
    my_pc = (unsigned char *)get_address(gen_regsPC);
    set_defaults_after_boot();
    return my_pc != NULL && graphics_init();
}

static bool screenshot_handler(const char *filename, int width, int height) {
    rg_surface_t *surface = get_complete_surface();
    return surface && rg_surface_save_image_file(surface, filename, width, height);
}

static void event_handler(int event, void *arg) {
    (void)arg;
    if (event == RG_EVENT_SHUTDOWN) {
        save_battery();
        emu_active = false;
        graphics_stop_task();
        stop_audio_task();
    } else if (event == RG_EVENT_REDRAW) {
        rg_surface_t *surface = get_complete_surface();
        if (surface)
            rg_display_submit(surface, 0);
    }
}

static rg_gui_event_t auto_frameskip_cb(rg_gui_option_t *option, rg_gui_event_t event) {
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT) {
        opt_auto_frameskip = !opt_auto_frameskip;
        rg_settings_set_number(NS_APP, SETTING_AUTO_FRAMESKIP, opt_auto_frameskip);
        app->frameskip = opt_auto_frameskip ? 0 : -1;
    }
    strcpy(option->value, opt_auto_frameskip ? _("Auto") : _("Off"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t language_cb(rg_gui_option_t *option, rg_gui_event_t event) {
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT) {
        opt_language = !opt_language;
        rg_settings_set_number(NS_APP, SETTING_LANGUAGE, opt_language);
        tlcsMemWriteB(0x00006F87, opt_language ? 0x01 : 0x00);
    }
    strcpy(option->value, opt_language ? _("English") : _("Japanese"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t dark_filter_cb(rg_gui_option_t *option, rg_gui_event_t event) {
    if (event == RG_DIALOG_PREV) opt_dark_filter = (opt_dark_filter > 0) ? opt_dark_filter - 10 : 50;
    if (event == RG_DIALOG_NEXT) opt_dark_filter = (opt_dark_filter < 50) ? opt_dark_filter + 10 : 0;
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT) {
        rg_settings_set_number(NS_APP, SETTING_DARK_FILTER, opt_dark_filter);
        graphicsSetDarkFilterLevel((unsigned)opt_dark_filter);
    }
    if (opt_dark_filter == 0)
        strcpy(option->value, _("Off"));
    else
        snprintf(option->value, 16, "%d%%", opt_dark_filter);
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest) {
    *dest++ = (rg_gui_option_t){0, _("Frameskip"),   (char *)"-", RG_DIALOG_FLAG_NORMAL, &auto_frameskip_cb};
    *dest++ = (rg_gui_option_t){0, _("Language"),    (char *)"-", RG_DIALOG_FLAG_NORMAL, &language_cb};
    *dest++ = (rg_gui_option_t){0, _("Dark filter"), (char *)"-", RG_DIALOG_FLAG_NORMAL, &dark_filter_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

static bool update_input() {
    static bool menu_key_held;
    static uint32_t suppressed_keys;
    uint32_t gamepad = rg_input_read_gamepad();
    uint32_t state = 0;
    const uint32_t menu_keys = RG_KEY_MENU | RG_KEY_OPTION;

    if (!(gamepad & menu_keys))
        menu_key_held = false;

    if (!menu_key_held && (gamepad & menu_keys)) {
        ngpInputState = 0;
        menu_key_held = true;
        save_battery();
        pause_audio_task(true);
        if (gamepad & RG_KEY_MENU) rg_gui_game_menu();
        else rg_gui_options_menu();
        pause_audio_task(false);
        suppressed_keys = rg_input_read_gamepad();
        return true;
    }

    suppressed_keys &= gamepad;
    gamepad &= ~suppressed_keys;

    if (gamepad & RG_KEY_UP)    state |= (1u << 0);
    if (gamepad & RG_KEY_DOWN)  state |= (1u << 1);
    if (gamepad & RG_KEY_LEFT)  state |= (1u << 2);
    if (gamepad & RG_KEY_RIGHT) state |= (1u << 3);
    if (gamepad & RG_KEY_A)     state |= (1u << 4);
    if (gamepad & RG_KEY_B)     state |= (1u << 5);
    if (gamepad & (RG_KEY_START | RG_KEY_SELECT)) state |= (1u << 6);

    ngpInputState = state;
    return false;
}

static void map_vdp_tables() {
    sprite_table           = (unsigned char*)  get_address(0x00008800);
    pattern_table          = (unsigned char*)  get_address(0x0000A000);
    patterns               = (unsigned short*) pattern_table;
    tile_table_front       = (unsigned short*) get_address(0x00009000);
    tile_table_back        = (unsigned short*) get_address(0x00009800);
    palette_table          = (unsigned short*) get_address(0x00008200);
    bw_palette_table       = (unsigned char*)  get_address(0x00008100);
    sprite_palette_numbers = (unsigned char*)  get_address(0x00008C00);
    scanlineY              = (unsigned char*)  get_address(0x00008009);
    frame0Pri              = (unsigned char*)  get_address(0x00008000);
    frame1Pri              = (unsigned char*)  get_address(0x00008030);
    wndTopLeftX            = (unsigned char*)  get_address(0x00008002);
    wndTopLeftY            = (unsigned char*)  get_address(0x00008003);
    wndSizeX               = (unsigned char*)  get_address(0x00008004);
    wndSizeY               = (unsigned char*)  get_address(0x00008005);
    scrollSpriteX          = (unsigned char*)  get_address(0x00008020);
    scrollSpriteY          = (unsigned char*)  get_address(0x00008021);
    scrollFrontX           = (unsigned char*)  get_address(0x00008032);
    scrollFrontY           = (unsigned char*)  get_address(0x00008033);
    scrollBackX            = (unsigned char*)  get_address(0x00008034);
    scrollBackY            = (unsigned char*)  get_address(0x00008035);
    bgSelect               = (unsigned char*)  get_address(0x00008118);
    bgTable                = (unsigned short*) get_address(0x000083E0);
    oowSelect              = (unsigned char*)  get_address(0x00008012);
    oowTable               = (unsigned short*) get_address(0x000083F0);
    color_switch           = (unsigned char*)  get_address(0x00006F91);
    static unsigned char s_dummy_scan = 0;
    if (!scanlineY) scanlineY = &s_dummy_scan;
    rasterY = scanlineY;
}

extern "C" void app_main() {
    rg_config_t config;
    memset(&config, 0, sizeof(config));
    config.sampleRate = AUDIO_SAMPLE_RATE;
    config.frameRate = 60;
    config.storageRequired = true;
    config.romRequired = true;
    config.handlers.loadState = load_state_handler;
    config.handlers.saveState = save_state_handler;
    config.handlers.reset = reset_handler;
    config.handlers.screenshot = screenshot_handler;
    config.handlers.event = event_handler;
    config.handlers.options = options_handler;

    app = rg_system_init(&config);
    rg_system_set_tick_rate(60);

    opt_auto_frameskip = (int)rg_settings_get_number(NS_APP, SETTING_AUTO_FRAMESKIP, 0);
    opt_language = (int)rg_settings_get_number(NS_APP, SETTING_LANGUAGE, 1);
    opt_dark_filter = (int)rg_settings_get_number(NS_APP, SETTING_DARK_FILTER, 0);
    if (opt_dark_filter < 0 || opt_dark_filter > 50)
        opt_dark_filter = 0;

    battery_path = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);
    if (!rg_storage_mkdir(rg_dirname(battery_path)))
        RG_LOGE("Unable to create SRAM directory");

    void *rom_data = NULL;
    if (rg_extension_match(app->romPath, "zip")) {
        if (!rg_storage_unzip_file(app->romPath, NULL, &rom_data, &rom_size, RG_FILE_ALIGN_16KB))
            rg_system_panic("ROM", "Failed to unzip ROM");
    } else {
        if (!rg_storage_read_file(app->romPath, &rom_data, &rom_size, RG_FILE_ALIGN_16KB))
            rg_system_panic("ROM", "Failed to load ROM");
    }

    if (!ngp_mem_alloc_init(64 * 1024, 0x10000))
        rg_system_panic("MEM", "Failed to allocate NGP memory");
    if (!rom_data || rom_size < 0x40 || !ngp_mem_set_rom(rom_data, rom_size))
        rg_system_panic("ROM", "Invalid NGP ROM image");
    setFlashSize(rom_size);
    if (!ngpSaveBufActive)
        rg_system_panic("SRAM", "Failed to allocate cartridge save memory");
    
    m_emuInfo.machine = (rom_size > 0x23 && mainrom[0x23] == 0x00) ? NGP : NGPC;
    m_emuInfo.romSize = (int)rom_size;
    tipo_consola = m_emuInfo.machine;

    cz80_bind_memory();
    if (!Cz80_allocate_flag_tables())
        rg_system_panic("Z80", "Failed to allocate flag tables");
    ngp_mem_init();
    map_vdp_tables();

    tlcs_init();
    Z80_Init();
    Z80_Reset();
    my_pc = (unsigned char *)get_address(gen_regsPC);
    if (!my_pc)
        rg_system_panic("NGP CPU", "ROM contains an invalid boot address");

    RG_LOGI("NGP boot: ROM=%u bytes, entry=0x%06x", (unsigned)rom_size,
            (unsigned)gen_regsPC);

    set_defaults_after_boot();

    for (int i = 0; i < 2; ++i) {
        /* 8-bit indexed surfaces (24.3 KB + 512 B palette) fit both
         * framebuffers and independent palettes in internal DRAM, avoiding
         * PSRAM contention for both Core 1 rendering and display scaling. */
        updates[i] = rg_surface_create(NGP_WIDTH, NGP_HEIGHT, RG_PIXEL_PAL565_BE, MEM_FAST);
        if (!updates[i])
            rg_system_panic("VIDEO", "Failed to allocate framebuffers");
        surface_pal_ver[i] = 0;
    }
    current_update = 0;
    drawBuffer = (unsigned char *)updates[current_update]->data;

    if (!graphics_init())
        rg_system_panic("VIDEO", "Failed to initialize RACE graphics");
    if (opt_dark_filter > 0)
        graphicsSetDarkFilterLevel((unsigned)opt_dark_filter);
    graphics_start_task();

    load_battery();
    sound_init(AUDIO_SAMPLE_RATE);
    audio_dac_init();
    if (!sound_allocate_state())
        rg_system_panic("AUDIO", "Failed to allocate RACE sound state");

    if (app->bootFlags & RG_BOOT_RESUME)
        rg_emu_load_state(app->saveSlot);

    audio_buffer = (rg_audio_sample_t *)rg_alloc(
        AUDIO_BUFFER_CAPACITY * sizeof(rg_audio_sample_t), MEM_FAST);
    if (!audio_buffer)
        rg_system_panic("AUDIO", "Failed to allocate audio buffer");

    emu_active = true;
    audio_task_handle = rg_task_create(
        "ngp_sound", audio_task, NULL, 2048, 2, RG_TASK_PRIORITY_2, 1);
    if (!audio_task_handle)
        rg_system_panic("AUDIO", "Failed to start audio task");
    while (!audio_task_running)
        rg_task_delay(1);

    int64_t last_battery_save = rg_system_timer();
    uint32_t audio_sample_remainder = 0;
    int skip_frames = 0;
    app->frameskip = opt_auto_frameskip ? 0 : -1;
    
    while (emu_active) {
        const int64_t startTime = rg_system_timer();
        bool display_late = false;
        int64_t audio_wait_us = 0;
        const bool draw_frame = skip_frames == 0;

        if (update_input())
            continue;

        tlcs_execute(0, draw_frame);

        audio_sample_remainder += AUDIO_SAMPLE_RATE;
        const uint32_t audio_samples = audio_sample_remainder / 60;
        audio_sample_remainder %= 60;
        rg_task_msg_t audio_msg = {};
        audio_msg.dataInt = audio_samples;
        /* The audio sink is Retro-Go's real-time clock. A non-blocking send
         * lets faster targets run the emulation far above 60 Hz and merely
         * discard the excess audio. Once the two-frame queue is full, wait
         * for the sound task instead. */
        const int64_t audio_wait_start = rg_system_timer();
        rg_task_send(audio_task_handle, &audio_msg, -1);
        audio_wait_us = rg_system_timer() - audio_wait_start;

        if (draw_frame) {
            graphics_sync_frame();
            graphics_sync_surface_palette(updates[current_update]->palette, &surface_pal_ver[current_update]);
            display_late = rg_display_is_busy();
            rg_display_submit(updates[current_update], 0);
            last_complete_surface = updates[current_update];

            current_update ^= 1;
            drawBuffer = (unsigned char *)updates[current_update]->data;
        }

        int64_t frameEndTime = rg_system_timer();
        /* Pacing wait is idle time, not emulator workload. */
        rg_system_tick((int)(frameEndTime - startTime - audio_wait_us));

        if (skip_frames == 0) {
            if (app->frameskip >= 0) {
                const int64_t elapsed = frameEndTime - startTime - audio_wait_us;
                if (app->frameskip > 0)
                    skip_frames = app->frameskip;
                else if (elapsed > app->frameTime + 1500)
                    skip_frames = 1;
                else if (draw_frame && display_late)
                    skip_frames = 1;
            }
        } else {
            skip_frames--;
        }

        if (frameEndTime - last_battery_save > 5000000) {
            save_battery();
            last_battery_save = rg_system_timer();
        }
    }

    save_battery();
    graphics_stop_task();
    stop_audio_task();
    free(audio_buffer);
    while (rg_display_is_busy())
        rg_task_delay(1);
    rg_surface_free(updates[0]);
    rg_surface_free(updates[1]);
    free(battery_path);
    flashShutdown();
    ngp_mem_free();
    free(rom_data);
    rg_system_exit();
}
