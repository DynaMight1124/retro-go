#include <rg_system.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "StellaDS.h"
#include "Console.hxx"
#include "TIA.hxx"
#include "TIASound.hxx"
#include "Cart.hxx"
#include "Event.hxx"
#include "StellaEvent.hxx"
#include "SaveKey.hxx"
#include "MT24LC256.hxx"
#include "savestate.h"
#include "stella_config.h"

// Native TIA audio clock is 31400 Hz; StellaDS SOUND_WAVE produces 1 sample
// every 76 CPU cycles (15700 Hz), which expands 2x cleanly to 31400 Hz stereo.
#define AUDIO_SAMPLE_RATE (31400)
#define TIA_WAVE_RATE     (15700)
#define STELLA_WIDTH      (160)
#define STELLA_MAX_HEIGHT (245)

#if RG_SCREEN_PIXEL_FORMAT == 0
#define STELLA_PIXEL_FORMAT RG_PIXEL_PAL565_BE
#else
#define STELLA_PIXEL_FORMAT RG_PIXEL_PAL565_LE
#endif

static rg_app_t *app;
static rg_surface_t *surfaces[2];
static rg_surface_t *current_surface = NULL;
static rg_surface_t *last_complete_surface = NULL;
static int target_fps = 60;
static int32_t paddle_resistance = 500000; // Start at center
static int frame_blend_setting = 0;        // 0 = Auto, 1 = Off, 2 = On
static uInt8 *blend_prev_buf = NULL;
static bool blend_prev_valid = false;

extern "C" rg_surface_t *screen;
extern Console *theConsole;
extern TIA theTIA;
extern Event myStellaEvent;
extern uint16_t *aptr;
extern uint8_t *BG_GFX;
extern uInt8 *cart_buffer;
extern uInt8 bRetroGoSkipFrame;
extern uInt32 Samp_n_max;
extern uint32 myBlendBk;
extern char my_filename[MAX_FILE_NAME_LEN + 1];

#define SETTING_P1_DIFF     "P1Diff"
#define SETTING_TV_COLOR    "TVColor"
#define SETTING_PALETTE     "Palette"
#define SETTING_FRAME_BLEND "FrameBlend"

static void build_surface_palette(rg_surface_t *surf)
{
    if (!surf || !surf->palette)
        return;

    const uInt32 *gamePalette = theTIA.palette();
    for (int i = 0; i < 256; i++)
    {
        uint32_t c = gamePalette[i];
        uint8_t r = (c >> 16) & 0xFF;
        uint8_t g = (c >> 8) & 0xFF;
        uint8_t b = c & 0xFF;
        uint16_t color = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
        if (STELLA_PIXEL_FORMAT == RG_PIXEL_PAL565_BE)
            color = (color << 8) | (color >> 8);
        surf->palette[i] = color;
    }
}

static void sync_audio_and_timing(void)
{
    target_fps = (myCartInfo.tv_type == PAL) ? 50 : 60;
    rg_system_set_tick_rate(target_fps);

    myCartInfo.soundQuality = SOUND_WAVE;
    mySoundFreq = TIA_WAVE_RATE;
    Samp_n_max = (uInt16)(((uInt32)AUDIO_SAMPLE_RATE << 8) / TIA_WAVE_RATE);
}

static void apply_difficulty_setting(void)
{
    int p1_diff = rg_settings_get_number(NS_APP, SETTING_P1_DIFF, 0);
    myStellaEvent.set(Event::ConsoleLeftDifficultyA, p1_diff == 1);
    myStellaEvent.set(Event::ConsoleLeftDifficultyB, p1_diff == 0);
}

static void apply_tv_color_setting(void)
{
    int bw = rg_settings_get_number(NS_APP, SETTING_TV_COLOR, 0);
    myStellaEvent.set(Event::ConsoleColor, bw == 0);
    myStellaEvent.set(Event::ConsoleBlackWhite, bw == 1);
}

