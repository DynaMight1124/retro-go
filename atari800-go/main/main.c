#include <rg_system.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "config.h"
#include "platform_rg.h"
#include "atari.h"
#include "akey.h"
#include "afile.h"
#include "antic.h"
#include "binload.h"
#include "cartridge.h"
#include "cartridge_info.h"
#include "carts_hash.h"
#include "colours.h"
#include "crc32.h"
#include "input.h"
#include "memory.h"
#include "platform.h"
#include "pokeysnd.h"
#include "screen.h"
#include "sio.h"
#include "sound.h"
#include "statesav.h"
#include "sysrom.h"

#if RG_SCREEN_PIXEL_FORMAT == 0
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_BE
#else
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_LE
#endif

#define AUDIO_RATE        22050
#define AUDIO_BUFFER_MAX  1024
#define FB_WIDTH          320
#define FB_HEIGHT         Screen_HEIGHT
#define FB_XOFF           32

static const rg_keyboard_layout_t atari5200_keypad = {
    .layout = "123"
              "456"
              "789"
              "*0#",
    .columns = 3,
    .rows = 4,
};

static const rg_keyboard_layout_t atari800_keyboard = {
    .layout = "1234567890"
              "qwertyuiop"
              "asdfghjkl "
              "zxcvbnm.<>",
    .columns = 10,
    .rows = 4,
};

static rg_app_t *app;
static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_surface_t *lastCompleteUpdate;

static rg_audio_frame_t *audioBuffer = NULL;
static char active_rom_path[RG_PATH_MAX];
static bool active_rom_is_temp = false;

static int low_pass_filter = 0;
static int32_t low_pass_prev = 0;
static int tv_mode_pref = 0;   /* 800/XL/XE only: 0 = Auto, 1 = NTSC, 2 = PAL */
static bool auto_detected_pal = false;

/* Timed button / keypad pulse state */
static bool start_held = false;
static bool start_long_fired = false;
static int64_t start_press_time = 0;
static bool option_held = false;
static bool option_long_fired = false;
static int64_t option_press_time = 0;
static int pulse_key_code = AKEY_NONE;
static int pulse_key_frames = 0;
static int pulse_consol_mask = 0;
static int pulse_consol_frames = 0;

static const char *SETTING_LOW_PASS = "low_pass";
static const char *SETTING_TV_MODE  = "tv_mode";

/* --- Video & Palette --- */

static void build_palette(void)
{
    if (!updates[0] || !updates[1])
        return;

    for (int i = 0; i < 256; i++)
    {
        uint16_t r = Colours_GetR(i);
        uint16_t g = Colours_GetG(i);
        uint16_t b = Colours_GetB(i);
        uint16_t color = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
        if (FB_PIXEL_FORMAT == RG_PIXEL_PAL565_BE)
            color = (uint16_t)((color >> 8) | (color << 8));
        updates[0]->palette[i] = color;
        updates[1]->palette[i] = color;
    }
}

static rg_surface_t *create_indexed_surface(uint32_t alloc_flags)
{
    rg_surface_t *surface = rg_surface_create(FB_WIDTH, FB_HEIGHT, FB_PIXEL_FORMAT, alloc_flags | MEM_NOPANIC);
    if (!surface)
        surface = rg_surface_create(FB_WIDTH, FB_HEIGHT, FB_PIXEL_FORMAT, MEM_SLOW);
    if (!surface)
        RG_PANIC("Failed to allocate Atari800 video surface");

    /* If the surface landed in PSRAM, keep its 512-byte palette in internal RAM
       so the display task avoids PSRAM lookups per pixel. */
    if (PTR_IN_SPIRAM(surface->palette))
    {
        uint16_t *fast_palette = rg_alloc(256 * sizeof(uint16_t), MEM_FAST | MEM_NOPANIC);
        if (fast_palette)
        {
            surface->palette = fast_palette;
            surface->free_palette = true;
        }
    }

    surface->width = FB_WIDTH;
    surface->height = FB_HEIGHT;
    surface->stride = FB_WIDTH;
    surface->offset = 0;
    return surface;
}

