#include <string.h>

#include "harness/audio.h"
#include "rg_display.h"
#include "rg_audio.h"
#include "rg_gui.h"
#include "rg_input.h"
#include "rg_surface.h"
#include "rg_system.h"
#include "rg_platform.h"
#include "carma_profile.h"
#include "pc-dos/scancodes.h"

static rg_surface_t *surface;
static uint16_t palette[256];
static bool frame_ready;
static void (*key_handler)(void);

static int64_t speed_wall_anchor_us, speed_game_anchor_us;
static unsigned speed_percent = 100;

static int64_t game_clock_us(int64_t now)
{
    return speed_game_anchor_us + (now - speed_wall_anchor_us) * speed_percent / 100;
}

void carma_service_menu(void)
{
    static int64_t previous_tick;
    int64_t now = rg_system_timer();
    if (now - previous_tick >= rg_system_get_app()->frameTime) {
        previous_tick = now;
        rg_system_tick(0);
        rg_task_delay(1);
    }
}

static void wait_for_display(void)
{
    while (rg_display_is_busy())
        rg_task_yield();
}

static void destroy_window(void)
{
    if (surface) {
        wait_for_display();
        rg_surface_free(surface);
        surface = NULL;
    }
    frame_ready = false;
}

static void create_window(const char *title, int width, int height, tHarness_window_type type)
{
    if (type != eWindow_type_software)
        RG_PANIC("Carmageddon requires software rendering");
    destroy_window();
    surface = rg_surface_create(width, height, RG_PIXEL_PAL565_LE, MEM_SLOW | MEM_NOPANIC);
    if (!surface)
        RG_PANIC("Could not allocate Carmageddon display surface");
}

static void submit_frame(void)
{
    memcpy(surface->palette, palette, sizeof(palette));
    rg_display_submit(surface, 0);
}

bool carma_screenshot(const char *filename, int width, int height)
{
    return frame_ready && rg_surface_save_image_file(surface, filename, width, height);
}

void carma_display_event(int event, void *data)
{
    if (event == RG_EVENT_SPEEDUP) {
        int64_t now = rg_system_timer();
        speed_game_anchor_us = game_clock_us(now);
        speed_wall_anchor_us = now;
        speed_percent = (unsigned)(rg_system_get_app_speed() * 100.0f + 0.5f);
    }
    if (event == RG_EVENT_SHUTDOWN)
        AudioBackend_UnInit();
    if (event == RG_EVENT_REDRAW && frame_ready) {
        wait_for_display();
        submit_frame();
    }
}

// Sample from both keyboard polling and the outer game loop. Only open
// Retro-Go at the outer safe point, never inside the engine's key handler.
static int64_t menu_start, escape_until;
static bool menu_held, menu_long, menu_pending, option_down;

static void sample_menu(uint32_t buttons, int64_t now)
{
    bool down = (buttons & RG_KEY_MENU) != 0;
    if (down && !menu_held) {
        menu_start = now;
        menu_long = false;
        escape_until = 0;
    }
    if (menu_held && !menu_long && now - menu_start >= 500000) {
        menu_long = true;
        menu_pending = true;
    }
    if (!down && menu_held && !menu_long)
        escape_until = now + 120000;
    menu_held = down;
}

bool carma_compact_race_menu(void)
{
    const rg_gui_option_t options[] = {
        {1, "Resume race", NULL, RG_DIALOG_FLAG_NORMAL, NULL},
        {2, "Return to main menu", NULL, RG_DIALOG_FLAG_NORMAL, NULL},
        RG_DIALOG_END,
    };
    bool muted = rg_audio_get_mute();
    rg_audio_set_mute(true);
    intptr_t selection = rg_gui_dialog("Carmageddon", options, 0);
    rg_audio_set_mute(muted);
    return selection == 2;
}

int carma_poll_retro_go_menu(void)
{
    uint32_t buttons = rg_input_read_gamepad();
    int64_t start = rg_system_timer();
    sample_menu(buttons, start);
    bool options = (buttons & RG_KEY_OPTION) && !option_down;
    option_down = (buttons & RG_KEY_OPTION) != 0;
    if (!menu_pending && !options)
        return 0;

    int64_t game_start = game_clock_us(start);
    bool game_menu = menu_pending;
    menu_pending = false;
    escape_until = 0;
    if (game_menu) {
        extern void carma_finish_menu(void);
        rg_gui_game_menu();
        carma_finish_menu();
    }
    else
        rg_gui_options_menu();
    // Swallow the key that closed the dialog, including a held Menu.
    buttons = rg_input_read_gamepad();
    menu_long = menu_held = (buttons & RG_KEY_MENU) != 0;
    option_down = (buttons & RG_KEY_OPTION) != 0;
    return (int)((game_clock_us(rg_system_timer()) - game_start) / 1000);
}

