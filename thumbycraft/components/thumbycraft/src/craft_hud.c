/*
 * ThumbyCraft — overlay HUD.
 *
 * Hotbar lives at the bottom: 8 slots, each 14×14, framed and shaded.
 * Active slot has a brighter outline. Crosshair is a small 5-pixel
 * cross at the centre. FPS counter optional, top-right.
 */
#include "craft_hud.h"
#include "craft_blocks.h"
#include "craft_font.h"
#include "craft_menu.h"
#include "craft_world.h"
#include "craft_mobs.h"
#include <math.h>

#include <stdio.h>
#include <string.h>

static inline void put(uint16_t *fb, int x, int y, uint16_t c) {
    if ((unsigned)x < CRAFT_HUD_VW && (unsigned)y < CRAFT_HUD_VH)
        fb[y * CRAFT_HUD_VW + x] = c;
}

static void rect(uint16_t *fb, int x, int y, int w, int h, uint16_t c) {
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            put(fb, xx, yy, c);
}

static void rect_outline(uint16_t *fb, int x, int y, int w, int h, uint16_t c) {
    for (int xx = x; xx < x + w; xx++) { put(fb, xx, y, c); put(fb, xx, y + h - 1, c); }
    for (int yy = y; yy < y + h; yy++) { put(fb, x, yy, c); put(fb, x + w - 1, yy, c); }
}

/* Draw a single 9×8 heart with a fill level 0..4 (quarters).
 * Layout:
 *
 *   . X X . . X X .
 *   X . . X X . . X     ← outline (empty heart)
 *   X . . . . . . X
 *   X . . . . . . X     ← fill rows depending on level
 *   . X . . . . X .
 *   . . X . . X . .
 *   . . . X X . . .
 *
 * level=0 → empty silhouette only; level=4 → fully filled. The fill
 * fraction is computed as a *vertical* mask so a hit visibly drains
 * the heart from the bottom up (more readable than a left-to-right
 * sweep on a 9px sprite). */
static void draw_heart(uint16_t *fb, int x, int y, int level) {
    static const uint8_t MASK[8] = {
        /* row bits, LSB = leftmost column. 9 wide so use 0x1FF mask. */
        0b001100110,  /* row 0 */
        0b011111111,  /* row 1 */
        0b011111111,  /* row 2 — full body */
        0b011111111,  /* row 3 — full body */
        0b001111110,  /* row 4 */
        0b000111100,  /* row 5 */
        0b000011000,  /* row 6 */
        0b000000000,  /* row 7 — empty padding */
    };
    /* Mapping level → number of bottom rows to NOT fill.
     * level 4 = fill all 7 rows of the heart shape.
     * level 3 = fill rows 0..5 (one quarter empty at bottom).
     * level 2 = fill rows 0..4. level 1 = rows 0..2. level 0 = none. */
    int filled_rows;
    switch (level) {
        case 4: filled_rows = 7; break;
        case 3: filled_rows = 6; break;
        case 2: filled_rows = 5; break;
        case 1: filled_rows = 3; break;
        default: filled_rows = 0; break;
    }
    const uint16_t outline = rgb565(40, 0, 0);
    const uint16_t fill    = rgb565(230, 40, 50);
    const uint16_t empty   = rgb565(80, 20, 30);
    for (int row = 0; row < 7; row++) {
        uint8_t bits = MASK[row];
        for (int col = 0; col < 9; col++) {
            if (!(bits & (1u << col))) continue;
            /* Outline if this is an edge pixel (any neighbour outside
             * the mask), otherwise it's a fill pixel. */
            bool is_edge = false;
            if (row == 0 || !(MASK[row-1] & (1u << col))) is_edge = true;
            if (row == 6 || !(MASK[row+1] & (1u << col))) is_edge = true;
            if (col == 0 || !(bits & (1u << (col-1)))) is_edge = true;
            if (col == 8 || !(bits & (1u << (col+1)))) is_edge = true;
            uint16_t c;
            if (is_edge) c = outline;
            else if (row < filled_rows) c = fill;
            else c = empty;
            put(fb, x + col, y + row, c);
        }
    }
}