static void init_video_surfaces(void)
{
    rg_atari_fb_width = FB_WIDTH;
    rg_atari_fb_xoff = FB_XOFF;
    rg_atari_fb_stride = FB_WIDTH;

    /* Hybrid placement: primary 75KB surface in
       internal RAM, secondary in PSRAM with an internal-RAM 512-byte palette. */
    updates[0] = create_indexed_surface(MEM_FAST);
    updates[1] = create_indexed_surface(MEM_SLOW);
    currentUpdate = updates[0];
    lastCompleteUpdate = NULL;
    Screen_atari = (ULONG *)currentUpdate->data;
    build_palette();
}

/* --- Audio --- */

static int mix_audio(void)
{
    int count = rg_atari_audio_samples;
    if (count <= 0 || !POKEYSND_process_buffer)
        return 0;
    if (count > AUDIO_BUFFER_MAX)
        count = AUDIO_BUFFER_MAX;

    const int16_t *src = (const int16_t *)POKEYSND_process_buffer;

    if (low_pass_filter)
    {
        int32_t lp = low_pass_prev;
        const int32_t factor_a = (60 * 0x10000) / 100;
        const int32_t factor_b = 0x10000 - factor_a;

        for (int i = 0; i < count; i++)
        {
            int32_t raw = (int32_t)src[i];
            lp = ((lp * factor_a) + (raw * factor_b)) >> 16;
            audioBuffer[i].left = (int16_t)lp;
            audioBuffer[i].right = (int16_t)lp;
        }
        low_pass_prev = lp;
    }
    else
    {
        for (int i = 0; i < count; i++)
        {
            int16_t s = src[i];
            audioBuffer[i].left = s;
            audioBuffer[i].right = s;
        }
    }

    return count;
}

/* --- Input --- */

static void clear_input_state(void)
{
    start_held = false;
    start_long_fired = false;
    option_held = false;
    option_long_fired = false;
    rg_atari_port0 = 0xFF;
    rg_atari_trig0 = 1;
    rg_atari_key_code = AKEY_NONE;
    rg_atari_key_shift = 0;
    rg_atari_key_consol = INPUT_CONSOL_NONE;
}

static void update_input(uint32_t joystick)
{
    int stick = INPUT_STICK_CENTRE;
    if (joystick & RG_KEY_UP)    stick &= 0xFE;
    if (joystick & RG_KEY_DOWN)  stick &= 0xFD;
    if (joystick & RG_KEY_LEFT)  stick &= 0xFB;
    if (joystick & RG_KEY_RIGHT) stick &= 0xF7;

    rg_atari_port0 = 0xF0 | stick;
    rg_atari_trig0 = (joystick & RG_KEY_B) ? 0 : 1;
    rg_atari_key_code = AKEY_NONE;
    rg_atari_key_shift = 0;
    rg_atari_key_consol = INPUT_CONSOL_NONE;

    if (Atari800_machine_type == Atari800_MACHINE_5200)
    {
        /* A = 5200 Fire 2 (top button -> Shift/Break line) */
        if (joystick & RG_KEY_A)
            rg_atari_key_shift = 1;

        /* SELECT = 5200 Pause */
        if (joystick & RG_KEY_SELECT)
            rg_atari_key_code = AKEY_5200_PAUSE;

        /* START short press = 5200 Start, hold >= 0.6s = 5200 Reset */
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
                rg_atari_key_code = AKEY_5200_RESET;
            }
        }
        else if (start_held)
        {
            if (!start_long_fired)
            {
                pulse_key_code = AKEY_5200_START;
                pulse_key_frames = 6;
            }
            start_held = false;
            start_long_fired = false;
        }
    }
    else
    {
        /* Atari 800/XL/XE: A = Spacebar, SELECT = Console Select,
           START short = Console Start, START long >= 0.6s = Console Option */
        if (joystick & RG_KEY_A)
            rg_atari_key_code = AKEY_SPACE;

        if (joystick & RG_KEY_SELECT)
            rg_atari_key_consol &= ~INPUT_CONSOL_SELECT;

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
                rg_atari_key_consol &= ~INPUT_CONSOL_OPTION;
            }
        }
        else if (start_held)
        {
            if (!start_long_fired)
            {
                pulse_consol_mask = INPUT_CONSOL_START;
                pulse_consol_frames = 6;
            }
            start_held = false;
            start_long_fired = false;
        }
    }

    /* Apply queued key / console pulses (e.g. from short-START or Keypad menu) */
    if (pulse_key_frames > 0)
    {
        rg_atari_key_code = pulse_key_code;
        pulse_key_frames--;
        if (pulse_key_frames == 0)
            pulse_key_code = AKEY_NONE;
    }

    if (pulse_consol_frames > 0)
    {
        rg_atari_key_consol &= ~pulse_consol_mask;
        pulse_consol_frames--;
        if (pulse_consol_frames == 0)
            pulse_consol_mask = 0;
    }
}

