#include <rg_system.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include <gwenesis.h>

#define USE_CORE1_TASK
#define GWENESIS_PROFILE 0

#if GWENESIS_PROFILE
#define PROFILE_WINDOW_FRAMES 120
static struct {
    uint32_t frames;
    uint32_t drawn;
    uint32_t m68k_us;
    uint32_t z80_us;
    uint32_t snd_us;
    uint32_t vdp_us;
    uint32_t sync_us;
    uint32_t disp_us;
    uint32_t audio_sub_us;
    uint32_t frame_us;
    volatile uint32_t c1_vdp_us;
    volatile uint32_t c1_snd_us;
    int64_t window_start;
} prof;
#endif

#define AUDIO_SAMPLE_RATE (53267)
#define AUDIO_BUFFER_LENGTH (AUDIO_SAMPLE_RATE / 50 + 2)

#if RG_SCREEN_PIXEL_FORMAT == 0
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_BE
#else
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_LE
#endif

extern unsigned char* VRAM;
extern int zclk;
int system_clock;
int scan_line;
int lines_per_frame = LINES_PER_FRAME_NTSC;

int16_t gwenesis_sn76489_buffer[AUDIO_BUFFER_LENGTH];
int sn76489_index;
int sn76489_clock;
int16_t gwenesis_ym2612_buffer[AUDIO_BUFFER_LENGTH];
int ym2612_index;
int ym2612_clock;

static FILE *savestate_fp = NULL;
static int savestate_errors = 0;
static char *sramFile = NULL;

static void save_sram_if_dirty(void)
{
    size_t sram_size = 0;
    unsigned char *sram_buf = gwenesis_sram_get_data(&sram_size);
    if (sramFile && sram_buf && sram_size > 0 && gwenesis_sram_is_dirty())
    {
        if (rg_storage_write_file(sramFile, sram_buf, sram_size, RG_FILE_ATOMIC_WRITE))
        {
            gwenesis_sram_clear_dirty();
            RG_LOGI("Saved SRAM (%u bytes) to '%s'\n", (unsigned)sram_size, sramFile);
        }
        else
        {
            RG_LOGW("Failed to save SRAM to '%s'\n", sramFile);
        }
    }
}

static bool yfm_enabled = true;
static bool z80_enabled = true;
static bool sn76489_enabled = true;

static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_app_t *app;

#ifdef USE_CORE1_TASK
#define AUDIO_CMD_RING_SIZE 512
#define AUDIO_CMD_RING_MASK (AUDIO_CMD_RING_SIZE - 1)
#define CORE1_SOUND_BATCH_LINES 32
#define CORE1_RENDER_BATCH_LINES 8

typedef struct {
    int32_t target;
    uint16_t addr;
    uint16_t val;
} gwenesis_audio_cmd_t;

static gwenesis_audio_cmd_t audio_cmd_ring[AUDIO_CMD_RING_SIZE];
static volatile uint32_t audio_cmd_head = 0;
static volatile uint32_t audio_cmd_tail = 0;

static rg_task_t *core1_task_handle;
static bool core1_task_rendering = true;
static bool core1_task_sound = true;
static volatile bool core1_sync_done = false;
#endif

int gwenesis_audio_queue_write(int target, unsigned int addr, unsigned int val)
{
#ifdef USE_CORE1_TASK
    if (core1_task_sound && GWENESIS_AUDIO_ACCURATE == 0)
    {
        uint32_t head = audio_cmd_head;
        uint32_t next = (head + 1) & AUDIO_CMD_RING_MASK;
        if (next == audio_cmd_tail)
        {
            rg_task_msg_t msg = {.type = 2, .dataInt = target};
            rg_task_send(core1_task_handle, &msg, -1);
            while (next == audio_cmd_tail)
                rg_task_yield();
        }
        audio_cmd_ring[head].target = target;
        audio_cmd_ring[head].addr = (uint16_t)addr;
        audio_cmd_ring[head].val = (uint16_t)(val & 0xFF);
        __sync_synchronize();
        audio_cmd_head = next;
        return 1;
    }
#endif
    return 0;
}

