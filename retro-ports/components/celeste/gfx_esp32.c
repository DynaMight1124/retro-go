#include "gfx.h"
#include "sprites.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <rg_system.h>
#include <rg_utils.h>

int SCREEN_W = 256;
int SCREEN_H = 150;

#if RG_SCREEN_PIXEL_FORMAT == 0
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_BE
#else
#define FB_PIXEL_FORMAT RG_PIXEL_PAL565_LE
#endif

/* Retro-Go's display queue has depth one, so two complete surfaces are enough. */
static rg_surface_t *fb_surfaces[2] = {NULL, NULL};
static int current_fb_idx = 0;
static rg_surface_t *fb_surface = NULL;
static rg_surface_t *last_complete_surface = NULL;

/* Input state */
static uint32_t keys_held = 0;
static uint32_t keys_prev = 0;

/* PICO-8 palette in host-order RGB565. */
static const uint16_t pico8_palette[16] = {
    0x0000,  /* 0  black */
    0x194A,  /* 1  dark blue */
    0x792A,  /* 2  purple */
    0x0429,  /* 3  green */
    0xAB49,  /* 4  brown */
    0x5AEB,  /* 5  dark grey */
    0xC618,  /* 6  light grey */
    0xFFDF,  /* 7  white */
    0xF809,  /* 8  red */
    0xFD20,  /* 9  orange */
    0xFFE4,  /* 10 yellow */
    0x07E4,  /* 11 bright green */
    0x2D7F,  /* 12 blue */
    0x83B3,  /* 13 lavender */
    0xFBB5,  /* 14 pink */
    0xFE75,  /* 15 peach */
};