/* --- ROM / File Loading & Machine Detection --- */

static bool is_cart_5200_type(int type)
{
    switch (type)
    {
        case CARTRIDGE_5200_32:
        case CARTRIDGE_5200_EE_16:
        case CARTRIDGE_5200_40:
        case CARTRIDGE_5200_NS_16:
        case CARTRIDGE_5200_8:
        case CARTRIDGE_5200_4:
        case CARTRIDGE_5200_40_ALT:
        case CARTRIDGE_5200_SUPER_64:
        case CARTRIDGE_5200_SUPER_128:
        case CARTRIDGE_5200_SUPER_256:
        case CARTRIDGE_5200_SUPER_512:
            return true;
        default:
            return false;
    }
}

static bool path_suggests_5200(const char *path)
{
    if (app && app->configNs &&
        (strcasecmp(app->configNs, "a52") == 0 ||
         strcasecmp(app->configNs, "a5200") == 0 ||
         strcasecmp(app->configNs, "5200") == 0))
        return true;
    if (rg_extension_match(path, "a52"))
        return true;
    if (strstr(path, "/a5200/") || strstr(path, "/5200/") ||
        strstr(path, "/A5200/") || strstr(path, "/a52/"))
        return true;
    return false;
}

static bool looks_like_xex(const uint8_t *data, size_t size)
{
    if (size < 7 || data[0] != 0xFF || data[1] != 0xFF)
        return false;
    /* Standard Atari DOS binary load header: FF FF startLo startHi endLo endHi.
       Reject exact power-of-two raw 5200 cart sizes whose first segment doesn't match. */
    uint16_t start = (uint16_t)(data[2] | (data[3] << 8));
    uint16_t end   = (uint16_t)(data[4] | (data[5] << 8));
    if (end < start)
        return false;
    size_t seg_len = (size_t)(end - start) + 1;
    return (6 + seg_len) <= size;
}

static bool extract_zip_if_needed(const char *src_path, char *out_path, size_t out_size)
{
    if (!rg_extension_match(src_path, "zip"))
    {
        snprintf(out_path, out_size, "%s", src_path);
        active_rom_is_temp = false;
        return true;
    }

    void *data = NULL;
    size_t size = 0;
    if (!rg_storage_unzip_file(src_path, NULL, &data, &size, 0))
    {
        RG_LOGE("Failed to unzip ROM: %s", src_path);
        return false;
    }

    const uint8_t *bytes = (const uint8_t *)data;
    ULONG crc = ~CRC32_Update(0xFFFFFFFF, bytes, (unsigned int)size);

    /* Infer extension by unambiguous file magic FIRST (ATR/ATX/CAS/CART),
       then CRC database (so 5200 ROMs starting with 0xFF 0xFF like Mario Bros.
       and Pac-Man stay .a52), then valid XEX header, then folder/path hint. */
    const char *ext = "bin";
    if (size >= 16 && memcmp(bytes, "CART", 4) == 0)
        ext = "car";
    else if (size >= 16 && bytes[0] == 0x96 && bytes[1] == 0x02)
        ext = "atr";
    else if (size >= 4 && memcmp(bytes, "AT8X", 4) == 0)
        ext = "atx";
    else if (size >= 4 && memcmp(bytes, "FUJI", 4) == 0)
        ext = "cas";
    else if (is_5200_cart(crc))
        ext = "a52";
    else if (is_800_cart(crc))
        ext = "rom";
    else if (looks_like_xex(bytes, size))
        ext = "xex";
    else if (path_suggests_5200(src_path))
        ext = "a52";

    rg_storage_mkdir(RG_BASE_PATH_CACHE);
    snprintf(out_path, out_size, "%s/atari800_rom.%s", RG_BASE_PATH_CACHE, ext);

    bool ok = rg_storage_write_file(out_path, data, size, 0);
    free(data);
    if (!ok)
    {
        RG_LOGE("Failed to write extracted ROM to %s", out_path);
        return false;
    }

    active_rom_is_temp = true;
    return true;
}