static void apply_palette_setting(void)
{
    int pal = (int)rg_settings_get_number(NS_APP, SETTING_PALETTE, 0);
    if (pal < 0 || pal > 2)
        pal = 0;
    myCartInfo.palette_type = pal;
    while (rg_display_is_busy())
        rg_task_yield();
    build_surface_palette(surfaces[0]);
    build_surface_palette(surfaces[1]);
}

static void flush_savekey(void)
{
    if (gSaveKeyEEprom && gSaveKeyEEprom->IsBusy())
    {
        gSaveKeyEEprom->WriteEEtoFile();
    }
}

static bool is_paddle_controller(void)
{
    return (myCartInfo.controllerType == CTR_PADDLE0) ||
           (myCartInfo.controllerType == CTR_PADDLE1) ||
           (myCartInfo.controllerType == CTR_PADDLE2) ||
           (myCartInfo.controllerType == CTR_PADDLE3) ||
           (myCartInfo.controllerType == CTR_BUMPBASH);
}

static int get_effective_blend_mode(void)
{
    if (frame_blend_setting == 1)
        return MODE_NO;
    if (frame_blend_setting == 2)
        return (myCartInfo.frame_mode != MODE_NO) ? myCartInfo.frame_mode : MODE_FF;
    return myCartInfo.frame_mode;
}

static void apply_frame_blend(rg_surface_t *surf, int mode)
{
    if (!surf || !surf->data || mode == MODE_NO)
    {
        blend_prev_valid = false;
        return;
    }

    if (!blend_prev_buf)
    {
        blend_prev_buf = (uInt8 *)rg_alloc(STELLA_WIDTH * STELLA_MAX_HEIGHT, MEM_FAST);
        if (!blend_prev_buf)
            return;
    }

    size_t bytes = (size_t)STELLA_WIDTH * (size_t)surf->height;
    if (!blend_prev_valid)
    {
        memcpy(blend_prev_buf, surf->data, bytes);
        blend_prev_valid = true;
        return;
    }

    uint32_t *cur32 = (uint32_t *)surf->data;
    uint32_t *prev32 = (uint32_t *)blend_prev_buf;
    size_t words = bytes >> 2;

    if (mode == MODE_BLACK)
    {
        for (size_t i = 0; i < words; i++)
        {
            uint32_t cur = cur32[i];
            uint32_t prev = prev32[i];
            prev32[i] = cur;
            cur32[i] = (cur == 0) ? prev : cur;
        }
    }
    else if (mode == MODE_BACKG)
    {
        uint32_t bk = myBlendBk;
        for (size_t i = 0; i < words; i++)
        {
            uint32_t cur = cur32[i];
            uint32_t prev = prev32[i];
            prev32[i] = cur;
            cur32[i] = (cur == bk) ? prev : cur;
        }
    }
    else // MODE_FF
    {
        for (size_t i = 0; i < words; i++)
        {
            uint32_t cur = cur32[i];
            uint32_t prev = prev32[i];
            prev32[i] = cur;
            cur32[i] = cur | prev;
        }
    }
}