/* Draw a chunky downscaled preview of a block's side texture. */
static void block_swatch(uint16_t *fb, int x, int y, int size, BlockId blk) {
    const uint16_t *tex = craft_block_texture(blk, FACE_PZ);
    for (int dy = 0; dy < size; dy++) {
        for (int dx = 0; dx < size; dx++) {
            int tu = dx * CRAFT_TEX_SIZE / size;
            int tv = dy * CRAFT_TEX_SIZE / size;
            uint16_t c = tex[tv * CRAFT_TEX_SIZE + tu];
            if (c == 0xF81Fu) continue;   /* cutout key — leave slot bg */
            put(fb, x + dx, y + dy, c);
        }
    }
}

static void crosshair_at(uint16_t *fb, int cx, int cy, uint16_t c) {
    put(fb, cx,     cy,     c);
    put(fb, cx - 2, cy,     c);
    put(fb, cx + 2, cy,     c);
    put(fb, cx,     cy - 2, c);
    put(fb, cx,     cy + 2, c);
}

/* Project a world-space point onto the framebuffer using the player's
 * camera basis. Returns true and writes *px/*py if the point is in
 * front of the camera. Same math as the world raycaster + mob render
 * use — kept inline here because the HUD only needs one point. */
static bool project_to_screen(const CraftPlayer *p, Vec3 t,
                              int *px, int *py) {
    float cy = cosf(p->cam.yaw),  sye = sinf(p->cam.yaw);
    float cp = cosf(p->cam.pitch), sp = sinf(p->cam.pitch);
    Vec3 fwd   = (Vec3){ sye * cp, sp, cy * cp };
    Vec3 right = (Vec3){ cy, 0.0f, -sye };
    Vec3 up    = (Vec3){
        fwd.y * right.z - fwd.z * right.y,
        fwd.z * right.x - fwd.x * right.z,
        fwd.x * right.y - fwd.y * right.x
    };
    float rx = t.x - p->cam.pos.x;
    float ry = t.y - p->cam.pos.y;
    float rz = t.z - p->cam.pos.z;
    float zf = rx * fwd.x + ry * fwd.y + rz * fwd.z;
    if (zf <= 0.05f) return false;
    float tan_h  = tanf(p->cam.fov * 0.5f);
    /* Horizontal focal off FB_H so it matches the aspect-widened world FOV on a
     * wide framebuffer; identical on the square device (FB_W==FB_H). */
    float focal_h = (CRAFT_HUD_VH * 0.5f) / tan_h;
    float focal_v = (CRAFT_HUD_VH * 0.5f) / tan_h;
    float xs = (rx * right.x + ry * right.y + rz * right.z) / zf;
    float ys = (rx * up.x    + ry * up.y    + rz * up.z   ) / zf;
    *px = (int)(CRAFT_HUD_VW * 0.5f + xs * focal_h);
    *py = (int)(CRAFT_HUD_VH * 0.5f - ys * focal_v);
    return true;
}

static void crosshair(uint16_t *fb, const CraftPlayer *p) {
    int cx = CRAFT_HUD_VW / 2;
    int cy = CRAFT_HUD_VH / 2 - 6;   /* hotbar takes up the bottom 14 px */
    uint16_t c = 0xFFFF;
    /* When drawing the bow with a locked target, project the target
     * onto the screen and slide the crosshair there so the player
     * can visualise the aim. Tinted yellow to signal "locked". */
    if (p->bow_drawing && p->bow_target_mob >= 0 &&
        craft_mobs[p->bow_target_mob].alive) {
        const CraftMob *m = &craft_mobs[p->bow_target_mob];
        Vec3 tgt = { m->pos.x, m->pos.y + 0.5f, m->pos.z };
        int tx, ty;
        if (project_to_screen(p, tgt, &tx, &ty)) {
            if (tx >= 2 && tx < CRAFT_HUD_VW - 2 &&
                ty >= 2 && ty < CRAFT_HUD_VH - 2) {
                cx = tx;
                cy = ty;
                c  = rgb565(255, 220, 70);
            }
        }
    }
    crosshair_at(fb, cx, cy, c);
}