static int detect_machine_for_file(const char *filepath, ULONG *out_crc, size_t *out_size)
{
    struct stat st;
    size_t fsize = 0;
    if (stat(filepath, &st) == 0)
        fsize = (size_t)st.st_size;
    if (out_size)
        *out_size = fsize;

    FILE *f = fopen(filepath, "rb");
    if (!f)
        return Atari800_MACHINE_5200;

    uint8_t hdr[16] = {0};
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    rewind(f);

    ULONG crc = 0;
    CRC32_FromFile(f, &crc);
    fclose(f);
    if (out_crc)
        *out_crc = crc;

    /* 1. CART header: check explicit cartridge type */
    if (n >= 8 && memcmp(hdr, "CART", 4) == 0)
    {
        int ctype = (hdr[4] << 24) | (hdr[5] << 16) | (hdr[6] << 8) | hdr[7];
        return is_cart_5200_type(ctype) ? Atari800_MACHINE_5200 : Atari800_MACHINE_XLXE;
    }

    /* 2. Disk / executable / tape formats NEVER exist on Atari 5200 -> always 800/XL/XE,
       even when launched from the shared /roms/a52 folder. */
    if ((n >= 2 && hdr[0] == 0x96 && hdr[1] == 0x02) ||
        (n >= 4 && memcmp(hdr, "AT8X", 4) == 0) ||
        (n >= 4 && memcmp(hdr, "FUJI", 4) == 0) ||
        rg_extension_match(filepath, "xex") || rg_extension_match(filepath, "exe") ||
        rg_extension_match(filepath, "com") || rg_extension_match(filepath, "atr") ||
        rg_extension_match(filepath, "xfd") || rg_extension_match(filepath, "cas") ||
        rg_extension_match(filepath, "atx"))
    {
        return Atari800_MACHINE_XLXE;
    }

    /* 3. CRC database lookup (distinguishes 5200 vs 800 raw cartridges) */
    if (is_5200_cart(crc))
        return Atari800_MACHINE_5200;
    if (is_800_cart(crc))
        return Atari800_MACHINE_XLXE;

    /* 4. Extension, folder, or launcher namespace fallback */
    if (path_suggests_5200(filepath) || path_suggests_5200(app->romPath))
        return Atari800_MACHINE_5200;

    /* 5. Default for unknown .bin/.rom */
    return (fsize <= 40960) ? Atari800_MACHINE_5200 : Atari800_MACHINE_XLXE;
}

static bool load_atari_content(const char *filepath)
{
    ULONG crc = 0;
    size_t fsize = 0;
    int machine = detect_machine_for_file(filepath, &crc, &fsize);

    Atari800_SetMachineType(machine);
    if (machine == Atari800_MACHINE_5200)
    {
        MEMORY_ram_size = 16;
        Atari800_builtin_basic = FALSE;
    }
    else
    {
        MEMORY_ram_size = 128;
        Atari800_builtin_basic = TRUE;
        Atari800_disable_basic = TRUE;
    }

    if (!Atari800_InitialiseMachine())
    {
        RG_LOGE("Atari800_InitialiseMachine failed for machine=%d", machine);
        return false;
    }

    int res = AFILE_OpenFile(filepath, TRUE, 1, FALSE);
    if (res == AFILE_ERROR)
    {
        RG_LOGE("AFILE_OpenFile failed for %s", filepath);
        return false;
    }

    /* Raw ROM image with ambiguous cartridge type: resolve via CRC DB / size */
    if ((res & 0xFF) == AFILE_ROM && CARTRIDGE_main.type == CARTRIDGE_UNKNOWN)
    {
        int ctype;
        if (machine == Atari800_MACHINE_5200)
            ctype = get_5200_cart_atari800_type(crc, (int)fsize);
        else
            ctype = get_800_cart_atari800_type(crc, (int)fsize);

        if (ctype == CARTRIDGE_NONE)
            ctype = (machine == Atari800_MACHINE_5200) ? CARTRIDGE_5200_32 : CARTRIDGE_STD_8;

        RG_LOGI("Resolved raw cart CRC=0x%08X size=%u -> type=%d", (unsigned)crc, (unsigned)fsize, ctype);
        CARTRIDGE_SetTypeAutoReboot(&CARTRIDGE_main, ctype);
    }

    return true;
}

/* --- Retro-Go Handlers --- */

static bool save_state_handler(const char *filename)
{
    return StateSav_SaveAtariState(filename, "wb", FALSE) != 0;
}