/* Palette remap table (for palette swapping like PICO-8's pal()) */
static uint8_t pal_remap[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
static bool pal_remapped = false;

/* Simple 3x5 digit bitmaps for number display */
static const uint8_t digit_bitmaps[10][5] = {
    {0x7,0x5,0x5,0x5,0x7}, /* 0 */
    {0x2,0x2,0x2,0x2,0x2}, /* 1 */
    {0x7,0x1,0x7,0x4,0x7}, /* 2 */
    {0x7,0x1,0x7,0x1,0x7}, /* 3 */
    {0x5,0x5,0x7,0x1,0x1}, /* 4 */
    {0x7,0x4,0x7,0x1,0x7}, /* 5 */
    {0x7,0x4,0x7,0x5,0x7}, /* 6 */
    {0x7,0x1,0x1,0x1,0x1}, /* 7 */
    {0x7,0x5,0x7,0x5,0x7}, /* 8 */
    {0x7,0x5,0x7,0x1,0x7}, /* 9 */
};

/* 3x5 letter bitmaps for text display (A-Z, plus common punctuation) */
static const uint8_t letter_bitmaps[34][5] = {
    {0x2,0x5,0x7,0x5,0x5}, /* A */
    {0x6,0x5,0x6,0x5,0x6}, /* B */
    {0x3,0x4,0x4,0x4,0x3}, /* C */
    {0x6,0x5,0x5,0x5,0x6}, /* D */
    {0x7,0x4,0x6,0x4,0x7}, /* E */
    {0x7,0x4,0x6,0x4,0x4}, /* F */
    {0x3,0x4,0x5,0x5,0x3}, /* G */
    {0x5,0x5,0x7,0x5,0x5}, /* H */
    {0x7,0x2,0x2,0x2,0x7}, /* I */
    {0x1,0x1,0x1,0x5,0x2}, /* J */
    {0x5,0x5,0x6,0x5,0x5}, /* K */
    {0x4,0x4,0x4,0x4,0x7}, /* L */
    {0x5,0x7,0x7,0x5,0x5}, /* M */
    {0x5,0x7,0x7,0x7,0x5}, /* N */
    {0x2,0x5,0x5,0x5,0x2}, /* O */
    {0x6,0x5,0x6,0x4,0x4}, /* P */
    {0x2,0x5,0x5,0x7,0x3}, /* Q */
    {0x6,0x5,0x6,0x5,0x5}, /* R */
    {0x3,0x4,0x2,0x1,0x6}, /* S */
    {0x7,0x2,0x2,0x2,0x2}, /* T */
    {0x5,0x5,0x5,0x5,0x7}, /* U */
    {0x5,0x5,0x5,0x5,0x2}, /* V */
    {0x5,0x5,0x7,0x7,0x5}, /* W */
    {0x5,0x5,0x2,0x5,0x5}, /* X */
    {0x5,0x5,0x2,0x2,0x2}, /* Y */
    {0x7,0x1,0x2,0x4,0x7}, /* Z */
    {0x0,0x2,0x0,0x2,0x0}, /* : (colon) - index 26 */
    {0x0,0x0,0x0,0x0,0x2}, /* . (period) - index 27 */
    {0x0,0x0,0x7,0x0,0x0}, /* - (dash) - index 28 */
    {0x7,0x1,0x7,0x4,0x7}, /* x - index 29 */
    {0x0,0x0,0x0,0x0,0x0}, /* space - index 30 */
    {0x2,0x2,0x2,0x0,0x2}, /* ! - index 31 */
    {0x0,0x7,0x0,0x7,0x0}, /* = - index 32 */
    {0x0,0x2,0x0,0x2,0x4}, /* ; - index 33 */
};

int gfx_init(void) {
    if (fb_surfaces[0]) return 0;

    int classic = rg_settings_get_number(NS_APP, "ClassicMode", 0);
    if (classic) {
        SCREEN_W = 128;
        SCREEN_H = 128;
    } else {
        SCREEN_W = 256;
        SCREEN_H = 150;
    }

    for (int i = 0; i < 2; i++) {
        fb_surfaces[i] = rg_surface_create(SCREEN_W, SCREEN_H, FB_PIXEL_FORMAT, MEM_FAST);
        if (!fb_surfaces[i]) {
            gfx_quit();
            return -1;
        }

        memset(fb_surfaces[i]->data, 0, fb_surfaces[i]->stride * fb_surfaces[i]->height);
        for (int color_index = 0; color_index < 16; color_index++) {
            uint16_t color = pico8_palette[color_index];
            if (FB_PIXEL_FORMAT == RG_PIXEL_PAL565_BE)
                color = (color << 8) | (color >> 8);
            fb_surfaces[i]->palette[color_index] = color;
        }

        RG_LOGI("Framebuffer %d: %dx%d indexed, %s", i, SCREEN_W, SCREEN_H,
                PTR_IN_SPIRAM(fb_surfaces[i]->data) ? "PSRAM" : "internal");
    }

    current_fb_idx = 0;
    fb_surface = fb_surfaces[current_fb_idx];
    last_complete_surface = NULL;

    return 0;
}

void gfx_quit(void) {
    while (rg_display_is_busy())
        rg_task_yield();

    for (int i = 0; i < 2; i++) {
        if (fb_surfaces[i]) {
            rg_surface_free(fb_surfaces[i]);
            fb_surfaces[i] = NULL;
        }
    }
    fb_surface = NULL;
    last_complete_surface = NULL;
}

void gfx_clear(uint8_t color) {
    memset(fb_surface->data, color & 0xF, fb_surface->stride * SCREEN_H);
}

void gfx_pixel(int x, int y, uint8_t color) {
    if (x < 0 || x >= SCREEN_W || y < 0 || y >= SCREEN_H) return;
    uint8_t *fb = fb_surface->data;
    fb[y * fb_surface->stride + x] = color & 0xF;
}

/* User noticed "black long boxes". level.c uses gfx_rect for Ice Borders.
   In original ccleste, gfx_rect might have been a fill. Let's make it solid. */
void gfx_rect(int x, int y, int w, int h, uint8_t color) {
    gfx_rectfill(x, y, x + w - 1, y + h - 1, color);
}

void gfx_rectfill(int x0, int y0, int x1, int y1, uint8_t color) {
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (x0 < 0) x0 = 0;
    if (x1 >= SCREEN_W) x1 = SCREEN_W - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= SCREEN_H) y1 = SCREEN_H - 1;

    if (x0 > x1 || y0 > y1) return;

    uint8_t *fb = fb_surface->data;
    int pitch = fb_surface->stride;
    uint8_t color_index = color & 0xF;

    for (int y = y0; y <= y1; y++) {
        uint8_t *row = &fb[y * pitch + x0];
        memset(row, color_index, x1 - x0 + 1);
    }
}

void gfx_blit(const uint8_t* data, int x, int y, int w, int h, int key_color) {
    uint8_t *fb = fb_surface->data;
    int pitch = fb_surface->stride;
    for (int py = 0; py < h; py++) {
        int dy = y + py;
        if (dy < 0 || dy >= SCREEN_H) continue;
        for (int px = 0; px < w; px++) {
            int dx = x + px;
            if (dx < 0 || dx >= SCREEN_W) continue;
            uint8_t c = data[py * w + px];
            if (c != (uint8_t)key_color) fb[dy * pitch + dx] = c & 0xF;
        }
    }
}