void craft_hud_draw_hotbar(uint16_t *fb, const CraftPlayer *p) {
    int slot_w = 14, gap = 1;
    int total = CRAFT_HOTBAR_SLOTS * slot_w + (CRAFT_HOTBAR_SLOTS - 1) * gap;
    int x0 = (CRAFT_HUD_VW - total) / 2;
    int y0 = CRAFT_HUD_VH - slot_w - 1;

    /* Background plate */
    rect(fb, x0 - 2, y0 - 1, total + 4, slot_w + 2, rgb565(20, 20, 25));

    for (int i = 0; i < CRAFT_HOTBAR_SLOTS; i++) {
        int sx = x0 + i * (slot_w + gap);
        rect_outline(fb, sx, y0, slot_w, slot_w, rgb565(70, 70, 80));
        if (p->hotbar[i] != BLK_AIR)
            block_swatch(fb, sx + 1, y0 + 1, slot_w - 2, p->hotbar[i]);
        if (i == p->hotbar_idx)
            rect_outline(fb, sx - 1, y0 - 1, slot_w + 2, slot_w + 2, 0xFFFF);
        /* Survival count badge — drawn here so menus (which call only
         * draw_hotbar) get the same info the in-game HUD shows. */
        if (p->mode == CRAFT_MODE_SURVIVAL && p->hotbar[i] != BLK_AIR) {
            int n = p->inventory[p->hotbar[i]];
            if (n > 0) {
                char cbuf[6];
                snprintf(cbuf, sizeof cbuf, "%d", n);
                craft_font_draw(fb, cbuf, sx + 1, y0 + slot_w - 6, 0xFFFF);
            }
        }
    }
}