static bool load_state_handler(const char *filename)
{
    if (!StateSav_ReadAtariState(filename, "rb"))
        return false;
    low_pass_prev = 0;
    build_palette();
    return true;
}

static bool reset_handler(bool hard)
{
    if (hard)
        Atari800_Coldstart();
    else
        Atari800_Warmstart();
    build_palette();
    return true;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    rg_surface_t *src = lastCompleteUpdate ? lastCompleteUpdate : currentUpdate;
    return rg_surface_save_image_file(src, filename, width, height);
}

static bool filename_suggests_pal(const char *path)
{
    if (!path)
        return false;
    static const char * const tags[] = {
        "(PAL)", "[PAL]", "(Europe)", "(E)", "(UK)", "(Germany)",
        "(France)", "(Poland)", "(Spain)", "(Italy)", "(Sweden)", "(Netherlands)",
    };
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
    {
        if (strcasestr(path, tags[i]))
            return true;
    }
    return false;
}

static bool effective_is_pal(void)
{
    if (Atari800_machine_type == Atari800_MACHINE_5200)
        return false;
    if (tv_mode_pref == 1)
        return false;
    if (tv_mode_pref == 2)
        return true;
    return auto_detected_pal;
}

static void apply_tv_mode(void)
{
    bool is_pal = effective_is_pal();
    int mode = is_pal ? Atari800_TV_PAL : Atari800_TV_NTSC;
    Atari800_SetTVMode(mode);
    Colours_SetVideoSystem(mode);
    Sound_Setup();
    rg_system_set_tick_rate(is_pal ? 50 : 60);
    build_palette();
}

static int map_5200_char_to_akey(int ch)
{
    switch (ch)
    {
        case '0': return AKEY_5200_0;
        case '1': return AKEY_5200_1;
        case '2': return AKEY_5200_2;
        case '3': return AKEY_5200_3;
        case '4': return AKEY_5200_4;
        case '5': return AKEY_5200_5;
        case '6': return AKEY_5200_6;
        case '7': return AKEY_5200_7;
        case '8': return AKEY_5200_8;
        case '9': return AKEY_5200_9;
        case '*': return AKEY_5200_ASTERISK;
        case '#': return AKEY_5200_HASH;
        default:  return AKEY_NONE;
    }
}

static int map_800_char_to_akey(int ch)
{
    static const int letter_map[26] = {
        AKEY_a, AKEY_b, AKEY_c, AKEY_d, AKEY_e, AKEY_f, AKEY_g,
        AKEY_h, AKEY_i, AKEY_j, AKEY_k, AKEY_l, AKEY_m, AKEY_n,
        AKEY_o, AKEY_p, AKEY_q, AKEY_r, AKEY_s, AKEY_t, AKEY_u,
        AKEY_v, AKEY_w, AKEY_x, AKEY_y, AKEY_z,
    };
    static const int digit_map[10] = {
        AKEY_0, AKEY_1, AKEY_2, AKEY_3, AKEY_4,
        AKEY_5, AKEY_6, AKEY_7, AKEY_8, AKEY_9,
    };
    if (ch >= 'a' && ch <= 'z') return letter_map[ch - 'a'];
    if (ch >= 'A' && ch <= 'Z') return letter_map[ch - 'A'];
    if (ch >= '0' && ch <= '9') return digit_map[ch - '0'];
    switch (ch)
    {
        case ' ': return AKEY_SPACE;
        case '.': return AKEY_FULLSTOP;
        case '<': return AKEY_ESCAPE;
        case '>': return AKEY_RETURN;
        default:  return AKEY_NONE;
    }
}

static bool open_virtual_keyboard(void)
{
    rg_audio_set_mute(true);
    int ch;
    int key;
    if (Atari800_machine_type == Atari800_MACHINE_5200)
    {
        ch = rg_gui_input_char(&atari5200_keypad);
        key = map_5200_char_to_akey(ch);
    }
    else
    {
        ch = rg_gui_input_char(&atari800_keyboard);
        key = map_800_char_to_akey(ch);
    }
    rg_audio_set_mute(false);
    rg_input_wait_for_key(RG_KEY_ALL, false, 1000);

    if (key != AKEY_NONE)
    {
        pulse_key_code = key;
        pulse_key_frames = 8;
        return true;
    }
    return false;
}