void gfx_blit_ex(const uint8_t* data, int x, int y, int w, int h,
                 int key_color, bool flip_x, bool flip_y) {
    uint8_t *fb = fb_surface->data;
    int pitch = fb_surface->stride;
    for (int py = 0; py < h; py++) {
        int dy = y + py;
        if (dy < 0 || dy >= SCREEN_H) continue;
        int src_py = flip_y ? (h - 1 - py) : py;
        for (int px = 0; px < w; px++) {
            int dx = x + px;
            if (dx < 0 || dx >= SCREEN_W) continue;
            int src_px = flip_x ? (w - 1 - px) : px;
            uint8_t c = data[src_py * w + src_px];
            if (c != (uint8_t)key_color) fb[dy * pitch + dx] = c & 0xF;
        }
    }
}

void gfx_spr(int id, int x, int y, bool flip_x, bool flip_y) {
    if (id < 0 || id >= SHEET_COLS * SHEET_ROWS) return;
    if (x <= -SPRITE_SIZE || x >= SCREEN_W || y <= -SPRITE_SIZE || y >= SCREEN_H) return;

    uint8_t *fb = fb_surface->data;
    int pitch = fb_surface->stride;

    int sx = (id & (SHEET_COLS - 1)) * SPRITE_SIZE;
    int sy = (id / SHEET_COLS) * SPRITE_SIZE;

    /* Fast path for unclipped, non-flipped, unremapped 8x8 sprites (~98% of level_draw) */
    if (!flip_x && !flip_y && !pal_remapped &&
        x >= 0 && x <= SCREEN_W - SPRITE_SIZE &&
        y >= 0 && y <= SCREEN_H - SPRITE_SIZE) {
        const uint8_t *src = &sprite_sheet[sy * SPRITE_SHEET_W + sx];
        uint8_t *dst = &fb[y * pitch + x];
        for (int py = 0; py < SPRITE_SIZE; py++) {
            uint8_t c;
            if ((c = src[0])) dst[0] = c;
            if ((c = src[1])) dst[1] = c;
            if ((c = src[2])) dst[2] = c;
            if ((c = src[3])) dst[3] = c;
            if ((c = src[4])) dst[4] = c;
            if ((c = src[5])) dst[5] = c;
            if ((c = src[6])) dst[6] = c;
            if ((c = src[7])) dst[7] = c;
            src += SPRITE_SHEET_W;
            dst += pitch;
        }
        return;
    }

    for (int py = 0; py < SPRITE_SIZE; py++) {
        int dy = y + py;
        if (dy < 0 || dy >= SCREEN_H) continue;
        int src_py = flip_y ? (SPRITE_SIZE - 1 - py) : py;
        const uint8_t *src_row = &sprite_sheet[(sy + src_py) * SPRITE_SHEET_W + sx];
        uint8_t *dst_row = &fb[dy * pitch];

        for (int px = 0; px < SPRITE_SIZE; px++) {
            int dx = x + px;
            if (dx < 0 || dx >= SCREEN_W) continue;
            int src_px = flip_x ? (SPRITE_SIZE - 1 - px) : px;

            uint8_t c = src_row[src_px];
            if (c != 0) {
                dst_row[dx] = pal_remap[c & 0xF] & 0xF;
            }
        }
    }
}

static void draw_digit(uint8_t *fb, int x, int y, int digit, uint8_t color) {
    if (digit < 0 || digit > 9) return;
    int pitch = fb_surface->stride;
    uint8_t color_index = color & 0xF;
    for (int row = 0; row < 5; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= SCREEN_H) continue;
        uint8_t bits = digit_bitmaps[digit][row];
        for (int col = 0; col < 3; col++) {
            if (bits & (4 >> col)) {
                int dx = x + col;
                if (dx >= 0 && dx < SCREEN_W)
                    fb[dy * pitch + dx] = color_index;
            }
        }
    }
}

static void draw_letter(uint8_t *fb, int x, int y, int index, uint8_t color) {
    if (index < 0 || index > 33) return;
    int pitch = fb_surface->stride;
    uint8_t color_index = color & 0xF;
    for (int row = 0; row < 5; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= SCREEN_H) continue;
        uint8_t bits = letter_bitmaps[index][row];
        for (int col = 0; col < 3; col++) {
            if (bits & (4 >> col)) {
                int dx = x + col;
                if (dx >= 0 && dx < SCREEN_W)
                    fb[dy * pitch + dx] = color_index;
            }
        }
    }
}