static void update_controller_buttons(uint32_t joy)
{
    myStellaEvent.set(Event::ConsoleSelect, (joy & RG_KEY_SELECT) ? 1 : 0);
    myStellaEvent.set(Event::ConsoleReset,  (joy & RG_KEY_START) ? 1 : 0);

    switch (myCartInfo.controllerType)
    {
        case CTR_RJOY:
            myStellaEvent.set(Event::JoystickOneUp,    (joy & RG_KEY_UP) ? 1 : 0);
            myStellaEvent.set(Event::JoystickOneDown,  (joy & RG_KEY_DOWN) ? 1 : 0);
            myStellaEvent.set(Event::JoystickOneLeft,  (joy & RG_KEY_LEFT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickOneRight, (joy & RG_KEY_RIGHT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickOneFire,  (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        case CTR_GENESIS:
            myStellaEvent.set(Event::JoystickZeroUp,          (joy & RG_KEY_UP) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroDown,        (joy & RG_KEY_DOWN) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroLeft,        (joy & RG_KEY_LEFT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroRight,       (joy & RG_KEY_RIGHT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroFire,        (joy & RG_KEY_A) ? 1 : 0);
            myStellaEvent.set(Event::BoosterGripZeroBooster,  (joy & RG_KEY_B) ? 1 : 0);
            break;

        case CTR_BOOSTER:
            myStellaEvent.set(Event::JoystickZeroUp,          (joy & RG_KEY_UP) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroDown,        (joy & RG_KEY_DOWN) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroLeft,        (joy & RG_KEY_LEFT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroRight,       (joy & RG_KEY_RIGHT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroFire,        (joy & RG_KEY_A) ? 1 : 0);
            myStellaEvent.set(Event::BoosterGripZeroBooster,  (joy & RG_KEY_B) ? 1 : 0);
            myStellaEvent.set(Event::BoosterGripZeroTrigger,  (joy & (RG_KEY_X | RG_KEY_Y)) ? 1 : 0);
            break;

        case CTR_DRIVING:
            myStellaEvent.set(Event::DrivingZeroCounterClockwise, (joy & RG_KEY_LEFT) ? 1 : 0);
            myStellaEvent.set(Event::DrivingZeroClockwise,        (joy & RG_KEY_RIGHT) ? 1 : 0);
            myStellaEvent.set(Event::DrivingZeroFire,             (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        case CTR_PADDLE1:
            myStellaEvent.set(Event::PaddleOneFire, (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        case CTR_PADDLE2:
            myStellaEvent.set(Event::PaddleTwoFire, (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        case CTR_PADDLE3:
            myStellaEvent.set(Event::PaddleThreeFire, (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        case CTR_PADDLE0:
        case CTR_BUMPBASH:
            myStellaEvent.set(Event::PaddleZeroFire, (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;

        default: // CTR_LJOY and others
            myStellaEvent.set(Event::JoystickZeroUp,    (joy & RG_KEY_UP) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroDown,  (joy & RG_KEY_DOWN) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroLeft,  (joy & RG_KEY_LEFT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroRight, (joy & RG_KEY_RIGHT) ? 1 : 0);
            myStellaEvent.set(Event::JoystickZeroFire,  (joy & (RG_KEY_A | RG_KEY_B)) ? 1 : 0);
            break;
    }
}

static void update_paddle_analog(uint32_t joy)
{
    if (joy & RG_KEY_RIGHT)
        paddle_resistance = (paddle_resistance < 15000) ? 0 : paddle_resistance - 15000;
    if (joy & RG_KEY_LEFT)
        paddle_resistance = (paddle_resistance > 1000000 - 15000) ? 1000000 : paddle_resistance + 15000;

    switch (myCartInfo.controllerType)
    {
        case CTR_PADDLE1: myStellaEvent.set(Event::PaddleOneResistance, paddle_resistance); break;
        case CTR_PADDLE2: myStellaEvent.set(Event::PaddleTwoResistance, paddle_resistance); break;
        case CTR_PADDLE3: myStellaEvent.set(Event::PaddleThreeResistance, paddle_resistance); break;
        default:          myStellaEvent.set(Event::PaddleZeroResistance, paddle_resistance); break;
    }
}

static bool load_state_handler(const char *filename)
{
    if (!LoadState(filename))
        return false;

    sync_audio_and_timing();
    apply_palette_setting();
    apply_difficulty_setting();
    apply_tv_color_setting();
    blend_prev_valid = false;
    return true;
}

static bool save_state_handler(const char *filename)
{
    return SaveState(filename);
}

static bool reset_handler(bool hard)
{
    if (!theConsole)
        return false;
    theConsole->system().reset();
    blend_prev_valid = false;
    return true;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    rg_surface_t *src = last_complete_surface ? last_complete_surface : current_surface;
    if (!src)
        return false;
    if (width <= 0)
        width = src->width;
    if (height <= 0)
        height = src->height;
    return rg_surface_save_image_file(src, filename, width, height);
}

static void event_handler(int event, void *data)
{
    if (event == RG_EVENT_REDRAW)
    {
        if (last_complete_surface)
            rg_display_submit(last_complete_surface, 0);
    }
    else if (event == RG_EVENT_SHUTDOWN)
    {
        rg_audio_set_mute(true);
        flush_savekey();
    }
}

static rg_gui_event_t p1_diff_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    int diff = rg_settings_get_number(NS_APP, SETTING_P1_DIFF, 0);
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        diff = !diff;
        rg_settings_set_number(NS_APP, SETTING_P1_DIFF, diff);
    }
    myStellaEvent.set(Event::ConsoleLeftDifficultyA, diff == 1);
    myStellaEvent.set(Event::ConsoleLeftDifficultyB, diff == 0);
    strcpy(option->value, diff ? "A (Pro)" : "B (Novice)");
    return RG_DIALOG_VOID;
}

static rg_gui_event_t tv_color_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    int bw = rg_settings_get_number(NS_APP, SETTING_TV_COLOR, 0);
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        bw = !bw;
        rg_settings_set_number(NS_APP, SETTING_TV_COLOR, bw);
    }
    myStellaEvent.set(Event::ConsoleColor, bw == 0);
    myStellaEvent.set(Event::ConsoleBlackWhite, bw == 1);
    strcpy(option->value, bw ? "B&W" : "Color");
    return RG_DIALOG_VOID;
}

static rg_gui_event_t palette_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    static const char *labels[] = {"DS", "Stella", "Z26"};
    int pal = (int)rg_settings_get_number(NS_APP, SETTING_PALETTE, 0);
    if (pal < 0 || pal > 2)
        pal = 0;

    if (event == RG_DIALOG_PREV)
        pal = (pal + 2) % 3;
    else if (event == RG_DIALOG_NEXT)
        pal = (pal + 1) % 3;

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        rg_settings_set_number(NS_APP, SETTING_PALETTE, pal);
        apply_palette_setting();
    }

    strcpy(option->value, labels[pal]);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t frame_blend_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    static const char *labels[] = {"Auto", "Off", "On"};
    if (event == RG_DIALOG_PREV)
        frame_blend_setting = (frame_blend_setting + 2) % 3;
    else if (event == RG_DIALOG_NEXT)
        frame_blend_setting = (frame_blend_setting + 1) % 3;

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        rg_settings_set_number(NS_APP, SETTING_FRAME_BLEND, frame_blend_setting);
        blend_prev_valid = false;
    }

    strcpy(option->value, labels[frame_blend_setting]);
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest = (rg_gui_option_t){0};
    dest->label = "P1 Difficulty";
    dest->value = (char *)"-";
    dest->flags = RG_DIALOG_FLAG_NORMAL;
    dest->update_cb = &p1_diff_update_cb;
    dest++;

    *dest = (rg_gui_option_t){0};
    dest->label = "TV Type";
    dest->value = (char *)"-";
    dest->flags = RG_DIALOG_FLAG_NORMAL;
    dest->update_cb = &tv_color_update_cb;
    dest++;

    *dest = (rg_gui_option_t){0};
    dest->label = "Palette";
    dest->value = (char *)"-";
    dest->flags = RG_DIALOG_FLAG_NORMAL;
    dest->update_cb = &palette_update_cb;
    dest++;

    *dest = (rg_gui_option_t){0};
    dest->label = "Frame Blending";
    dest->value = (char *)"-";
    dest->flags = RG_DIALOG_FLAG_NORMAL;
    dest->update_cb = &frame_blend_update_cb;
    dest++;

    *dest = (rg_gui_option_t)RG_DIALOG_END;
}

extern "C" void app_main(void)
{
    rg_config_t config;
    memset(&config, 0, sizeof(config));
    config.sampleRate = AUDIO_SAMPLE_RATE;
    config.frameRate = 60;
    config.storageRequired = true;
    config.romRequired = true;
    config.handlers.loadState = &load_state_handler;
    config.handlers.saveState = &save_state_handler;
    config.handlers.reset = &reset_handler;
    config.handlers.screenshot = &screenshot_handler;
    config.handlers.event = &event_handler;
    config.handlers.options = &options_handler;

    app = rg_system_init(&config);
    app->frameskip = 0;

    if (!rg_settings_exists(NS_APP, "DispScaling"))
    {
        rg_display_set_scaling(RG_DISPLAY_SCALING_FULL);
    }

    RG_LOGI("Stella initialized.");

    // Allocate config table in PSRAM (checked by Cart.cpp during autodetect)
    if (allConfigs_ptr == NULL)
    {
        allConfigs_ptr = (AllConfig_t *)rg_alloc(sizeof(AllConfig_t), MEM_SLOW);
        LoadConfig();
    }

    // Populate my_filename for FA2/CTY flash saves using Retro-Go's save path
    char *sram_path = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);
    if (sram_path)
    {
        rg_storage_mkdir(rg_dirname(sram_path));
        strncpy(my_filename, sram_path, MAX_FILE_NAME_LEN);
        my_filename[MAX_FILE_NAME_LEN] = '\0';
        free(sram_path);
    }

    // Create double-buffered native indexed surfaces before Console/TIA init
    // so TIA renders directly into surface->data with zero copies or races.
    surfaces[0] = rg_surface_create(STELLA_WIDTH, STELLA_MAX_HEIGHT, STELLA_PIXEL_FORMAT, MEM_FAST);
    surfaces[1] = rg_surface_create(STELLA_WIDTH, STELLA_MAX_HEIGHT, STELLA_PIXEL_FORMAT, MEM_FAST);
    if (!surfaces[0] || !surfaces[1])
    {
        RG_PANIC("Display surface allocation failed!");
    }
    videoBuf0 = (uInt8 *)surfaces[0]->data;
    videoBuf1 = (uInt8 *)surfaces[1]->data;
    current_surface = surfaces[0];
    last_complete_surface = surfaces[0];
    screen = last_complete_surface;
    BG_GFX = videoBuf0;

    // Load ROM directly into cart_buffer in PSRAM so carts and savestates share one buffer
    cart_buffer = (uInt8 *)rg_alloc(MAX_CART_FILE_SIZE, MEM_SLOW);
    if (!cart_buffer)
    {
        RG_PANIC("ROM buffer allocation failed!");
    }

    RG_LOGI("Loading ROM: %s", app->romPath);
    void *rom_data = cart_buffer;
    size_t rom_size = MAX_CART_FILE_SIZE;

    if (rg_extension_match(app->romPath, "zip"))
    {
        if (!rg_storage_unzip_file(app->romPath, NULL, &rom_data, &rom_size, RG_FILE_USER_BUFFER))
        {
            RG_PANIC("ROM unzip failed!");
        }
    }
    else
    {
        if (!rg_storage_read_file(app->romPath, &rom_data, &rom_size, RG_FILE_USER_BUFFER))
        {
            RG_PANIC("ROM load failed!");
        }
    }

    RG_LOGI("Creating Console (%u bytes)...", (unsigned)rom_size);
    theConsole = new Console((const uInt8 *)rom_data, rom_size, "noname");

    RG_LOGI("Initializing Audio...");
    dsInstallSoundEmuFIFO();
    Tia_sound_init(AUDIO_SAMPLE_RATE, TIA_WAVE_RATE);
    sync_audio_and_timing();

    // Build palettes on both surfaces in the target display byte order
    apply_palette_setting();

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    apply_difficulty_setting();
    apply_tv_color_setting();
    frame_blend_setting = (int)rg_settings_get_number(NS_APP, SETTING_FRAME_BLEND, 0);
    if (frame_blend_setting < 0 || frame_blend_setting > 2)
        frame_blend_setting = 0;

    RG_LOGI("Emulation loop starting (%d Hz, %d lines, ctrl=%d, blend=%d)...",
            target_fps, myCartInfo.displayNumScalines, myCartInfo.controllerType, myCartInfo.frame_mode);

    // Max output frames per tick: PAL = 314 * 2 = 628 stereo frames at 31400 Hz
    rg_audio_frame_t *audio_frames = (rg_audio_frame_t *)rg_alloc(640 * sizeof(rg_audio_frame_t), MEM_FAST);
    int sample_accum = 0;
    int skipFrames = 0;
    uint32_t prev_joy = 0xFFFFFFFF;

    while (true)
    {
        uint32_t joy = rg_input_read_gamepad();
        if (joy & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            if (joy & RG_KEY_MENU)
            {
                flush_savekey();
                rg_gui_game_menu();
            }
            else
            {
                rg_gui_options_menu();
            }
            prev_joy = 0xFFFFFFFF;
            continue;
        }

        int64_t startTime = rg_system_timer();
        bool draw_frame = (skipFrames == 0);
        bRetroGoSkipFrame = draw_frame ? 0 : 1;

        if (joy != prev_joy)
        {
            update_controller_buttons(joy);
            prev_joy = joy;
        }

        if (is_paddle_controller())
        {
            update_paddle_analog(joy);
        }

        if (draw_frame)
        {
            // Point TIA::update()'s flip directly at current_surface (the non-queued buffer)
            theTIA.myCurrentFrame = (current_surface == surfaces[0]) ? 1 : 0;
            int active_height = myCartInfo.displayNumScalines;
            if (active_height <= 0 || active_height > STELLA_MAX_HEIGHT)
                active_height = 210;
            current_surface->height = active_height;
            BG_GFX = (uint8_t *)current_surface->data;
        }

        theConsole->update();

        bool display_late = false;
        if (draw_frame)
        {
            apply_frame_blend(current_surface, get_effective_blend_mode());
            display_late = rg_display_is_busy();
            rg_display_submit(current_surface, 0);
            last_complete_surface = current_surface;
            screen = last_complete_surface;
            current_surface = surfaces[current_surface == surfaces[0]];
        }

        // Produce exact fractional 15700 Hz wave samples and expand 2x to 31400 Hz stereo
        sample_accum += TIA_WAVE_RATE;
        int wave_samples = sample_accum / target_fps;
        sample_accum %= target_fps;
        if (wave_samples > 320)
            wave_samples = 320;

        for (int i = 0; i < wave_samples; i++)
        {
            Tia_process_wave();
            // Stella produces 0..3840 unsigned; center at 1920 and clamp to int16_t
            int32_t raw = (int32_t)(*aptr) - 1920;
            if (raw > 32767)
                raw = 32767;
            else if (raw < -32768)
                raw = -32768;
            int16_t sample = (int16_t)raw;
            audio_frames[i * 2].left = sample;
            audio_frames[i * 2].right = sample;
            audio_frames[i * 2 + 1].left = sample;
            audio_frames[i * 2 + 1].right = sample;
        }

        // Report busy time before blocking audio submit so I2S wait isn't counted as load
        int64_t elapsed = rg_system_timer() - startTime;
        rg_system_tick(elapsed);

        // Audio submission is the primary real-time throttle
        rg_audio_submit(audio_frames, wave_samples * 2);

        // Adaptive video-only frameskip
        if (skipFrames == 0)
        {
            if (app->frameskip > 0)
                skipFrames = app->frameskip;
            else if (elapsed > app->frameTime + 1000 || display_late)
                skipFrames = 1;
        }
        else
        {
            skipFrames--;
        }
    }
}