static rg_gui_event_t keypad_5200_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        if (open_virtual_keyboard())
            return RG_DIALOG_CANCEL;
    }
    return RG_DIALOG_VOID;
}

static rg_gui_event_t keys_800_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        if (open_virtual_keyboard())
            return RG_DIALOG_CANCEL;
    }
    return RG_DIALOG_VOID;
}

static rg_gui_event_t tv_mode_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV)
    {
        tv_mode_pref = (tv_mode_pref + 2) % 3;
        rg_settings_set_number(NS_APP, SETTING_TV_MODE, tv_mode_pref);
        apply_tv_mode();
    }
    else if (event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        tv_mode_pref = (tv_mode_pref + 1) % 3;
        rg_settings_set_number(NS_APP, SETTING_TV_MODE, tv_mode_pref);
        apply_tv_mode();
    }
    if (tv_mode_pref == 0)
        strcpy(option->value, auto_detected_pal ? "Auto (PAL)" : "Auto (NTSC)");
    else if (tv_mode_pref == 1)
        strcpy(option->value, "NTSC 60Hz");
    else
        strcpy(option->value, "PAL 50Hz");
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
    if (Atari800_machine_type == Atari800_MACHINE_5200)
    {
        *options++ = (rg_gui_option_t){0, "5200 Keypad", "Open", RG_DIALOG_FLAG_NORMAL, &keypad_5200_cb};
    }
    else
    {
        *options++ = (rg_gui_option_t){0, "Keyboard",  "Open", RG_DIALOG_FLAG_NORMAL, &keys_800_cb};
        *options++ = (rg_gui_option_t){0, "TV System", "-",    RG_DIALOG_FLAG_NORMAL, &tv_mode_cb};
    }

    *options++ = (rg_gui_option_t){0, "Audio LPF", "-", RG_DIALOG_FLAG_NORMAL, &low_pass_cb};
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
        Atari800_Exit(FALSE);
        if (active_rom_is_temp && active_rom_path[0])
            remove(active_rom_path);
    }
}

/* --- Main Entry Point --- */