int gfx_print_num(int x, int y, int num, uint8_t color) {
    uint8_t *fb = fb_surface->data;
    int start_x = x;
    if (num < 0) {
        gfx_pixel(x, y, color);
        gfx_pixel(x + 1, y, color);
        x += 4;
        num = -num;
    }
    int temp = num;
    int digits = 0;
    do { digits++; temp /= 10; } while (temp > 0);
    int draw_x = x + (digits - 1) * 4;
    do {
        draw_digit(fb, draw_x, y, num % 10, color);
        num /= 10;
        draw_x -= 4;
    } while (num > 0);
    return x + digits * 4 - start_x;
}

int gfx_print(int x, int y, const char* text, uint8_t color) {
    uint8_t *fb = fb_surface->data;
    int start_x = x;
    while (*text) {
        char c = *text++;
        int index = -1;
        if (c >= 'A' && c <= 'Z') index = c - 'A';
        else if (c >= 'a' && c <= 'z') index = c - 'a';
        else if (c >= '0' && c <= '9') {
            draw_digit(fb, x, y, c - '0', color);
            x += 4;
            continue;
        }
        else if (c == ':') index = 26;
        else if (c == '.') index = 27;
        else if (c == '-') index = 28;
        else if (c == ' ') { x += 4; continue; }
        else if (c == '!') index = 31;
        else if (c == '=') index = 32;
        else if (c == ';') index = 33;

        if (index >= 0) draw_letter(fb, x, y, index, color);
        x += 4;
    }
    return x - start_x;
}

int gfx_flip(bool *display_late) {
    if (display_late)
        *display_late = rg_display_is_busy();

    int64_t submit_start = rg_system_timer();
    last_complete_surface = fb_surface;
    rg_display_submit(fb_surface, 0);
    int submit_time = (int)(rg_system_timer() - submit_start);
    current_fb_idx ^= 1;
    fb_surface = fb_surfaces[current_fb_idx];
    return submit_time;
}

void gfx_redraw(void) {
    if (last_complete_surface)
        rg_display_submit(last_complete_surface, 0);
}

bool gfx_screenshot(const char *filename, int width, int height) {
    return last_complete_surface &&
           rg_surface_save_image_file(last_complete_surface, filename, width, height);
}

void gfx_pal(uint8_t from, uint8_t to) {
    if (from < 16) {
        pal_remap[from] = to;
        if (to != from)
            pal_remapped = true;
    }
}

void gfx_pal_reset(void) {
    for (int i = 0; i < 16; i++) pal_remap[i] = i;
    pal_remapped = false;
}

bool input_update(void) {
    uint32_t raw_keys = rg_input_read_gamepad();
    uint32_t keys_pressed = raw_keys & ~keys_prev;
    keys_prev = raw_keys;
    keys_held = raw_keys & ~(RG_KEY_MENU | RG_KEY_OPTION);
    bool menu_opened = false;

    if (keys_pressed & RG_KEY_MENU) {
        rg_gui_game_menu();
        menu_opened = true;
    }
    if (keys_pressed & RG_KEY_OPTION) {
        rg_gui_options_menu();
        menu_opened = true;
    }

    return menu_opened;
}

void input_sync(void) {
    uint32_t raw_keys = rg_input_read_gamepad();
    keys_prev = raw_keys;
    keys_held = raw_keys & ~(RG_KEY_MENU | RG_KEY_OPTION);
}

bool input_left(void)     { return (keys_held & RG_KEY_LEFT) != 0; }
bool input_right(void)    { return (keys_held & RG_KEY_RIGHT) != 0; }
bool input_up(void)       { return (keys_held & RG_KEY_UP) != 0; }
bool input_down(void)     { return (keys_held & RG_KEY_DOWN) != 0; }
bool input_jump(void)     { return (keys_held & RG_KEY_A) != 0; }
bool input_dash(void)     { return (keys_held & RG_KEY_B) != 0; }
bool input_quit(void)     { return false; }
bool input_restart(void)  { return (keys_held & RG_KEY_START) != 0; }
bool input_teleport(void) { return false; }

float p8sin(float x) {
    return -sinf(x * 6.28318530718f);
}