static const char *SETTING_YFM_EMULATION = "yfm_enable";
static const char *SETTING_Z80_EMULATION = "z80_enable";
static const char *SETTING_SN76489_EMULATION = "sn_enable";
static const char *SETTING_CORE1_RENDERING = "c1_render";
static const char *SETTING_CORE1_SOUND = "c1_sound";
static const char *SETTING_REGION = "region";
// --- MAIN

typedef struct {
    char key[28];
    uint32_t length;
} svar_t;

SaveState* saveGwenesisStateOpenForRead(const char* fileName)
{
    return (void*)1;
}

SaveState* saveGwenesisStateOpenForWrite(const char* fileName)
{
    return (void*)1;
}

int saveGwenesisStateGet(SaveState* state, const char* tagName)
{
    int value = 0;
    saveGwenesisStateGetBuffer(state, tagName, &value, sizeof(int));
    return value;
}

void saveGwenesisStateSet(SaveState* state, const char* tagName, int value)
{
    saveGwenesisStateSetBuffer(state, tagName, &value, sizeof(int));
}

void saveGwenesisStateGetBuffer(SaveState* state, const char* tagName, void* buffer, int length)
{
    size_t initial_pos = ftell(savestate_fp);
    bool from_start = false;
    svar_t var;

    // Odds are that calls to this func will be in order, so try searching from current file position.
    while (!from_start || ftell(savestate_fp) < initial_pos)
    {
        if (!fread(&var, sizeof(svar_t), 1, savestate_fp))
        {
            if (!from_start)
            {
                fseek(savestate_fp, 0, SEEK_SET);
                from_start = true;
                continue;
            }
            break;
        }
        if (strncmp(var.key, tagName, sizeof(var.key)) == 0)
        {
            fread(buffer, RG_MIN(var.length, length), 1, savestate_fp);
            RG_LOGI("Loaded key '%s'\n", tagName);
            return;
        }
        fseek(savestate_fp, var.length, SEEK_CUR);
    }
    RG_LOGW("Key %s NOT FOUND!\n", tagName);
    savestate_errors++;
}

void saveGwenesisStateSetBuffer(SaveState* state, const char* tagName, void* buffer, int length)
{
    // TO DO: seek the file to find if the key already exists. It's possible it could be written twice.
    svar_t var = {{0}, length};
    strncpy(var.key, tagName, sizeof(var.key) - 1);
    fwrite(&var, sizeof(var), 1, savestate_fp);
    fwrite(buffer, length, 1, savestate_fp);
    RG_LOGI("Saved key '%s'\n", tagName);
}

void gwenesis_io_get_buttons()
{
}


static rg_gui_event_t yfm_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        yfm_enabled = !yfm_enabled;
        rg_settings_set_number(NS_APP, SETTING_YFM_EMULATION, yfm_enabled);
        memset(gwenesis_ym2612_buffer, 0, sizeof(gwenesis_ym2612_buffer));
    }
    strcpy(option->value, yfm_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t sn76489_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        sn76489_enabled = !sn76489_enabled;
        rg_settings_set_number(NS_APP, SETTING_SN76489_EMULATION, sn76489_enabled);
        memset(gwenesis_sn76489_buffer, 0, sizeof(gwenesis_sn76489_buffer));
    }
    strcpy(option->value, sn76489_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t z80_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        z80_enabled = !z80_enabled;
        rg_settings_set_number(NS_APP, SETTING_Z80_EMULATION, z80_enabled);
    }
    strcpy(option->value, z80_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

static bool save_state_handler(const char *filename)
{
    save_sram_if_dirty();
    if ((savestate_fp = fopen(filename, "wb")))
    {
        savestate_errors = 0;
        gwenesis_save_state();
        fclose(savestate_fp);
        return savestate_errors == 0;
    }
    return false;
}

static bool load_state_handler(const char *filename)
{
#ifdef USE_CORE1_TASK
    audio_cmd_head = audio_cmd_tail = 0;
#endif
    if ((savestate_fp = fopen(filename, "rb")))
    {
        savestate_errors = 0;
        gwenesis_load_state();
        fclose(savestate_fp);
        if (savestate_errors == 0)
            return true;
    }
    reset_emulation();
    return false;
}

static bool reset_handler(bool hard)
{
#ifdef USE_CORE1_TASK
    audio_cmd_head = audio_cmd_tail = 0;
#endif
    reset_emulation();
    return true;
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        rg_display_submit(currentUpdate, 0);
    }
    else if (event == RG_EVENT_SHUTDOWN)
    {
        save_sram_if_dirty();
    }
}