void app_main(void)
{
    app = rg_system_init(&(const rg_config_t){
        .sampleRate = AUDIO_RATE,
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

    low_pass_filter = (int)rg_settings_get_number(NS_APP, SETTING_LOW_PASS, 0);
    tv_mode_pref    = (int)rg_settings_get_number(NS_APP, SETTING_TV_MODE, 0);
    if (tv_mode_pref < 0 || tv_mode_pref > 2)
        tv_mode_pref = 0;
    auto_detected_pal = filename_suggests_pal(app->romPath);

    /* Allocate primary 75KB video surface first (fits in the ~115KB DRAM0 block),
       then 64KB MEMORY_mem in the remaining internal DRAM block so BOTH hot
       buffers stay in internal RAM. */
    init_video_surfaces();
    MEMORY_AllocColdBuffers();
    audioBuffer = rg_alloc(AUDIO_BUFFER_MAX * sizeof(rg_audio_frame_t), MEM_FAST);
    rg_atari_palette_cb = build_palette;

    /* Configure audio before core init */
    POKEYSND_enable_new_pokey = FALSE;
    POKEYSND_stereo_enabled = FALSE;
    POKEYSND_bienias_fix = FALSE;
    Sound_desired.freq = AUDIO_RATE;
    Sound_desired.sample_size = 2;
    Sound_desired.channels = 1;
    Screen_show_disk_led = FALSE;
    Screen_show_atari_speed = FALSE;
    Screen_show_sector_counter = FALSE;

    char arg0[] = "atari800";
    char arg1[] = "-no-autosave-config";
    char *argv[] = {arg0, arg1, NULL};
    int argc = 2;

    if (!Atari800_Initialise(&argc, argv))
        RG_PANIC("Atari800_Initialise failed");

    /* Scan Retro-Go BIOS folder for optional real Atari OS/5200/BASIC/XEGame ROMs
       (falls back to built-in Altirra OS). Pass only_if_not_set=FALSE because
       Atari800_Initialise() already called SYSROM_SetDefaults(). */
    SYSROM_FindInDir(RG_BASE_PATH_BIOS, FALSE);

    if (!extract_zip_if_needed(app->romPath, active_rom_path, sizeof(active_rom_path)))
        RG_PANIC("Failed to open ROM file");

    if (!load_atari_content(active_rom_path))
        RG_PANIC("Failed to load Atari ROM");

    apply_tv_mode();
    app->frameskip = 0;

    int chosen_os = -1, chosen_basic = -1, chosen_xegame = -1;
    SYSROM_ChooseROMs(Atari800_machine_type, MEMORY_ram_size, Atari800_tv_mode,
                      &chosen_os, &chosen_basic, &chosen_xegame);
    const char *os_desc = "AltirraOS (built-in)";
    if (chosen_os >= 0 && SYSROM_roms[chosen_os].filename && SYSROM_roms[chosen_os].filename[0])
    {
        const char *slash = strrchr(SYSROM_roms[chosen_os].filename, '/');
        os_desc = slash ? (slash + 1) : SYSROM_roms[chosen_os].filename;
    }

    RG_LOGI("Atari800 ready: machine=%d (%s), OS=%s, TV=%s, audio=%d Hz, cart_type=%d",
            Atari800_machine_type,
            Atari800_machine_type == Atari800_MACHINE_5200 ? "5200" : "800/XL/XE",
            os_desc,
            effective_is_pal() ? "PAL" : "NTSC",
            AUDIO_RATE,
            CARTRIDGE_main.type);

    if (app->bootFlags & RG_BOOT_RESUME)
        rg_emu_load_state(app->saveSlot);

    uint32_t skipFrames = 0;

    while (true)
    {
        uint32_t joystick = rg_input_read_gamepad();
        if (joystick & RG_KEY_MENU)
        {
            clear_input_state();
            rg_gui_game_menu();
            continue;
        }

        /* Short press OPTION = Retro-Go Options menu,
           Long press OPTION (>= 0.5s) = Virtual 5200 Keypad / 800 Keyboard straight back to game */
        if (joystick & RG_KEY_OPTION)
        {
            if (!option_held)
            {
                option_held = true;
                option_long_fired = false;
                option_press_time = rg_system_timer();
            }
            else if (!option_long_fired && (rg_system_timer() - option_press_time) >= 500000)
            {
                option_long_fired = true;
                clear_input_state();
                open_virtual_keyboard();
                if (lastCompleteUpdate)
                    rg_display_submit(lastCompleteUpdate, 0);
                continue;
            }
        }
        else if (option_held)
        {
            bool was_long = option_long_fired;
            option_held = false;
            option_long_fired = false;
            if (!was_long)
            {
                clear_input_state();
                rg_gui_options_menu();
                continue;
            }
        }

        const int64_t startTime = rg_system_timer();
        const bool drawFrame = (skipFrames == 0);

        update_input(joystick);
        INPUT_key_code = PLATFORM_Keyboard();
        Screen_atari = (ULONG *)currentUpdate->data;

        /* Control ANTIC rendering vs skip via Atari800_refresh_rate:
           1 always renders and resets refresh_counter=0; 100 skips rendering. */
        Atari800_refresh_rate = drawFrame ? 1 : 100;
        Atari800_Frame();

        const int audio_count = mix_audio();

        uint32_t disp_wait_us = 0;
        bool display_late = false;
        if (drawFrame && Atari800_display_screen)
        {
            display_late = rg_display_is_busy();
            const int64_t beforeDisp = rg_system_timer();
            rg_display_submit(currentUpdate, 0);
            disp_wait_us = (uint32_t)(rg_system_timer() - beforeDisp);
            lastCompleteUpdate = currentUpdate;
            currentUpdate = updates[currentUpdate == updates[0]];
        }

        const uint32_t total_us = (uint32_t)(rg_system_timer() - startTime);

        /* Per Retro-Go timing contract: exclude display-queue wait when total frame
           time is within budget so normal LCD DMA wait doesn't falsely inflate BUSY%
           and trigger unnecessary frameskip; charge full total_us when over budget. */
        const uint32_t busy_us = (total_us <= app->frameTime) ? (total_us - disp_wait_us) : total_us;

        rg_system_tick(busy_us);

        if (skipFrames == 0)
        {
            if (app->frameskip > 0)
                skipFrames = app->frameskip;
            else if (total_us > (app->frameTime + 1000) || display_late)
                skipFrames = 1;
        }
        else
        {
            skipFrames--;
        }

        /* Blocking audio submission paces the loop to real time */
        if (audio_count > 0)
            rg_audio_submit(audioBuffer, audio_count);
    }
}