static void swap(br_pixelmap *frame)
{
    if (!surface || !frame || !frame->pixels || frame->type != BR_PMT_INDEX_8
        || frame->width != surface->width || frame->height != surface->height)
        return;
    int64_t profile_start = carma_profile_begin_present();
    if (rg_display_is_busy()) {
        carma_profile_drop_present();
        carma_profile_end_present(profile_start);
        return;
    }

    // BRender retains ownership of its framebuffer and may update it on return.
    const uint8_t *pixels = frame->pixels;
    uint8_t *destination = surface->data;
    int64_t copy_start = profile_start ? rg_system_timer() : 0;
    for (int y = 0; y < surface->height; y++) {
        memcpy(destination, pixels, surface->width);
        destination += surface->stride;
        pixels += frame->row_bytes;
    }
    carma_profile_end_copy(copy_start);
    frame_ready = true;
    submit_frame();
    carma_profile_end_present(profile_start);
}

static void palette_changed(br_colour entries[256])
{
    int64_t profile_start = carma_profile_begin_present();
    for (size_t i = 0; i < 256; i++) {
        br_colour colour = entries[i];
        palette[i] = ((BR_RED(colour) >> 3) << 11)
                   | ((BR_GRN(colour) >> 2) << 5)
                   | (BR_BLU(colour) >> 3);
    }
    if (frame_ready) {
        int64_t wait_start = carma_profile_begin_present();
        wait_for_display();
        carma_profile_end_display_wait(wait_start);
        submit_frame();
    }
    carma_profile_end_present(profile_start);
}

static void set_key_handler(void (*handler)(void))
{
    key_handler = handler;
}

static void process_window_messages(void)
{
    if (key_handler)
        key_handler();
}

static void get_keyboard_state(br_uint_32 *buffer)
{
    static const struct {
        uint32_t button;
        uint8_t scancode;
    } keys[] = {
        {RG_KEY_UP, SCANCODE_UP},
        {RG_KEY_DOWN, SCANCODE_DOWN},
        {RG_KEY_LEFT, SCANCODE_LEFT},
        {RG_KEY_RIGHT, SCANCODE_RIGHT},
        {RG_KEY_A, SCANCODE_RETURN},
        {RG_KEY_START, SCANCODE_RETURN},
        {RG_KEY_B, SCANCODE_SPACE},
        {RG_KEY_MENU, SCANCODE_ESCAPE},
    };
    uint32_t pressed = rg_input_read_gamepad();
    int64_t now = rg_system_timer();
    sample_menu(pressed, now);
    pressed &= ~RG_KEY_MENU;
    if (now < escape_until)
        pressed |= RG_KEY_MENU;
    memset(buffer, 0, 8 * sizeof(*buffer));
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        uint8_t code = keys[i].scancode;
        if (pressed & keys[i].button)
            buffer[code >> 5] |= UINT32_C(1) << (code & 31);
    }
}

static int no_mouse(int *x, int *y)
{
    *x = 0;
    *y = 0;
    return 0;
}

static br_uint_32 get_ticks(void)
{
    return (br_uint_32)(game_clock_us(rg_system_timer()) / 1000);
}

static void sleep_ms(br_uint_32 milliseconds)
{
    rg_task_delay(milliseconds);
}

static int show_error(char *title, char *message)
{
    RG_LOGE("%s: %s", title, message);
    return 0;
}

static int platform_init(tHarness_platform *platform)
{
    *platform = (tHarness_platform) {
        .GetMouseButtons = no_mouse,
        .GetMousePosition = no_mouse,
        .DestroyWindow = destroy_window,
        .ProcessWindowMessages = process_window_messages,
        .SetKeyHandler = set_key_handler,
        .GetKeyboardState = get_keyboard_state,
        .Sleep = sleep_ms,
        .GetTicks = get_ticks,
        .ShowErrorMessage = show_error,
        .CreateWindow_ = create_window,
        .Swap = swap,
        .PaletteChanged = palette_changed,
    };
    return 0;
}

const tPlatform_bootstrap carma_retro_go_platform = {
    .name = "retro-go",
    .description = "Retro-Go indexed display and gamepad",
    .capabilities = ePlatform_cap_software,
    .init = platform_init,
};