static rg_gui_event_t region_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    static const char *region_names[] = {"Auto", "US", "Japan", "Europe"};
    if (event == RG_DIALOG_PREV)
    {
        gwenesis_region_override = (gwenesis_region_override + 3) & 3;
        rg_settings_set_number(NS_APP, SETTING_REGION, gwenesis_region_override);
        set_region();
    }
    else if (event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        gwenesis_region_override = (gwenesis_region_override + 1) & 3;
        rg_settings_set_number(NS_APP, SETTING_REGION, gwenesis_region_override);
        set_region();
    }
    strcpy(option->value, _(region_names[gwenesis_region_override & 3]));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t core1_rendering_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        core1_task_rendering = !core1_task_rendering;
        rg_settings_set_number(NS_APP, SETTING_CORE1_RENDERING, core1_task_rendering);
    }
    strcpy(option->value, core1_task_rendering ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t core1_sound_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        core1_task_sound = !core1_task_sound;
        rg_settings_set_number(NS_APP, SETTING_CORE1_SOUND, core1_task_sound);
    }
    strcpy(option->value, core1_task_sound ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}

static void core1_task(void *arg)
{
    rg_task_msg_t msg;
    while (rg_task_receive(&msg, -1))
    {
        switch (msg.type)
        {
            case 1: // Rendering
            {
#if GWENESIS_PROFILE
                int64_t t0 = rg_system_timer();
#endif
                int start_line = (msg.dataInt >> 16) & 0xFFFF;
                int end_line = msg.dataInt & 0xFFFF;
                for (int l = start_line; l <= end_line; l++)
                    gwenesis_vdp_render_line(l);
#if GWENESIS_PROFILE
                prof.c1_vdp_us += (uint32_t)(rg_system_timer() - t0);
#endif
                break;
            }
            case 2: // Sound
            {
#if GWENESIS_PROFILE
                int64_t t0 = rg_system_timer();
#endif
                int target = msg.dataInt;
                uint32_t tail = audio_cmd_tail;
                while (tail != audio_cmd_head)
                {
                    __sync_synchronize();
                    gwenesis_audio_cmd_t cmd = audio_cmd_ring[tail];
                    tail = (tail + 1) & AUDIO_CMD_RING_MASK;
                    audio_cmd_tail = tail;
                    if (cmd.addr == 0xFFFF)
                    {
                        gwenesis_SN76489_run(cmd.target);
                        gwenesis_SN76489_WriteDirect(cmd.val);
                    }
                    else
                    {
                        ym2612_run(cmd.target);
                        YM2612WriteDirect(cmd.addr, cmd.val);
                    }
                }
                gwenesis_SN76489_run(target);
                ym2612_run(target);
#if GWENESIS_PROFILE
                prof.c1_snd_us += (uint32_t)(rg_system_timer() - t0);
#endif
                break;
            }
            case RG_TASK_MSG_STOP:
                return;
            default: // Sync/no-op
                __sync_synchronize();
                core1_sync_done = true;
                continue;
        }
    }
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, _("Region"),        "-", RG_DIALOG_FLAG_NORMAL, &region_update_cb};
    *dest++ = (rg_gui_option_t){0, _("YM2612 audio "), "-", RG_DIALOG_FLAG_NORMAL, &yfm_update_cb};
    *dest++ = (rg_gui_option_t){0, _("SN76489 audio"), "-", RG_DIALOG_FLAG_NORMAL, &sn76489_update_cb};
    *dest++ = (rg_gui_option_t){0, _("Z80 emulation"), "-", RG_DIALOG_FLAG_NORMAL, &z80_update_cb};

    *dest++ = (rg_gui_option_t){0, _("Render on core 1"), "-", RG_DIALOG_FLAG_NORMAL, &core1_rendering_update_cb};
    *dest++ = (rg_gui_option_t){0, _("Sound on core 1"),  "-", RG_DIALOG_FLAG_NORMAL, &core1_sound_update_cb};

    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void app_main(void)
{
    const rg_config_t config = {
        .sampleRate = AUDIO_SAMPLE_RATE / 2,
        .frameRate = 60,
        .storageRequired = true,
        .romRequired = true,
        .handlers.loadState = &load_state_handler,
        .handlers.saveState = &save_state_handler,
        .handlers.reset = &reset_handler,
        .handlers.screenshot = &screenshot_handler,
        .handlers.event = &event_handler,
        .handlers.options = &options_handler,
    };
    app = rg_system_init(&config);
    app->frameskip = 0;

    gwenesis_region_override = (int)rg_settings_get_number(NS_APP, SETTING_REGION, GWENESIS_REGION_AUTO) & 3;
    yfm_enabled = rg_settings_get_number(NS_APP, SETTING_YFM_EMULATION, 1);
    sn76489_enabled = rg_settings_get_number(NS_APP, SETTING_SN76489_EMULATION, 1);
    z80_enabled = rg_settings_get_number(NS_APP, SETTING_Z80_EMULATION, 1);
#ifdef USE_CORE1_TASK
    core1_task_rendering = rg_settings_get_number(NS_APP, SETTING_CORE1_RENDERING, 1);
    core1_task_sound = rg_settings_get_number(NS_APP, SETTING_CORE1_SOUND, 1);
#endif

    updates[0] = rg_surface_create(320, 241, FB_PIXEL_FORMAT , MEM_FAST);
    // updates[1] = rg_surface_create(320, 241, FB_PIXEL_FORMAT , MEM_FAST);
    currentUpdate = updates[0];

    // This is a hack because our new surface format doesn't yet support overdraw space easily
    updates[0]->data += 160;
    updates[0]->height = 240;
    // updates[1]->data += 160;
    // updates[1]->height = 240;

    VRAM = rg_alloc(VRAM_MAX_SIZE, MEM_FAST);

#ifdef USE_CORE1_TASK
    core1_task_handle = rg_task_create("core1_task", &core1_task, NULL, 4096, 16, RG_TASK_PRIORITY_6, 1);
    RG_ASSERT(core1_task_handle, "Failed to create core1 task!");
#endif

    RG_LOGI("Genesis start\n");

    size_t rom_size;
    void *rom_data;

    if (rg_extension_match(app->romPath, "zip"))
    {
        if (!rg_storage_unzip_file(app->romPath, NULL, &rom_data, &rom_size, RG_FILE_ALIGN_64KB))
            RG_PANIC("ROM file unzipping failed!");
    }
    else if (!rg_storage_read_file(app->romPath, &rom_data, &rom_size, RG_FILE_ALIGN_64KB))
    {
        RG_PANIC("ROM load failed!");
    }

    RG_LOGI("load_cartridge(%p, %d)\n", rom_data, rom_size);
    load_cartridge(rom_data, rom_size);
    // free(rom_data); // load_cartridge takes ownership

    size_t sram_size = 0;
    unsigned char *sram_buf = gwenesis_sram_get_data(&sram_size);
    if (sram_buf && sram_size > 0)
    {
        sramFile = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);
        if (sramFile)
        {
            rg_storage_mkdir(rg_dirname(sramFile));
            size_t loaded_size = sram_size;
            if (rg_storage_read_file(sramFile, (void **)&sram_buf, &loaded_size, RG_FILE_USER_BUFFER))
                RG_LOGI("Loaded SRAM (%u bytes) from '%s'\n", (unsigned)loaded_size, sramFile);
        }
    }

    RG_LOGI("power_on()\n");
    power_on();

    RG_LOGI("reset_emulation()\n");
    reset_emulation();

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    extern unsigned char gwenesis_vdp_regs[0x20];
    extern unsigned int gwenesis_vdp_status;
    extern unsigned short CRAM565[256];
    extern unsigned int screen_width, screen_height;
    extern int hint_pending;

    uint32_t keymap[8] = {RG_KEY_UP, RG_KEY_DOWN, RG_KEY_LEFT, RG_KEY_RIGHT, RG_KEY_A, RG_KEY_B, RG_KEY_SELECT, RG_KEY_START};
    if (rg_input_key_is_present(RG_KEY_Y))
    {
        keymap[4] = RG_KEY_B;
        keymap[5] = RG_KEY_A;
        keymap[6] = RG_KEY_Y;
    }
    uint32_t joystick_old = -1;

    int skipFrames = 0;
    int pal_mode = -1;
    int sram_save_ticks = 0;

    RG_LOGI("emulation loop");
