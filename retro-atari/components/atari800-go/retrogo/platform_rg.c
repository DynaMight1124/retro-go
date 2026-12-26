#include "config.h"
#include "platform_rg.h"
#include "atari.h"
#include "akey.h"
#include "input.h"
#include "platform.h"
#include "pokeysnd.h"
#include "sound.h"
#include "log.h"
#include "ui.h"

#include <rg_system.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Input state driven by main.c */
int rg_atari_port0 = 0xFF;
int rg_atari_trig0 = 1;
int rg_atari_key_code = AKEY_NONE;
int rg_atari_key_shift = 0;
int rg_atari_key_consol = INPUT_CONSOL_NONE;
int rg_atari_pot_x = 114;
int rg_atari_pot_y = 114;
int rg_atari_audio_samples = 0;
int rg_atari_fb_width = 320;
int rg_atari_fb_xoff = 32;
int rg_atari_fb_stride = 320;
rg_atari_palette_cb_t rg_atari_palette_cb = NULL;

/* --- Logging (replaces atari800/src/log.c which had an 8KB stack buffer) --- */

void Log_print(const char *format, ...)
{
    char buf[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    RG_LOGI("atari800: %s", buf);
}

void Log_flushlog(void)
{
}

/* --- Stub for mzpokeysnd (we use fast Ron Fries pokeysnd.c) --- */

int MZPOKEYSND_Init(ULONG freq17, int playback_freq, UBYTE num_pokeys, int flags, int quality)
{
    (void)freq17;
    (void)playback_freq;
    (void)num_pokeys;
    (void)flags;
    (void)quality;
    return 0;
}

/* --- Minimal UI stubs (Retro-Go provides the GUI menus) --- */

int UI_is_active = FALSE;
int UI_alt_function = -1;
int UI_show_hidden_files = FALSE;
int UI_n_atari_files_dir = 0;
int UI_n_saved_files_dir = 0;
char UI_atari_files_dir[UI_MAX_DIRECTORIES][FILENAME_MAX];
char UI_saved_files_dir[UI_MAX_DIRECTORIES][FILENAME_MAX];

int UI_Initialise(int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    return TRUE;
}

void UI_Run(void)
{
}

int UI_SelectCartType(int k)
{
    (void)k;
    return 0;
}

/* --- Minimal Acid800 stubs (acidtest.c excluded to save 18KB DRAM) --- */

int ACIDTEST_enabled = FALSE;

void ACIDTEST_Init(const char *filename)
{
    (void)filename;
}

void ACIDTEST_Frame(void)
{
}

/* --- Minimal Monitor stubs (monitor.c excluded for flash/RAM savings) --- */

int MONITOR_Initialise(int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    return TRUE;
}

void MONITOR_Exit(void)
{
}

int MONITOR_Run(void)
{
    return FALSE;
}

/* --- Lean Sound interface (replaces atari800/src/sound.c) --- */

int Sound_enabled = TRUE;
unsigned int Sound_latency = 20;

Sound_setup_t Sound_desired = {
    .freq = 22050,
    .sample_size = 2,
    .channels = 1,
    .buffer_ms = 0,
    .buffer_frames = 0,
};

Sound_setup_t Sound_out = {
    .freq = 22050,
    .sample_size = 2,
    .channels = 1,
    .buffer_ms = 0,
    .buffer_frames = 0,
};

int Sound_ReadConfig(char *option, char *ptr)
{
    (void)option;
    (void)ptr;
    return FALSE;
}

void Sound_WriteConfig(FILE *fp)
{
    (void)fp;
}

int Sound_Initialise(int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    return TRUE;
}

int Sound_Setup(void)
{
    POKEYSND_enable_new_pokey = FALSE;
    POKEYSND_stereo_enabled = FALSE;
    Sound_out = Sound_desired;
    POKEYSND_Init(POKEYSND_FREQ_17_EXACT, Sound_out.freq, 1, POKEYSND_BIT16);
    Sound_enabled = TRUE;
    return TRUE;
}

void Sound_Exit(void)
{
    Sound_enabled = FALSE;
}

void Sound_Pause(void)
{
}

void Sound_Continue(void)
{
}

void Sound_Update(void)
{
    if (Sound_enabled)
        rg_atari_audio_samples = POKEYSND_UpdateProcessBuffer();
    else
        rg_atari_audio_samples = 0;
}

void Sound_SetLatency(unsigned int latency)
{
    Sound_latency = latency;
}

double Sound_AdjustSpeed(void)
{
    return 1.0;
}

unsigned int Sound_NextPow2(unsigned int num)
{
    unsigned int p = 1;
    while (p < num)
        p <<= 1;
    return p;
}

/* --- Platform interface --- */

extern void MEMORY_AllocColdBuffers(void);

int PLATFORM_Initialise(int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    MEMORY_AllocColdBuffers();
    return TRUE;
}

int PLATFORM_Exit(int run_monitor)
{
    if (run_monitor)
    {
        RG_LOGW("Atari800 monitor trap intercepted (avoiding abort)");
        return TRUE;
    }
    return FALSE;
}

int PLATFORM_Keyboard(void)
{
    INPUT_key_shift = rg_atari_key_shift;
    INPUT_key_consol = rg_atari_key_consol;
    return rg_atari_key_code;
}

void PLATFORM_DisplayScreen(void)
{
}

int PLATFORM_PORT(int num)
{
    if (num == 0)
        return rg_atari_port0;
    return 0xFF;
}

int PLATFORM_TRIG(int num)
{
    if (num == 0)
        return rg_atari_trig0;
    return 1;
}

void PLATFORM_PaletteUpdate(void)
{
    if (rg_atari_palette_cb)
        rg_atari_palette_cb();
}

void PLATFORM_Sleep(double s)
{
    (void)s;
}

double PLATFORM_Time(void)
{
    return (double)rg_system_timer() / 1000000.0;
}