void craft_hud_draw(uint16_t *fb, const CraftPlayer *p, int fps) {
    crosshair(fb, p);
    craft_hud_draw_hotbar(fb, p);

    /* Re-derive the hotbar geometry locally so the label + count
     * overlays land on the same slots the hotbar function drew. */
    int slot_w = 14, gap = 1;
    int total  = CRAFT_HOTBAR_SLOTS * slot_w + (CRAFT_HOTBAR_SLOTS - 1) * gap;
    int x0     = (CRAFT_HUD_VW - total) / 2;
    (void)x0;
    int y0     = CRAFT_HUD_VH - slot_w - 1;

    /* Block name above hotbar when something just happened. */
    BlockId sel = p->hotbar[p->hotbar_idx];
    const char *name = craft_block_name(sel);
    char buf[24];
    if (p->mode == CRAFT_MODE_SURVIVAL && sel != BLK_AIR) {
        snprintf(buf, sizeof buf, "%s x%d", name, p->inventory[sel]);
        name = buf;
    }
    int nw = craft_font_width(name);
    craft_font_draw(fb, name, (CRAFT_HUD_VW - nw) / 2, y0 - 8, 0xFFFF);

    if (fps > 0) {
        char buf[20];
        /* Biome letter before the FPS — debug readout of where the
         * player is standing. Indexed by CraftBiome id (see craft_gen):
         * P plains, F forest, D desert, T taiga, S swamp, M mountains,
         * J jungle, A savanna. */
        char bl = '?';
        int plx = (int)floorf(p->cam.pos.x) - craft_world_origin_x;
        int plz = (int)floorf(p->cam.pos.z) - craft_world_origin_z;
        if ((unsigned)plx < CRAFT_WORLD_X && (unsigned)plz < CRAFT_WORLD_Z) {
            static const char L[8] = { 'P','F','D','T','S','M','J','A' };
            uint8_t bi = craft_world_biome[plz * CRAFT_WORLD_X + plx];
            if (bi < 8) bl = L[bi];
        }
        snprintf(buf, sizeof buf, "%c %d", bl, fps);
        craft_font_draw(fb, buf, CRAFT_HUD_VW - craft_font_width(buf) - 2, 1, 0xFFE0);

        /* World position coords (top-right, under the FPS counter).
         * Show X, Y, Z so the player can see how deep they are. Gated
         * with the FPS counter so the FPS-display toggle hides both. */
        snprintf(buf, sizeof buf, "%d,%d,%d",
                 (int)p->cam.pos.x, (int)p->cam.pos.y, (int)p->cam.pos.z);
        craft_font_draw(fb, buf,
                        CRAFT_HUD_VW - craft_font_width(buf) - 2, 8,
                        rgb565(180, 220, 255));
    }
    if (p->fly_mode) {
        craft_font_draw(fb, "FLY", 2, 1, rgb565(120, 220, 255));
    }

    /* Survival mode: 3 hearts top-left. Each heart is one third of
     * MAX_HP; quarter-heart resolution since MAX_HP=12. */
    if (p->mode == CRAFT_MODE_SURVIVAL) {
        for (int i = 0; i < 3; i++) {
            int level;
            /* hp_for_heart_i goes 0..4 covering this heart's 4 quarters */
            int hp_used_before = i * 4;
            int hp_this_heart = p->hp - hp_used_before;
            if (hp_this_heart < 0) level = 0;
            else if (hp_this_heart >= 4) level = 4;
            else level = hp_this_heart;
            draw_heart(fb, 2 + i * 10, 1, level);
        }
        if (p->damage_flash > 0.0f) {
            /* Tint the whole framebuffer red briefly. */
            int t = (int)(p->damage_flash * 200.0f);
            if (t > 60) t = 60;
            for (int i = 0; i < CRAFT_HUD_VW * CRAFT_HUD_VH; i++) {
                uint16_t c = fb[i];
                int r = (c >> 11) & 0x1F;
                int g = (c >>  5) & 0x3F;
                int b =  c        & 0x1F;
                r += t / 4;
                g = g - t / 8; if (g < 0) g = 0;
                b = b - t / 8; if (b < 0) b = 0;
                if (r > 31) r = 31;
                fb[i] = (uint16_t)((r << 11) | (g << 5) | b);
            }
        }
        if (p->respawn_timer > 0.0f) {
            const char *msg = "YOU DIED";
            int w = craft_font_width_2x(msg);
            craft_font_draw_2x(fb, msg, (CRAFT_HUD_VW - w) / 2,
                               CRAFT_HUD_VH / 2 - 8, rgb565(255, 60, 60));
            char rs[20];
            snprintf(rs, sizeof rs, "respawn %.1fs", p->respawn_timer);
            int rw = craft_font_width(rs);
            craft_font_draw(fb, rs, (CRAFT_HUD_VW - rw) / 2,
                            CRAFT_HUD_VH / 2 + 8, 0xFFFF);
        }
    }
    /* Boss-spider victory banner — green, mirrored from the death
     * banner but lasts ~5 s without freezing input. */
    if (p->win_banner_t > 0.0f) {
        const char *msg = "YOU WIN!";
        int w = craft_font_width_2x(msg);
        craft_font_draw_2x(fb, msg, (CRAFT_HUD_VW - w) / 2,
                           CRAFT_HUD_VH / 2 - 8, rgb565(80, 240, 90));
    }

    /* Toast — centred near bottom (above hotbar). */
    const char *toast = craft_menu_toast_text();
    if (toast) {
        int tw = craft_font_width(toast);
        int tx = (CRAFT_HUD_VW - tw) / 2;
        int ty = y0 - 18;
        rect(fb, tx - 2, ty - 1, tw + 4, 8, rgb565(0, 0, 0));
        craft_font_draw(fb, toast, tx, ty, rgb565(255, 230, 120));
    }
}