#if GWENESIS_PROFILE
    memset(&prof, 0, sizeof(prof));
    prof.window_start = rg_system_timer();
#endif
    while (true)
    {
        const int64_t startTime = rg_system_timer();
        uint32_t joystick = rg_input_read_gamepad();
        bool drawFrame = skipFrames == 0;
        bool slowFrame = false;

        if (joystick & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            save_sram_if_dirty();
            if (joystick & RG_KEY_MENU)
                rg_gui_game_menu();
            else
                rg_gui_options_menu();
#if GWENESIS_PROFILE
            memset(&prof, 0, sizeof(prof));
            prof.window_start = rg_system_timer();
#endif
            continue;
        }

        if (joystick != joystick_old)
        {
            for (int i = 0; i < 8; i++)
            {
                if ((joystick & keymap[i]) == keymap[i])
                    gwenesis_io_pad_press_button(0, i);
                else
                    gwenesis_io_pad_release_button(0, i);
            }
            joystick_old = joystick;
        }

        bool is_pal = (gwenesis_io_read_ctrl(0) & 0x40) != 0;
        lines_per_frame = is_pal ? LINES_PER_FRAME_PAL : LINES_PER_FRAME_NTSC;
        int hint_counter = gwenesis_vdp_regs[10];

        if ((int)is_pal != pal_mode)
        {
            pal_mode = (int)is_pal;
            rg_system_set_tick_rate(pal_mode ? 50 : 60);
        }

        screen_width = REG12_MODE_H40 ? 320 : 256;
        screen_height = REG1_PAL ? 240 : 224;

        int64_t disp_wait_us = 0;
        if (drawFrame)
        {
            int64_t tw = rg_system_timer();
            while (rg_display_is_busy())
                rg_task_yield();
            disp_wait_us = rg_system_timer() - tw;
#if GWENESIS_PROFILE
            prof.disp_us += (uint32_t)disp_wait_us;
#endif
        }

        gwenesis_vdp_set_buffer(currentUpdate->data);
        gwenesis_vdp_render_config();

        /* Reset the difference clocks and audio index */
        system_clock = 0;
        zclk = z80_enabled ? 0 : 0x1000000;

        ym2612_clock = yfm_enabled ? 0 : 0x1000000;
        ym2612_index = 0;

        sn76489_clock = sn76489_enabled ? 0 : 0x1000000;
        sn76489_index = 0;

        scan_line = 0;
#ifdef USE_CORE1_TASK
        bool frame_c1_render = core1_task_rendering && !(REG0_LINE_INTERRUPT && REG10_LINE_COUNTER < 8);
        int c1_next_line = 0;
#endif

        while (scan_line < lines_per_frame)
        {
#if GWENESIS_PROFILE
            int64_t t0 = rg_system_timer();
#endif
            m68k_run(system_clock + VDP_CYCLES_PER_LINE);
#if GWENESIS_PROFILE
            int64_t t1 = rg_system_timer();
            prof.m68k_us += (uint32_t)(t1 - t0);
#endif
            z80_run(system_clock + VDP_CYCLES_PER_LINE);
#if GWENESIS_PROFILE
            int64_t t2 = rg_system_timer();
            prof.z80_us += (uint32_t)(t2 - t1);
#endif

            /* Audio */
            /*  GWENESIS_AUDIO_ACCURATE:
            *    =1 : cycle accurate mode. audio is refreshed when CPUs are performing a R/W access
            *    =0 : line  accurate mode. audio is refreshed every lines.
            */
            if (GWENESIS_AUDIO_ACCURATE == 0) {
                if (core1_task_sound)
                {
                    if (((scan_line & (CORE1_SOUND_BATCH_LINES - 1)) == (CORE1_SOUND_BATCH_LINES - 1)) ||
                        (scan_line == lines_per_frame - 1))
                    {
                        rg_task_msg_t msg = {.type = 2, .dataInt = system_clock + VDP_CYCLES_PER_LINE};
                        rg_task_send(core1_task_handle, &msg, -1);
                    }
                }
                else
                {
                    gwenesis_SN76489_run(system_clock + VDP_CYCLES_PER_LINE);
                    ym2612_run(system_clock + VDP_CYCLES_PER_LINE);
                }
            }
#if GWENESIS_PROFILE
            int64_t t3 = rg_system_timer();
            prof.snd_us += (uint32_t)(t3 - t2);
#endif

            /* Video */
            if (drawFrame && scan_line < screen_height)
            {
                if (frame_c1_render)
                {
                    if (((scan_line - c1_next_line + 1) >= CORE1_RENDER_BATCH_LINES) ||
                        (scan_line == screen_height - 1))
                    {
                        rg_task_send(core1_task_handle, &(rg_task_msg_t){.type = 1, .dataInt = (c1_next_line << 16) | scan_line}, -1);
                        c1_next_line = scan_line + 1;
                    }
                }
                else
                    gwenesis_vdp_render_line(scan_line); /* render scan_line */
#if GWENESIS_PROFILE
                prof.vdp_us += (uint32_t)(rg_system_timer() - t3);
#endif
            }

            // On these lines, the line counter interrupt is reloaded
            if ((scan_line == 0) || (scan_line > screen_height)) {
                //  if (REG0_LINE_INTERRUPT != 0)
                //    printf("HINTERRUPT counter reloaded: (scan_line: %d, new
                //    counter: %d)\n", scan_line, REG10_LINE_COUNTER);
                hint_counter = REG10_LINE_COUNTER;
            }

            // interrupt line counter
            if (--hint_counter < 0) {
                if ((REG0_LINE_INTERRUPT != 0) && (scan_line <= screen_height)) {
                    // Flush & sync Core 1 before H-INT allows the 68000 to alter
                    // HSCROLL/VSRAM/VRAM/CRAM for mid-frame raster effects.
                    if (drawFrame && frame_c1_render)
                    {
#if GWENESIS_PROFILE
                        int64_t ts = rg_system_timer();
#endif
                        int flush_end = (scan_line < screen_height) ? scan_line : (screen_height - 1);
                        if (c1_next_line <= flush_end)
                        {
                            rg_task_send(core1_task_handle, &(rg_task_msg_t){.type = 1, .dataInt = (c1_next_line << 16) | flush_end}, -1);
                            c1_next_line = flush_end + 1;
                        }
                        core1_sync_done = false;
                        const rg_task_msg_t msg = {0};
                        rg_task_send(core1_task_handle, &msg, -1);
                        while (!core1_sync_done)
                            rg_task_yield();
                        __sync_synchronize();
#if GWENESIS_PROFILE
                        prof.sync_us += (uint32_t)(rg_system_timer() - ts);
#endif
                    }
                    hint_pending = 1;
                    // printf("Line int pending %d\n",scan_line);
                    if ((gwenesis_vdp_status & STATUS_VIRQPENDING) == 0)
                    m68k_update_irq(4);
                }
                hint_counter = REG10_LINE_COUNTER;
            }

            scan_line++;

            // vblank begin at the end of last rendered line
            if (scan_line == screen_height) {
                // Ensure Core 1 finishes rendering lines 0..screen_height-1 before VBlank
                // allows the 68000 to overwrite VRAM/HSCROLL/SAT for the next frame.
                if (drawFrame && frame_c1_render)
                {
#if GWENESIS_PROFILE
                    int64_t ts = rg_system_timer();
#endif
                    if (c1_next_line < screen_height)
                    {
                        rg_task_send(core1_task_handle, &(rg_task_msg_t){.type = 1, .dataInt = (c1_next_line << 16) | (screen_height - 1)}, -1);
                        c1_next_line = screen_height;
                    }
                    core1_sync_done = false;
                    const rg_task_msg_t msg = {0};
                    rg_task_send(core1_task_handle, &msg, -1);
                    while (!core1_sync_done)
                        rg_task_yield();
                    __sync_synchronize();
#if GWENESIS_PROFILE
                    prof.sync_us += (uint32_t)(rg_system_timer() - ts);
#endif
                }
                if (REG1_VBLANK_INTERRUPT != 0) {
                    gwenesis_vdp_status |= STATUS_VIRQPENDING;
                    m68k_set_irq(6);
                }
                z80_irq_line(1);
            }
            if (scan_line == (screen_height + 1)) {
                z80_irq_line(0);
            }

            system_clock += VDP_CYCLES_PER_LINE;
        }

        // Make sure all our previous messages have been processed before we continue
        if (core1_task_rendering || core1_task_sound)
        {
#if GWENESIS_PROFILE
            int64_t ts = rg_system_timer();
#endif
            core1_sync_done = false;
            const rg_task_msg_t msg = {0};
            rg_task_send(core1_task_handle, &msg, -1);
            while (!core1_sync_done)
                rg_task_yield();
            __sync_synchronize();
#if GWENESIS_PROFILE
            prof.sync_us += (uint32_t)(rg_system_timer() - ts);
#endif
        }

        /* Audio
        * synchronize YM2612 and SN76489 to system_clock
        * it completes the missing audio sample for accurate audio mode
        */
        if (GWENESIS_AUDIO_ACCURATE == 1) {
#if GWENESIS_PROFILE
            int64_t ta = rg_system_timer();
#endif
            gwenesis_SN76489_run(system_clock);
            ym2612_run(system_clock);
#if GWENESIS_PROFILE
            prof.snd_us += (uint32_t)(rg_system_timer() - ta);
#endif
        }

        // reset m68k cycles to the begin of next frame cycle
        m68k.cycles -= system_clock;
        ym2612_c0_frame_sync(system_clock);

        if (drawFrame)
        {
#if GWENESIS_PROFILE
            int64_t td = rg_system_timer();
#endif
            if (FB_PIXEL_FORMAT  == RG_PIXEL_PAL565_BE)
            {
                for (int i = 0; i < 256; ++i)
                    currentUpdate->palette[i] = (CRAM565[i] << 8) | (CRAM565[i] >> 8);
            }
            else
            {
                memcpy(currentUpdate->palette, CRAM565, 512);
            }
            currentUpdate->width = screen_width;
            currentUpdate->height = screen_height;
            slowFrame = rg_display_is_busy(); // Previous frame is still not done, hence slowFrame...
            rg_display_submit(currentUpdate, 0);
#if GWENESIS_PROFILE
            prof.disp_us += (uint32_t)(rg_system_timer() - td);
            prof.drawn++;
#endif
        }

        int64_t t_tick = rg_system_timer();
        int elapsed = (int)(t_tick - startTime);
#if GWENESIS_PROFILE
        prof.frame_us += (uint32_t)elapsed;
#endif
        int frame_budget_us = is_pal ? 20000 : 16667;
        int busy_us = (elapsed > frame_budget_us) ? elapsed : (elapsed - (int)disp_wait_us);
        rg_system_tick(busy_us);

        // Mix in gwenesis_sn76489_buffer and expand 26.6 kHz mono to stereo L/R in place
        int audio_frames = is_pal ? 531 : 444;
        for (int i = audio_frames - 1; i >= 0; i--)
        {
            int32_t sample = gwenesis_ym2612_buffer[i];
            if (sn76489_enabled)
            {
                sample += gwenesis_sn76489_buffer[i];
                if (sample > 32767) sample = 32767;
                else if (sample < -32768) sample = -32768;
            }
            gwenesis_ym2612_buffer[i * 2 + 1] = (int16_t)sample;
            gwenesis_ym2612_buffer[i * 2 + 0] = (int16_t)sample;
        }
        rg_audio_submit((void *)gwenesis_ym2612_buffer, audio_frames);
#if GWENESIS_PROFILE
        prof.audio_sub_us += (uint32_t)(rg_system_timer() - t_tick);
        if (++prof.frames >= PROFILE_WINDOW_FRAMES)
        {
            uint32_t n = prof.frames;
            uint32_t d = prof.drawn ? prof.drawn : 1;
            uint32_t wall = (uint32_t)(rg_system_timer() - prof.window_start);
            uint32_t fps_x10 = wall ? (uint32_t)(((uint64_t)n * 10000000ULL) / wall) : 0;
            RG_LOGD("PROF(%" PRIu32 " fr, %" PRIu32 " drw, %" PRIu32 ".%" PRIu32 " fps, c1_r=%d c1_s=%d): "
                    "m68k=%" PRIu32 " z80=%" PRIu32 " snd=%" PRIu32 " vdp=%" PRIu32 "(drw:%" PRIu32 ") sync=%" PRIu32 " disp=%" PRIu32 "(drw:%" PRIu32 ") asub=%" PRIu32 " core0=%" PRIu32 " wall=%" PRIu32 " | c1: vdp=%" PRIu32 " snd=%" PRIu32 " us/fr\n",
                    n, prof.drawn, fps_x10 / 10, fps_x10 % 10,
                    core1_task_rendering, core1_task_sound,
                    prof.m68k_us / n, prof.z80_us / n, prof.snd_us / n,
                    prof.vdp_us / n, prof.vdp_us / d,
                    prof.sync_us / n,
                    prof.disp_us / n, prof.disp_us / d,
                    prof.audio_sub_us / n, prof.frame_us / n, wall / n,
                    prof.c1_vdp_us / n, prof.c1_snd_us / n);
            memset(&prof, 0, sizeof(prof));
            prof.window_start = rg_system_timer();
        }
#endif

        if (skipFrames == 0)
        {
            if (app->frameskip > 0)
                skipFrames = app->frameskip;
            else if (elapsed > app->frameTime + 1500) // Allow some jitter
                skipFrames = 1; // (elapsed / frameTime)
            else if (drawFrame && slowFrame)
                skipFrames = 1;
        }
        else if (skipFrames > 0)
        {
            skipFrames--;
        }

        if (++sram_save_ticks >= 300)
        {
            sram_save_ticks = 0;
            save_sram_if_dirty();
        }
    }
}
