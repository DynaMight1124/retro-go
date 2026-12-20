/*
 * ThumbyCraft — DDA voxel raycaster.
 *
 * Hot path is one DDA traversal per pixel. Optimisations baked in
 * (post-perf-pass — see PERFORMANCE.md):
 *  - per-frame camera basis precomputed
 *  - per-column horizontal ray basis precomputed once per strip
 *    (saves 9 fmul + 3 fadd per pixel)
 *  - rays are NOT renormalised per pixel — DDA works fine on
 *    unnormalised dirs; fog uses t-with-magnitude-correction at the
 *    end (saves one sqrt + 1 div + 3 fmul per pixel)
 *  - trace_ray + sky/shade/fog helpers force-inlined so the inner
 *    loop is one big function
 *  - CRAFT_RENDER_HOT places only the per-pixel render entry point in
 *    executable SRAM on device so XIP latency doesn't dominate the loop
 *
 * Math stays in floats — the RP2350 Cortex-M33 has a hardware FPU.
 */
#include "craft_render.h"
#include "craft_world.h"
#include "craft_blocks.h"
#include "craft_tool_models.h"
#include "craft_torches.h"   /* craft_torches_lookup_orient — repeater delay marker */
#include <string.h>

/* Raycaster reach. Defaults tuned for the RP2350; a more powerful host
 * (e.g. the Android build) can override these at compile time to see
 * further — steps must comfortably exceed the distance in block units. */
#ifndef CRAFT_MAX_STEPS
#define CRAFT_MAX_STEPS  64
#endif
#ifndef CRAFT_MAX_DIST
#define CRAFT_MAX_DIST   60.0f
#endif

#ifdef CRAFT_PROFILE
/* Profiling counters (host bench only; zero overhead in normal builds). */
unsigned long long craft_prof_rays = 0;      /* trace_ray calls */
unsigned long long craft_prof_steps = 0;     /* total DDA iterations */
unsigned long long craft_prof_maxed = 0;     /* rays that exhausted MAX_STEPS */
unsigned long long craft_prof_hits = 0;      /* rays that hit a solid */
unsigned long long craft_prof_air = 0;       /* steps landing on AIR (skippable) */
#define PROF_INC(x) ((x)++)
#else
#define PROF_INC(x) ((void)0)
#endif

static inline float fast_floorf(float x) {
    int i = (int)x;
    return (float)(i - (i > x));
}

static inline float fast_fabsf(float x) {
    union { float f; uint32_t i; } u = {x};
    u.i &= 0x7FFFFFFF;
    return u.f;
}

/* ESP32 and ESP32-S3 Xtensa FPU provide hardware recip0.s + fused madd/msub.
 * Inlining two Newton refinements avoids a call to Flash __recipsf2 and avoids
 * clobbering all 16 caller-saved float registers on every ray. ESP32-P4 emits
 * native fdiv.s for portable 1.0f / x. */
static inline __attribute__((always_inline)) float fast_recipf(float x) {
    return craft_fast_recipf(x);
}

/* Tallest solid cell (skyheight) in the window, refreshed each frame in
 * craft_render_begin. Rays travelling only above this never hit. */
static int s_world_max_top = CRAFT_WORLD_Y - 1;

/* Coarse max-height grid for empty-space skipping. The window's columns
 * are binned into CM×CM tiles; s_cmax[tile] = the tallest terrain (max
 * skyheight) in that tile. A ray whose whole traversal of a tile stays
 * above that height can't hit anything there, so the DDA jumps straight
 * to the tile's far edge instead of stepping every empty cell — which is
 * where ~95% of steps were going. Rebuilt each frame from the skyheight
 * map (the same 4 KB scan that finds s_world_max_top), so it costs
 * nothing extra to maintain. */
#define CM_SHIFT 2                       /* tile = 4×4 columns */
#define CGX (CRAFT_WORLD_X >> CM_SHIFT)
#define CGZ (CRAFT_WORLD_Z >> CM_SHIFT)
static uint8_t s_cmax[CGX * CGZ];
/* Minimum skyheight in each column's clipped 3x3 neighbourhood. This makes
 * the cave-mouth lighting test one lookup instead of up to nine per hit. */
static uint8_t s_sky_min9[CRAFT_WORLD_X * CRAFT_WORLD_Z];
static bool s_coarse_skip = true;        /* toggled off by the test harness */
void craft_render_set_coarse_skip(bool on) { s_coarse_skip = on; }

/* Large-scale ice variation. The ice tile tessellates (no per-cell shift),
 * so a big sheet would otherwise show its 1-block period. This adds smooth
 * value-noise brightness patches keyed to world (x,z) — interpolated region
 * hashes, no transcendentals and no hard region edges (unlike a plain
 * per-region hash, which would show a visible grid). Returns a q8 brightness
 * multiplier (256 = unchanged). Computed once per ice cell (cached in the
 * strip loop), so the per-pixel cost is just the multiply. */
static inline float vn_hash01(int a, int b) {
    uint32_t n = (uint32_t)(a * 73856093) ^ (uint32_t)(b * 19349663);
    n ^= n >> 13; n *= 0x9E3779B1u; n ^= n >> 16;
    return (float)(n & 255) * (1.0f / 255.0f);
}
static int ice_macro_q8(int fx, int fz) {
    const float R = 7.0f;                /* patch size in world cells */
    float gfx = (float)fx / R, gfz = (float)fz / R;
    int gx = (int)fast_floorf(gfx), gz = (int)fast_floorf(gfz);
    float tx = gfx - (float)gx, tz = gfz - (float)gz;
    tx = tx * tx * (3.0f - 2.0f * tx);   /* smoothstep — no creases at borders */
    tz = tz * tz * (3.0f - 2.0f * tz);
    float v00 = vn_hash01(gx, gz),     v10 = vn_hash01(gx + 1, gz);
    float v01 = vn_hash01(gx, gz + 1), v11 = vn_hash01(gx + 1, gz + 1);
    float a = v00 + (v10 - v00) * tx;
    float b = v01 + (v11 - v01) * tx;
    float n = a + (b - a) * tz;          /* 0..1 */
    return (int)((0.84f + 0.30f * n) * 256.0f);   /* ~215..291 */
}

/* HUD hotbar background plate — fully opaque, drawn over the world in
 * craft_hud_draw_hotbar after the strip. We skip raycasting under it
 * because nothing we render in those pixels can ever be seen.
 *
 * Geometry mirrors craft_hud_draw_hotbar and is derived from CRAFT_FB_W/H so
 * it stays aligned with the centred hotbar at any framebuffer width (on the
 * 128 device this is x ∈ [2,124], y ∈ [112,127]; on a wider Android FB it
 * tracks the hotbar's true centre instead of leaving an unrendered corner):
 *   total = 8*14 + 7*1 = 119
 *   x0    = (CRAFT_FB_W - 119) / 2 ; plate spans (x0-2) .. (x0-2 + 122)
 *   y0    = CRAFT_FB_H - 14 - 1    ; plate top = y0 - 1 = CRAFT_FB_H - 16
 */
#define CRAFT_HUD_PLATE_TOTAL 119
#define CRAFT_HUD_PLATE_X0   (((CRAFT_FB_W - CRAFT_HUD_PLATE_TOTAL) / 2) - 2)
#define CRAFT_HUD_PLATE_X1   (CRAFT_HUD_PLATE_X0 + CRAFT_HUD_PLATE_TOTAL + 3)
#define CRAFT_HUD_PLATE_Y0   (CRAFT_FB_H - 16)

#define INLINE_HOT static inline __attribute__((always_inline))

static bool  s_fog_enabled = true;
static bool  s_clouds_enabled = true;
/* When on, distant hits skip UV sampling and use the centre
 * texel as a flat-colour LOD. Saves a few cycles per far-pixel; the
 * tradeoff is a visible "LOD pop" at the threshold as the player
 * walks. Compared against h.t (ray param, not world distance) — at
 * typical |dir| ≈ 1.0–1.3 the threshold tracks the configured view range. */
static bool  s_far_lod_enabled = false;
#define CRAFT_FAR_LOD_T_THRESHOLD  (CRAFT_MAX_DIST * 0.65f)

/* Interlaced rendering — render half the rows per frame (alternating
 * phase) and fill the rest by copying from the just-rendered
 * neighbour in the same multicore tile. No previous-frame data is
 * used → no temporal shearing on motion; the visible artefact is a
 * mild "scan-line" softness that stays in screen space. */
static bool s_interlace_enabled = false;
static int  s_interlace_phase   = 0;   /* 0 → render even rows, 1 → odd */
static bool s_lowres_enabled    = false;  /* 64×64 perf mode: ¼ rays, 2×2 upscale */
static bool s_torch_light       = false;  /* menu opt: a held torch lights the scene */
static bool s_groundcover       = true;   /* menu opt: render flowers/tall grass */
static bool s_player_light_on   = false;  /* per-frame: torch_light && holding a torch */
static float s_sun_y = 1.0f;          /* sin(sun_angle): +1 noon, -1 midnight */
static float s_cloud_drift = 0.0f;    /* world units of east drift since boot */
static int   s_brightness_q8 = 256;   /* 0..256, applied to face_shade */
static int   s_sky_top_r, s_sky_top_g, s_sky_top_b;       /* RGB565 components */
static int   s_sky_horizon_r, s_sky_horizon_g, s_sky_horizon_b;

void craft_render_set_fog(bool on) { s_fog_enabled = on; }
void craft_render_set_clouds(bool on) { s_clouds_enabled = on; }
bool craft_render_get_clouds(void) { return s_clouds_enabled; }
void craft_render_set_far_lod(bool on) { s_far_lod_enabled = on; }
bool craft_render_get_far_lod(void) { return s_far_lod_enabled; }
void craft_render_set_interlace(bool on) {
    s_interlace_enabled = on;
    if (!on) s_interlace_phase = 0;
}
bool craft_render_get_interlace(void) { return s_interlace_enabled; }
void craft_render_set_lowres(bool on) {
    s_lowres_enabled = on;
    /* Low-res and interlace are both row-thinning perf tricks; running
     * both together just doubles the artefacts for no extra gain, so
     * low-res takes over and forces interlace off. */
    if (on) { s_interlace_enabled = false; s_interlace_phase = 0; }
}
bool craft_render_get_lowres(void) { return s_lowres_enabled; }
void craft_render_set_torch_light(bool on) {
    s_torch_light = on;
    if (!on) s_player_light_on = false;
}
bool craft_render_get_torch_light(void) { return s_torch_light; }
void craft_render_set_groundcover(bool on) { s_groundcover = on; }
bool craft_render_get_groundcover(void) { return s_groundcover; }
/* Set per-frame: the game loop passes (torch_light_opt && held==TORCH). */
void craft_render_set_player_light(bool on) { s_player_light_on = on; }
float craft_render_sun_y(void) { return s_sun_y; }
int   craft_render_brightness_q8(void) { return s_brightness_q8; }

/* Recompute the sky / brightness lookup for the new sun position.
 * Called once per frame from render_begin. */
void craft_render_set_time(float world_time) {
    const float DAY_LENGTH = 300.0f;   /* must match CRAFT_DAY_LENGTH */
    /* Cloud drift — slow east scroll, ~0.5 world blocks per second.
     * Wraps every 16384 units which is way beyond a play session. */
    s_cloud_drift = world_time * 0.5f;
    float t = world_time / DAY_LENGTH;
    t -= (float)((int)t);
    if (t < 0) t += 1.0f;
    /* Skew the sun curve so the day half stretches and the night
     * half stays at the original ~120 s. With DAY_FRAC = 180/300
     * the player gets a 180 s day + 120 s night per cycle. */
    const float DAY_FRAC = 180.0f / 300.0f;
    float t_sun;
    if (t < DAY_FRAC) {
        t_sun = (t / DAY_FRAC) * 0.5f;
    } else {
        t_sun = 0.5f + ((t - DAY_FRAC) / (1.0f - DAY_FRAC)) * 0.5f;
    }
    {
        extern float s_sun_cos;
        float angle = t_sun * 6.2831853f;
        s_sun_y   = sinf(angle);
        s_sun_cos = cosf(angle);
    }

    /* Brightness ramps from 0.15 (deep night) to 1.0 (noon). */
    float b = s_sun_y * 0.55f + 0.55f;
    if (b < 0.18f) b = 0.18f;
    if (b > 1.0f)  b = 1.0f;
    s_brightness_q8 = (int)(b * 256.0f);

    /* Horizon glow window — orange tint between sun_y in [-0.2, 0.4]
     * peaking at 0.0 (true sunrise/sunset). */
    float glow = 1.0f - (s_sun_y > 0.0f ? s_sun_y * 2.5f : -s_sun_y * 5.0f);
    if (glow < 0) glow = 0;
    if (glow > 1) glow = 1;

    /* Top-of-sky base — black at night through deep-blue at noon. */
    s_sky_top_r = (int)(30  * b);
    s_sky_top_g = (int)(75  * b);
    s_sky_top_b = (int)(190 * b);

    /* Horizon base. */
    int h_r = (int)(150 * b);
    int h_g = (int)(190 * b);
    int h_b = (int)(220 * b);
    /* Blend toward orange when sun near horizon. */
    s_sky_horizon_r = (int)(h_r * (1.0f - glow) + 240.0f * glow);
    s_sky_horizon_g = (int)(h_g * (1.0f - glow) + 120.0f * glow);
    s_sky_horizon_b = (int)(h_b * (1.0f - glow) +  60.0f * glow);
}

/* Row-keyed sky cache — sky_at depends only on py and the per-frame
 * sky gradient, so we materialise it once in craft_render_begin and
 * the pixel loop + fog_mix both read from this LUT. Saves thousands
 * of multiplies + integer divides per frame. */
static uint16_t s_sky_row[CRAFT_FB_H];

INLINE_HOT uint16_t sky_at(int py) { return s_sky_row[py]; }

static void rebuild_sky_row(void) {
    for (int py = 0; py < CRAFT_FB_H; py++) {
        int r = s_sky_top_r + ((s_sky_horizon_r - s_sky_top_r) * py) / (CRAFT_FB_H - 1);
        int g = s_sky_top_g + ((s_sky_horizon_g - s_sky_top_g) * py) / (CRAFT_FB_H - 1);
        int b = s_sky_top_b + ((s_sky_horizon_b - s_sky_top_b) * py) / (CRAFT_FB_H - 1);
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (b > 255) b = 255;
        s_sky_row[py] = rgb565(r, g, b);
    }
}

/* Legacy screen-space star sprinkle — kept for reference. Real stars
 * now render as a fixed celestial-sphere pass (craft_render_stars).
 * The renderer's sky path no longer calls this. */
INLINE_HOT uint16_t star_dust(int px, int py, uint16_t base) {
    (void)px; (void)py;
    return base;
}

INLINE_HOT uint16_t fog_mix(uint16_t c, int t, int py) {
    if (!s_fog_enabled || t <= 0) return c;
    if (t > 255) t = 255;
    uint16_t fc = sky_at(py);
    int r1 = (c  >> 11) & 0x1F, g1 = (c  >> 5) & 0x3F, b1 = c  & 0x1F;
    int r2 = (fc >> 11) & 0x1F, g2 = (fc >> 5) & 0x3F, b2 = fc & 0x1F;
    int rr = r1 + ((r2 - r1) * t >> 8);
    int gg = g1 + ((g2 - g1) * t >> 8);
    int bb = b1 + ((b2 - b1) * t >> 8);
    return (uint16_t)((rr << 11) | (gg << 5) | bb);
}

/* World-render shade: m is bounded to ≤ 256 (s_face_shade_lit clamp
 * in craft_render_begin; shaded/deep_cave/TORCH_FLOOR derivatives are
 * all smaller still). With RGB565 channels ≤ 31/63/31 and m ≤ 256,
 * (channel * m) >> 8 ≤ channel — so the prior clamps were dead. */
INLINE_HOT uint16_t shade(uint16_t c, int m) {
    int r = ((c >> 11) & 0x1F) * m >> 8;
    int g = ((c >>  5) & 0x3F) * m >> 8;
    int b = ( c        & 0x1F) * m >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Biome tint targets for grass + leaves, indexed by CraftBiome
 * (0 plains, 1 forest, 2 desert, 3 taiga, 4 swamp, 5 mountains).
 * Grass-top and leaf texels blend toward these so each biome reads
 * distinctly without re-baking the atlas. Desert slot is unused
 * (no grass/leaves there). */
#define RGB565C(r,g,b) (uint16_t)((((r)>>3)<<11)|(((g)>>2)<<5)|((b)>>3))
static uint16_t s_biome_tint[8] = {
    RGB565C(140, 200,  70),   /* plains    — bright yellow-green */
    RGB565C( 50, 120,  48),   /* forest    — richer/darker green */
    RGB565C(190, 180, 120),   /* desert    — (unused)            */
    RGB565C( 88, 140, 120),   /* taiga     — dark cold pine      */
    RGB565C( 52,  74,  40),   /* swamp     — deep bog            */
    RGB565C(100, 130, 100),   /* mountains — cool grey-green     */
    RGB565C( 35, 140,  38),   /* jungle    — deep canopy green   */
    RGB565C(195, 175,  70),   /* savanna   — dry tan-yellow      */
};
/* Bloom palettes — flowering vines / blossom leaves bake their flower
 * texels as white; the renderer recolours them per-cluster to one of
 * these so a hanging run / tree canopy tends to a single bloom colour
 * (coarse cell hash). Foliage texels are biome-tinted as usual. */
static uint16_t s_vine_bloom[4] = {
    RGB565C(235, 120, 180),   /* pink   */
    RGB565C(225,  60,  60),   /* red    */
    RGB565C(170,  90, 210),   /* purple */
    RGB565C(245, 150,  60),   /* orange */
};
static uint16_t s_leaf_bloom[4] = {
    RGB565C(240, 150, 190),   /* pink    */
    RGB565C(245, 240, 250),   /* white   */
    RGB565C(245, 220,  90),   /* yellow  */
    RGB565C(230, 110, 210),   /* magenta */
};
/* Acacia (savanna) blossoms are always red. */
static const uint16_t s_acacia_bloom = RGB565C(220, 64, 56);
#define CRAFT_BIOME_SAVANNA 7   /* index into craft_world_biome */

#define BIOME_TINT_T 165       /* ~64% blend — clearly visible */

INLINE_HOT uint16_t biome_tint(uint16_t c, uint16_t tgt) {
    int r1 = (c   >> 11) & 0x1F, g1 = (c   >> 5) & 0x3F, b1 = c   & 0x1F;
    int r2 = (tgt >> 11) & 0x1F, g2 = (tgt >> 5) & 0x3F, b2 = tgt & 0x1F;
    int rr = r1 + ((r2 - r1) * BIOME_TINT_T >> 8);
    int gg = g1 + ((g2 - g1) * BIOME_TINT_T >> 8);
    int bb = b1 + ((b2 - b1) * BIOME_TINT_T >> 8);
    return (uint16_t)((rr << 11) | (gg << 5) | bb);
}

/* Base per-face shading. Final value = (face_shade * brightness) >> 8
 * so the world dims smoothly with the day/night cycle. */
static uint16_t face_shade[6] = {
    220, 220, 256, 150, 180, 180
};
static uint16_t s_face_shade_lit[6];   /* recomputed per frame */

/* Phase 26 — z-buffer, written by render_strip for every pixel. */
uint8_t *craft_zbuf = NULL;

typedef struct {
    bool   hit;
    int    bx, by, bz;
    int    fx, fy, fz;
    int    face;
    float  u, v;
    float  t;
    BlockId blk;
    bool   passed_water;
    bool   passed_glass;
    /* Surface u/v captured at the FIRST water-from-not-water entry so
     * render_strip can sample the animated water texture there. Only
     * meaningful when passed_water is true; if the ray started inside
     * water we skip the capture (render_strip's underwater branch
     * overwrites the colour anyway). */
    int    water_face;
    float  water_u, water_v;
} TraceHit;

/* --- Per-block render class --------------------------------------- *
 * Indexed by BlockId, consumed by the DDA hot loop. Replaces the old
 * ~18-compare is_sprite_cell OR-chain with one table load + compare —
 * faster for ordinary terrain rays, and the extension point for the
 * cutout-transparency work (CUBE/CROSS/PANEL classes land in later
 * phases). Unlisted blocks default to BCLASS_NORMAL (opaque cube);
 * water and glass keep their own dedicated handling below, so they
 * stay NORMAL here. */
/* Transparent key for cutout textures — rgb565(255,0,255). Texels of
 * this value are "holes" the DDA traces through. */
#define CRAFT_CUTOUT_KEY  0xF81Fu

enum {
    BCLASS_NORMAL   = 0,   /* opaque cube — DDA stops and samples a face */
    BCLASS_SPRITE3D = 1,   /* post-pass cuboid sprite — DDA passes through
                              on render, stops on pick (aimable cell) */
    BCLASS_CROSS    = 2,   /* two perpendicular cutout quads through the
                              cell centre (plants) — DDA intersects them
                              per-texel; passes through the transparent
                              gaps, stops on a solid petal/leaf texel */
    BCLASS_PANEL    = 3,   /* door / trapdoor — a single textured slab
                              (orient + open/closed). The DDA intersects
                              it and STOPS (opaque texel blocks the ray =
                              early termination), instead of the old
                              7-cuboid post-pass sprite */
    BCLASS_CUBE     = 4,   /* full cube with a cutout texture (leaves):
                              sampled on the entry face; a magenta texel
                              means the ray passes through that cell (the
                              whole cell is skipped — cheap "fancy
                              leaves" see-through canopy) */
    BCLASS_WATER    = 5,   /* translucent water — records first entry UV */
    BCLASS_GLASS    = 6,   /* translucent glass — sets passed_glass flag */
};
static const uint8_t s_block_class_init[BLK_COUNT] = {
    [BLK_WATER_L0]           = BCLASS_WATER,
    [BLK_WATER_L1]           = BCLASS_WATER,
    [BLK_WATER_L2]           = BCLASS_WATER,
    [BLK_WATER_L3]           = BCLASS_WATER,
    [BLK_WATER_L4]           = BCLASS_WATER,
    [BLK_WATER_L5]           = BCLASS_WATER,
    [BLK_WATER_L6]           = BCLASS_WATER,
    [BLK_WATER_L7]           = BCLASS_WATER,
    [BLK_GLASS]              = BCLASS_GLASS,
    [BLK_LEAVES]             = BCLASS_CUBE,
    [BLK_PALM_LEAF]          = BCLASS_CUBE,
    [BLK_TALL_GRASS]         = BCLASS_CROSS,
    [BLK_FLOWER_RED]         = BCLASS_CROSS,
    [BLK_FLOWER_YELLOW]      = BCLASS_CROSS,
    [BLK_VINE]               = BCLASS_CROSS,
    [BLK_FLOWER_VINE]        = BCLASS_CROSS,
    [BLK_BLOSSOM_LEAVES]     = BCLASS_CUBE,
    [BLK_TORCH]              = BCLASS_SPRITE3D,
    [BLK_REDSTONE_WIRE]      = BCLASS_PANEL,   /* flat floor, analytic shape */
    [BLK_REDSTONE_WIRE_ON]   = BCLASS_PANEL,
    [BLK_LADDER]             = BCLASS_PANEL,   /* flat wall cutout */
    [BLK_PRESSURE_PAD]       = BCLASS_PANEL,   /* flat floor plate */
    [BLK_DOOR_OFF]           = BCLASS_PANEL,
    [BLK_DOOR_ON]            = BCLASS_PANEL,
    [BLK_TRAPDOOR_OFF]       = BCLASS_PANEL,
    [BLK_TRAPDOOR_ON]        = BCLASS_PANEL,
    [BLK_PISTON_OFF]         = BCLASS_SPRITE3D,
    [BLK_PISTON_ON]          = BCLASS_SPRITE3D,
    [BLK_PISTON_ARM]         = BCLASS_SPRITE3D,
    [BLK_STICKY_PISTON_OFF]  = BCLASS_SPRITE3D,
    [BLK_STICKY_PISTON_ON]   = BCLASS_SPRITE3D,
    [BLK_LILY_PAD]           = BCLASS_SPRITE3D,
    [BLK_LEVER_OFF]          = BCLASS_SPRITE3D,
    [BLK_LEVER_ON]           = BCLASS_SPRITE3D,
};
static const uint8_t *s_block_class = s_block_class_init;

/* Per-block shading flags — lets the hot pixel loop skip ~15 block-ID
 * comparisons with one table load for ordinary opaque blocks. */
enum {
    BFLAG_SPECIAL_UV = 1 << 0, /* tall grass, lava, ice, repeater delay */
    BFLAG_BIOME_TINT = 1 << 1, /* grass, leaves, tall grass, palm leaf  */
    BFLAG_BLOOM      = 1 << 2, /* flower vine, blossom leaves           */
};
static const uint8_t s_block_flags[BLK_COUNT] = {
    [BLK_GRASS]          = BFLAG_BIOME_TINT,
    [BLK_LEAVES]         = BFLAG_BIOME_TINT,
    [BLK_PALM_LEAF]      = BFLAG_BIOME_TINT,
    [BLK_TALL_GRASS]     = BFLAG_SPECIAL_UV | BFLAG_BIOME_TINT,
    [BLK_ICE]            = BFLAG_SPECIAL_UV,
    [BLK_LAVA]           = BFLAG_SPECIAL_UV,
    [BLK_LAVA_L1]        = BFLAG_SPECIAL_UV,
    [BLK_LAVA_L2]        = BFLAG_SPECIAL_UV,
    [BLK_LAVA_L3]        = BFLAG_SPECIAL_UV,
    [BLK_DELAY]          = BFLAG_SPECIAL_UV,
    [BLK_DELAY_ON]       = BFLAG_SPECIAL_UV,
    [BLK_FLOWER_VINE]    = BFLAG_BLOOM,
    [BLK_BLOSSOM_LEAVES] = BFLAG_BLOOM,
};

/* Internal-RAM texture pointer table [blk][slot: 0=top, 1=side, 2=bottom].
 * Eliminates Flash calls to craft_block_texture() inside the hot pixel loop
 * and avoids caller-saved float register spills. Refreshed in render_begin
 * for animated water/lava/portal tiles. */
static const uint16_t *s_tex_ptr[BLK_COUNT][3];
static bool s_tex_ptr_ready;
static const uint8_t s_face_slot[6] = { 1, 1, 0, 2, 1, 1 };

/* Per-frame camera-origin constants hoisted out of trace_ray(). */
static int   s_orig_vx, s_orig_vy, s_orig_vz;
static int   s_orig_cgx, s_orig_cgz;
static float s_orig_tile_top;
static float s_orig_dx_pos, s_orig_dx_neg;
static float s_orig_dz_pos, s_orig_dz_neg;

/* Precomputed per-frame cloud RGB (5/6/5 channel scale) to avoid per-pixel
 * twilight float divisions inside cloud_overlay(). */
static int s_cloud_r, s_cloud_g, s_cloud_b;
static int s_cloud_side_r, s_cloud_side_g, s_cloud_side_b;

/* Main door/trapdoor panel slab in cell-local (0..1) coords — mirrors
 * parts[0] of door_parts_n / trapdoor_parts_n in craft_torches.c. The
 * DDA PANEL path treats this slab as a single textured plane. */
INLINE_HOT void panel_slab(BlockId blk, int orient,
                       float *cx, float *cy, float *cz,
                       float *hx, float *hy, float *hz) {
    *cx = *cy = *cz = 0.5f; *hx = *hy = *hz = 0.025f;
    if (blk == BLK_LADDER) {                 /* full-height wall slab */
        *cy = 0.5f; *hy = 0.5f;
        switch (orient) {
            case FACE_NZ: *cz = 0.94f; *hz = 0.04f; *hx = 0.46f; break;
            case FACE_PX: *cx = 0.06f; *hx = 0.04f; *hz = 0.46f; break;
            case FACE_NX: *cx = 0.94f; *hx = 0.04f; *hz = 0.46f; break;
            case FACE_PZ: default: *cz = 0.06f; *hz = 0.04f; *hx = 0.46f; break;
        }
        return;
    }
    if (blk == BLK_PRESSURE_PAD) {            /* inset floor plate */
        *cy = 0.08f; *hy = 0.05f; *hx = 0.42f; *hz = 0.42f; return;
    }
    if (blk == BLK_REDSTONE_WIRE || blk == BLK_REDSTONE_WIRE_ON) {
        *cy = 0.05f; *hy = 0.03f; *hx = 0.5f; *hz = 0.5f; return;  /* full floor */
    }
    bool open = (blk == BLK_DOOR_ON || blk == BLK_TRAPDOOR_ON);
    if (blk == BLK_DOOR_OFF || blk == BLK_DOOR_ON) {
        bool span_x = (orient == FACE_PZ || orient == FACE_NZ);
        *hy = 0.5f;   /* full height so stacked door cells have no seam */
        if (!open) {
            if (span_x) { *hx = 0.45f;  *hz = 0.025f; }
            else        { *hx = 0.025f; *hz = 0.45f;  }
        } else {
            if (span_x) { *cx = 0.05f; *hx = 0.025f; *hz = 0.45f; }
            else        { *cz = 0.05f; *hz = 0.025f; *hx = 0.45f; }
        }
    } else {   /* trapdoor */
        if (!open) { *cy = 0.94f; *hy = 0.05f; *hx = 0.46f; *hz = 0.46f; }
        else {
            bool on_x = (orient == FACE_PX || orient == FACE_NX);
            *hy = 0.5f;
            if (on_x) { *cx = (orient == FACE_PX) ? 0.05f : 0.95f; *hx = 0.05f; *hz = 0.46f; }
            else      { *cz = (orient == FACE_PZ) ? 0.05f : 0.95f; *hz = 0.05f; *hx = 0.46f; }
        }
    }
}

/* Tall-grass variant slot (0 light-tips, 1 seed-heads, 2 half-height)
 * for a cell — a position hash weighted by biome so hot biomes (desert,
 * jungle, savanna) show more seed-heads and cooler ones lean to the
 * plain/short tufts. Called by BOTH the cutout hit test and the colour
 * sample so they pick the same variant. */
static inline int tallgrass_slot(int wx, int wy, int wz) {
    int lx = wx - craft_world_origin_x, lz = wz - craft_world_origin_z;
    int biome = ((unsigned)lx < CRAFT_WORLD_X && (unsigned)lz < CRAFT_WORLD_Z)
              ? craft_world_biome[lz * CRAFT_WORLD_X + lx] : 0;
    uint32_t h = (uint32_t)(wx * 73856093) ^ (uint32_t)(wy * 19349663)
               ^ (uint32_t)(wz * 83492791);
    h ^= h >> 13; h *= 0x9E3779B1u; h ^= h >> 16;
    int r = (int)(h % 10);
    if (biome == 2 || biome == 7)        /* desert / savanna — dry, seedy */
        return (r < 2) ? 0 : (r < 7) ? 1 : 2;   /* ~20% A, 50% B, 30% C */
    if (biome == 6)                      /* jungle — lush, dark, no seeds */
        return (r < 5) ? 0 : 2;                 /* ~50% A, 50% C */
    return (r < 5) ? 0 : (r < 6) ? 1 : 2;       /* temperate: ~50% A, 10% B, 40% C */
}

/* Outlined cold-path helpers for trace_ray() -- keeping these out of the
 * force-inlined IRAM hot loop shrinks craft_render_strip and cuts float
 * register spilling on Xtensa's 16-register FPU. */
static __attribute__((noinline)) bool trace_cross_plant(
    Vec3 origin, Vec3 dir, float inv_x, float inv_z,
    int vx, int vy, int vz, BlockId blk, TraceHit *h)
{
    const uint16_t *ct = (blk == BLK_TALL_GRASS)
        ? craft_block_texture_slot(BLK_TALL_GRASS, tallgrass_slot(vx, vy, vz))
        : s_tex_ptr[blk][1];
    float best_ct = 1e30f; int best_face = -1;
    float best_u = 0.0f, best_v = 0.0f;
    if (dir.x != 0.0f) {
        float ta = ((float)vx + 0.5f - origin.x) * inv_x;
        if (ta > 0.0f) {
            float hy = origin.y + dir.y * ta;
            float hz = origin.z + dir.z * ta;
            if (hy >= (float)vy && hy <= (float)vy + 1.0f &&
                hz >= (float)vz && hz <= (float)vz + 1.0f) {
                float u = hz - (float)vz;
                float v = 1.0f - (hy - (float)vy);
                int tu = (int)(u * CRAFT_TEX_SIZE);
                int tv = (int)(v * CRAFT_TEX_SIZE);
                if (tu < 0) tu = 0; else if (tu >= CRAFT_TEX_SIZE) tu = CRAFT_TEX_SIZE - 1;
                if (tv < 0) tv = 0; else if (tv >= CRAFT_TEX_SIZE) tv = CRAFT_TEX_SIZE - 1;
                if (ct[tv * CRAFT_TEX_SIZE + tu] != CRAFT_CUTOUT_KEY) {
                    best_ct = ta; best_u = u; best_v = v;
                    best_face = (dir.x > 0.0f) ? FACE_NX : FACE_PX;
                }
            }
        }
    }
    if (dir.z != 0.0f) {
        float tb = ((float)vz + 0.5f - origin.z) * inv_z;
        if (tb > 0.0f && tb < best_ct) {
            float hx = origin.x + dir.x * tb;
            float hy = origin.y + dir.y * tb;
            if (hx >= (float)vx && hx <= (float)vx + 1.0f &&
                hy >= (float)vy && hy <= (float)vy + 1.0f) {
                float u = hx - (float)vx;
                float v = 1.0f - (hy - (float)vy);
                int tu = (int)(u * CRAFT_TEX_SIZE);
                int tv = (int)(v * CRAFT_TEX_SIZE);
                if (tu < 0) tu = 0; else if (tu >= CRAFT_TEX_SIZE) tu = CRAFT_TEX_SIZE - 1;
                if (tv < 0) tv = 0; else if (tv >= CRAFT_TEX_SIZE) tv = CRAFT_TEX_SIZE - 1;
                if (ct[tv * CRAFT_TEX_SIZE + tu] != CRAFT_CUTOUT_KEY) {
                    best_ct = tb; best_u = u; best_v = v;
                    best_face = (dir.z > 0.0f) ? FACE_NZ : FACE_PZ;
                }
            }
        }
    }
    if (best_face < 0) return false;
    PROF_INC(craft_prof_hits);
    h->hit = true;
    h->bx = vx; h->by = vy; h->bz = vz;
    h->fx = vx; h->fy = vy; h->fz = vz;
    h->face = best_face;
    h->blk = blk;
    h->t = best_ct;
    h->u = best_u; h->v = best_v;
    return true;
}

static __attribute__((noinline)) bool trace_panel_slab(
    Vec3 origin, Vec3 dir, float inv_x, float inv_y, float inv_z,
    int vx, int vy, int vz, int prev_vx, int prev_vy, int prev_vz,
    BlockId blk, TraceHit *h)
{
    int orient = craft_torches_lookup_orient(vx, vy, vz);
    float cx, cy, cz, hx, hy, hz;
    panel_slab(blk, orient, &cx, &cy, &cz, &hx, &hy, &hz);
    float pt = -1.0f, u = 0.0f, v = 0.0f; int pface = -1;
    if (hx <= hy && hx <= hz) {
        float tt = ((float)vx + cx - origin.x) * inv_x;
        if (tt > 0.0f) {
            float a = origin.z + dir.z * tt, b = origin.y + dir.y * tt;
            float a0 = (float)vz + cz - hz, b0 = (float)vy + cy - hy;
            if (a >= a0 && a <= a0 + 2*hz && b >= b0 && b <= b0 + 2*hy) {
                u = (a - a0) / (2*hz); v = 1.0f - (b - b0) / (2*hy);
                pt = tt; pface = (dir.x > 0.0f) ? FACE_NX : FACE_PX;
            }
        }
    } else if (hz <= hy && hz <= hx) {
        float tt = ((float)vz + cz - origin.z) * inv_z;
        if (tt > 0.0f) {
            float a = origin.x + dir.x * tt, b = origin.y + dir.y * tt;
            float a0 = (float)vx + cx - hx, b0 = (float)vy + cy - hy;
            if (a >= a0 && a <= a0 + 2*hx && b >= b0 && b <= b0 + 2*hy) {
                u = (a - a0) / (2*hx); v = 1.0f - (b - b0) / (2*hy);
                pt = tt; pface = (dir.z > 0.0f) ? FACE_NZ : FACE_PZ;
            }
        }
    } else {
        float tt = ((float)vy + cy - origin.y) * inv_y;
        if (tt > 0.0f) {
            float a = origin.x + dir.x * tt, b = origin.z + dir.z * tt;
            float a0 = (float)vx + cx - hx, b0 = (float)vz + cz - hz;
            if (a >= a0 && a <= a0 + 2*hx && b >= b0 && b <= b0 + 2*hz) {
                u = (a - a0) / (2*hx); v = (b - b0) / (2*hz);
                pt = tt; pface = (dir.y > 0.0f) ? FACE_NY : FACE_PY;
            }
        }
    }
    if (pface >= 0) {
        bool solid;
        if (blk == BLK_REDSTONE_WIRE || blk == BLK_REDSTONE_WIRE_ON) {
            uint8_t m = craft_torches_wire_connect_at(vx, vy, vz);
            float du = u - 0.5f, dv = v - 0.5f;
            float adu = du < 0 ? -du : du, adv = dv < 0 ? -dv : dv;
            solid = (adu < 0.11f && adv < 0.11f)
                 || ((m & 1) && du > 0 && adv < 0.07f)
                 || ((m & 2) && du < 0 && adv < 0.07f)
                 || ((m & 4) && dv > 0 && adu < 0.07f)
                 || ((m & 8) && dv < 0 && adu < 0.07f);
        } else {
            const uint16_t *ptex = s_tex_ptr[blk][s_face_slot[pface]];
            int tu = (int)(u * CRAFT_TEX_SIZE), tv = (int)(v * CRAFT_TEX_SIZE);
            if (tu < 0) tu = 0; else if (tu >= CRAFT_TEX_SIZE) tu = CRAFT_TEX_SIZE - 1;
            if (tv < 0) tv = 0; else if (tv >= CRAFT_TEX_SIZE) tv = CRAFT_TEX_SIZE - 1;
            solid = (ptex[tv * CRAFT_TEX_SIZE + tu] != CRAFT_CUTOUT_KEY);
        }
        if (solid) {
            PROF_INC(craft_prof_hits);
            h->hit = true;
            h->bx = vx; h->by = vy; h->bz = vz;
            h->fx = prev_vx; h->fy = prev_vy; h->fz = prev_vz;
            h->face = pface; h->blk = blk; h->t = pt;
            h->u = u; h->v = v;
            return true;
        }
    }
    return false;
}

static __attribute__((noinline)) void trace_water_entry(
    Vec3 origin, Vec3 dir, float t, int face, TraceHit *h)
{
    float hx = origin.x + dir.x * t;
    float hy = origin.y + dir.y * t;
    float hz = origin.z + dir.z * t;
    switch (face) {
        case FACE_PX: case FACE_NX:
            h->water_u = hz - fast_floorf(hz);
            h->water_v = 1.0f - (hy - fast_floorf(hy));
            break;
        case FACE_PY: case FACE_NY:
            h->water_u = hx - fast_floorf(hx);
            h->water_v = hz - fast_floorf(hz);
            break;
        default:
            h->water_u = hx - fast_floorf(hx);
            h->water_v = 1.0f - (hy - fast_floorf(hy));
            break;
    }
    h->water_face = face;
}

#define DDA_SHIFT 16
#define DDA_SCALE 65536.0f
#define DDA_INV_SCALE (1.0f / 65536.0f)
#define DDA_INF   0x70000000

/* Dedicated IRAM raycaster entry point — taking TraceHit* avoids 64-byte
 * return-by-value ROM memcpy calls and frees all Xtensa integer/float
 * registers for the Q16.16 fine-DDA loop. */
CRAFT_RENDER_HOT
static __attribute__((noinline)) void trace_ray_ptr(
    Vec3 origin, Vec3 dir, bool stop_at_water, TraceHit * __restrict__ h)
{
    h->hit = false;
    h->passed_water = false;
    h->passed_glass = false;

    int sx = (dir.x > 0.0f) ? 1 : (dir.x < 0.0f ? -1 : 0);
    int sy = (dir.y > 0.0f) ? 1 : (dir.y < 0.0f ? -1 : 0);
    int sz = (dir.z > 0.0f) ? 1 : (dir.z < 0.0f ? -1 : 0);
    float inv_x = (fast_fabsf(dir.x) > 1e-6f) ? fast_recipf(dir.x) : 1e30f;
    float inv_y = (fast_fabsf(dir.y) > 1e-6f) ? fast_recipf(dir.y) : 1e30f;
    float inv_z = (fast_fabsf(dir.z) > 1e-6f) ? fast_recipf(dir.z) : 1e30f;
    if (fast_fabsf(dir.x) <= 1e-6f) sx = 0;
    if (fast_fabsf(dir.y) <= 1e-6f) sy = 0;
    if (fast_fabsf(dir.z) <= 1e-6f) sz = 0;

    /* Skip coarse DDA entirely when the camera starts at or below local tile
     * terrain (iteration 0 would break immediately with t_enter = 0). */
    float t_enter = 0.0f;
    if (s_coarse_skip && !stop_at_water && origin.y > s_orig_tile_top) {
        float oy = origin.y;
        int cgx = s_orig_cgx;
        int cgz = s_orig_cgz;
        const int CM = 1 << CM_SHIFT;
        float tnx = (sx > 0) ? (s_orig_dx_pos * inv_x)
                  : (sx < 0 ? (s_orig_dx_neg * inv_x) : 1e30f);
        float tnz = (sz > 0) ? (s_orig_dz_pos * inv_z)
                  : (sz < 0 ? (s_orig_dz_neg * inv_z) : 1e30f);
        float tdx = (sx != 0) ? (float)CM * fast_fabsf(inv_x) : 1e30f;
        float tdz = (sz != 0) ? (float)CM * fast_fabsf(inv_z) : 1e30f;
        float t_in = 0.0f;
        for (int guard = CGX + CGZ + 2; guard > 0; guard--) {
            if ((unsigned)cgx >= (unsigned)CGX ||
                (unsigned)cgz >= (unsigned)CGZ) break;
            float t_exit = tnx < tnz ? tnx : tnz;
            if (t_exit > CRAFT_MAX_DIST) t_exit = CRAFT_MAX_DIST;
            float y_in  = oy + dir.y * t_in;
            float y_out = oy + dir.y * t_exit;
            float ymin  = y_in < y_out ? y_in : y_out;
            if (ymin > (float)s_cmax[cgz * CGX + cgx] + 1.0f) {
                if (tnx < tnz) { t_in = tnx; tnx += tdx; cgx += sx; }
                else           { t_in = tnz; tnz += tdz; cgz += sz; }
                if (t_in >= CRAFT_MAX_DIST) return;
                continue;
            }
            break;
        }
        t_enter = t_in;
    }

    int vx, vy, vz;
    if (t_enter > 2.0f) {
        t_enter -= 2.0f;
        vx = (int)fast_floorf(origin.x + dir.x * t_enter);
        vy = (int)fast_floorf(origin.y + dir.y * t_enter);
        vz = (int)fast_floorf(origin.z + dir.z * t_enter);
    } else if (!stop_at_water) {
        vx = s_orig_vx;
        vy = s_orig_vy;
        vz = s_orig_vz;
    } else {
        vx = (int)fast_floorf(origin.x);
        vy = (int)fast_floorf(origin.y);
        vz = (int)fast_floorf(origin.z);
    }

    int vy_break = (sy >= 0) ? s_world_max_top : (CRAFT_WORLD_Y - 1);
    if (sy >= 0 && vy > vy_break) return;

    int x_left = (sx > 0) ? craft_world_origin_x + CRAFT_WORLD_X - vx
               : (sx < 0) ? vx - craft_world_origin_x + 1
                          : CRAFT_MAX_STEPS + 1;
    int y_left = (sy > 0) ? vy_break - vy + 1
               : (sy < 0) ? vy + 1
                          : CRAFT_MAX_STEPS + 1;
    int z_left = (sz > 0) ? craft_world_origin_z + CRAFT_WORLD_Z - vz
               : (sz < 0) ? vz - craft_world_origin_z + 1
                          : CRAFT_MAX_STEPS + 1;
    if (x_left <= 0 || y_left <= 0 || z_left <= 0) return;

    /* Convert fine-DDA stepping parameters to Q16.16 fixed-point integers so
     * the inner air-stepping loop uses single-cycle integer adds/compares. */
    const int32_t t_limit = (int32_t)(CRAFT_MAX_DIST * DDA_SCALE);
    int32_t it_max_x = DDA_INF, it_delta_x = 0;
    int32_t it_max_y = DDA_INF, it_delta_y = 0;
    int32_t it_max_z = DDA_INF, it_delta_z = 0;

    if (sx != 0) {
        float tmx = ((sx > 0 ? (float)(vx + 1) : (float)vx) - origin.x) * inv_x;
        if (tmx <= CRAFT_MAX_DIST) {
            if (tmx < 0.0f) tmx = 0.0f;
            float tdx = (float)sx * inv_x;
            it_max_x = (int32_t)(tmx * DDA_SCALE);
            it_delta_x = (tdx > CRAFT_MAX_DIST) ? (t_limit + 1) : (int32_t)(tdx * DDA_SCALE);
        }
    }
    if (sy != 0) {
        float tmy = ((sy > 0 ? (float)(vy + 1) : (float)vy) - origin.y) * inv_y;
        if (tmy <= CRAFT_MAX_DIST) {
            if (tmy < 0.0f) tmy = 0.0f;
            float tdy = (float)sy * inv_y;
            it_max_y = (int32_t)(tmy * DDA_SCALE);
            it_delta_y = (tdy > CRAFT_MAX_DIST) ? (t_limit + 1) : (int32_t)(tdy * DDA_SCALE);
        }
    }
    if (sz != 0) {
        float tmz = ((sz > 0 ? (float)(vz + 1) : (float)vz) - origin.z) * inv_z;
        if (tmz <= CRAFT_MAX_DIST) {
            if (tmz < 0.0f) tmz = 0.0f;
            float tdz = (float)sz * inv_z;
            it_max_z = (int32_t)(tmz * DDA_SCALE);
            it_delta_z = (tdz > CRAFT_MAX_DIST) ? (t_limit + 1) : (int32_t)(tdz * DDA_SCALE);
        }
    }

    int lx0 = vx - craft_world_origin_x;
    int lz0 = vz - craft_world_origin_z;
    int idx = (vy * CRAFT_WORLD_Z + lz0) * CRAFT_WORLD_X + lx0;
    const int idx_step_x = sx;
    const int idx_step_y = sy * (CRAFT_WORLD_X * CRAFT_WORLD_Z);
    const int idx_step_z = sz * CRAFT_WORLD_X;
    const int vx0 = vx, vy0 = vy, vz0 = vz;
    const int x_left0 = x_left, y_left0 = y_left, z_left0 = z_left;
    const uint8_t * __restrict__ blocks = craft_world_blocks;
    const uint8_t * __restrict__ bclass = s_block_class;

    PROF_INC(craft_prof_rays);
    for (int step = 0; step < CRAFT_MAX_STEPS; step++) {
        PROF_INC(craft_prof_steps);
        int32_t it;
        int axis;
        if (it_max_x < it_max_y && it_max_x < it_max_z) {
            it = it_max_x;
            it_max_x += it_delta_x;
            idx += idx_step_x;
            axis = 0;
            if (--x_left == 0) break;
        } else if (it_max_y < it_max_z) {
            it = it_max_y;
            it_max_y += it_delta_y;
            idx += idx_step_y;
            axis = 1;
            if (--y_left == 0) break;
        } else {
            it = it_max_z;
            it_max_z += it_delta_z;
            idx += idx_step_z;
            axis = 2;
            if (--z_left == 0) break;
        }

        if (it > t_limit) break;
        BlockId blk = (BlockId)blocks[idx];
        if (blk == BLK_AIR) { PROF_INC(craft_prof_air); continue; }

        uint8_t cls = bclass[blk];
        if (!stop_at_water && cls == BCLASS_SPRITE3D) continue;
        if (!stop_at_water && cls == BCLASS_GLASS) {
            h->passed_glass = true;
            continue;
        }

        int cur_vx = vx0 + (x_left0 - x_left) * sx;
        int cur_vy = vy0 + (y_left0 - y_left) * sy;
        int cur_vz = vz0 + (z_left0 - z_left) * sz;
        int prev_vx = cur_vx, prev_vy = cur_vy, prev_vz = cur_vz;
        int face;
        if (axis == 0)      { face = (sx > 0) ? FACE_NX : FACE_PX; prev_vx -= sx; }
        else if (axis == 1) { face = (sy > 0) ? FACE_NY : FACE_PY; prev_vy -= sy; }
        else                { face = (sz > 0) ? FACE_NZ : FACE_PZ; prev_vz -= sz; }
        float t = (float)it * DDA_INV_SCALE;

        if (__builtin_expect(cls != BCLASS_NORMAL, 0)) {
            if (cls == BCLASS_WATER && !stop_at_water) {
                if (!h->passed_water) {
                    trace_water_entry(origin, dir, t, face, h);
                }
                h->passed_water = true;
                continue;
            }
            if (cls == BCLASS_CROSS) {
                if (!s_groundcover && blk != BLK_VINE && blk != BLK_FLOWER_VINE) continue;
                if (!stop_at_water) {
                    if (trace_cross_plant(origin, dir, inv_x, inv_z,
                                          cur_vx, cur_vy, cur_vz, blk, h))
                        return;
                    continue;
                }
            } else if (cls == BCLASS_PANEL && !stop_at_water) {
                if (trace_panel_slab(origin, dir, inv_x, inv_y, inv_z,
                                     cur_vx, cur_vy, cur_vz,
                                     prev_vx, prev_vy, prev_vz, blk, h))
                    return;
                continue;
            }
        }

        float hx = origin.x + dir.x * t;
        float hy = origin.y + dir.y * t;
        float hz = origin.z + dir.z * t;
        float u, v;
        if (axis == 0) {
            u = hz - fast_floorf(hz); v = 1.0f - (hy - fast_floorf(hy));
        } else if (axis == 1) {
            u = hx - fast_floorf(hx); v = hz - fast_floorf(hz);
        } else {
            u = hx - fast_floorf(hx); v = 1.0f - (hy - fast_floorf(hy));
        }
        if (cls == BCLASS_CUBE && !stop_at_water) {
            const uint16_t *lt = s_tex_ptr[blk][s_face_slot[face]];
            int tu = (int)(u * CRAFT_TEX_SIZE), tv = (int)(v * CRAFT_TEX_SIZE);
            if (tu < 0) tu = 0; else if (tu >= CRAFT_TEX_SIZE) tu = CRAFT_TEX_SIZE - 1;
            if (tv < 0) tv = 0; else if (tv >= CRAFT_TEX_SIZE) tv = CRAFT_TEX_SIZE - 1;
            if (lt[tv * CRAFT_TEX_SIZE + tu] == CRAFT_CUTOUT_KEY) continue;
        }

        PROF_INC(craft_prof_hits);
        h->hit = true;
        h->bx = cur_vx; h->by = cur_vy; h->bz = cur_vz;
        h->fx = prev_vx; h->fy = prev_vy; h->fz = prev_vz;
        h->face = face;
        h->blk = blk;
        h->t = t;
        h->u = u; h->v = v;
        return;
    }
    PROF_INC(craft_prof_maxed);
}

CraftRayHit craft_render_pick(const CraftCamera *cam) {
    float cy = cosf(cam->yaw),  sy = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    Vec3 fwd = v3(sy * cp, sp, cy * cp);
    TraceHit h;
    trace_ray_ptr(cam->pos, fwd, true, &h);
    CraftRayHit r = (CraftRayHit){0};
    r.hit = h.hit;
    r.bx = h.bx; r.by = h.by; r.bz = h.bz;
    r.fx = h.fx; r.fy = h.fy; r.fz = h.fz;
    r.face = h.face;
    r.distance = h.t;
    return r;
}

/* Per-frame camera basis. */
static Vec3  s_fwd, s_right, s_up;
static float s_fov_tan_v;
static float s_fov_tan_h;

/* Per-column basis: col_basis[px] = fwd + right * vx[px]. Recomputed
 * each strip render — both strips of one frame share the same basis. */
static Vec3  s_col_basis[CRAFT_FB_W];
static bool  s_col_basis_valid;

#ifdef CRAFT_RAYLEN_LUT
/* Ray magnitude is rotation-independent because fwd/right/up are orthogonal:
 * |fwd + right*vx + up*vy| = sqrt(1 + vx^2 + vy^2). Screen coordinates are
 * symmetric, so one quadrant covers the whole frame. At 128x128 this costs
 * 16 KB and removes a sqrtf helper call from almost every hit pixel. */
static float s_ray_len_lut[(CRAFT_FB_H + 1) / 2][(CRAFT_FB_W + 1) / 2];
static uint8_t s_ray_x_index[CRAFT_FB_W];
static uint8_t s_ray_y_index[CRAFT_FB_H];
static float s_ray_len_fov = -1.0f;

static void update_ray_len_lut(float fov) {
    if (fov == s_ray_len_fov) return;
    s_ray_len_fov = fov;
    for (int px = 0; px < CRAFT_FB_W; px++) {
        int dx = px * 2 - CRAFT_FB_W + 1;
        if (dx < 0) dx = -dx;
        s_ray_x_index[px] = (uint8_t)(dx >> 1);
    }
    for (int py = 0; py < CRAFT_FB_H; py++) {
        int dy = py * 2 - CRAFT_FB_H + 1;
        if (dy < 0) dy = -dy;
        s_ray_y_index[py] = (uint8_t)(dy >> 1);
    }
    for (int iy = 0; iy < (CRAFT_FB_H + 1) / 2; iy++) {
        int dy = (CRAFT_FB_H & 1) ? iy * 2 : iy * 2 + 1;
        float vy = ((float)dy / (float)CRAFT_FB_H) * s_fov_tan_v;
        for (int ix = 0; ix < (CRAFT_FB_W + 1) / 2; ix++) {
            int dx = (CRAFT_FB_W & 1) ? ix * 2 : ix * 2 + 1;
            float vx = ((float)dx / (float)CRAFT_FB_W) * s_fov_tan_h;
            s_ray_len_lut[iy][ix] = sqrtf(1.0f + vx * vx + vy * vy);
        }
    }
}
#endif

static void update_basis(const CraftCamera *cam) {
    float cy = cosf(cam->yaw),  sy = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    s_fwd   = v3(sy * cp, sp, cy * cp);
    s_right = v3(cy, 0.0f, -sy);
    s_up    = v3(
        s_fwd.y * s_right.z - s_fwd.z * s_right.y,
        s_fwd.z * s_right.x - s_fwd.x * s_right.z,
        s_fwd.x * s_right.y - s_fwd.y * s_right.x);
    s_fov_tan_v = tanf(cam->fov * 0.5f);
    /* fov is vertical; widen the horizontal half-angle by the aspect ratio so
     * pixels stay square. CRAFT_FB_W==CRAFT_FB_H (device) leaves this a no-op;
     * a wide framebuffer (Android) gets a correctly wider horizontal view. */
    s_fov_tan_h = s_fov_tan_v * ((float)CRAFT_FB_W / (float)CRAFT_FB_H);

#ifdef CRAFT_RAYLEN_LUT
    update_ray_len_lut(cam->fov);
#endif

    /* Precompute per-column horizontal ray. */
    for (int px = 0; px < CRAFT_FB_W; px++) {
        float ndc_x = ((float)(px * 2 - CRAFT_FB_W + 1) / (float)CRAFT_FB_W);
        float vx = ndc_x * s_fov_tan_h;
        s_col_basis[px].x = s_fwd.x + s_right.x * vx;
        s_col_basis[px].y = s_fwd.y + s_right.y * vx;
        s_col_basis[px].z = s_fwd.z + s_right.z * vx;
    }
    s_col_basis_valid = true;
}

CRAFT_HOT
void craft_render_begin(const CraftCamera *cam) {
    extern void *rg_alloc(size_t size, uint32_t caps);
    /* Both arrays are touched in the per-pixel hot path. Keep them in
     * internal SRAM; MEM_SLOW placed the z-buffer in PSRAM. */
    if (!craft_zbuf) {
        craft_zbuf = rg_alloc(CRAFT_FB_W * CRAFT_FB_H, 2 | 64);
        if (!craft_zbuf)
            craft_zbuf = rg_alloc(CRAFT_FB_W * CRAFT_FB_H, 1);
    }
    static bool s_block_class_attempted = false;
    if (!s_block_class_attempted) {
        s_block_class_attempted = true;
        uint8_t *fast_class = rg_alloc(sizeof(s_block_class_init), 2 | 64);
        if (fast_class) {
            memcpy(fast_class, s_block_class_init, sizeof(s_block_class_init));
            s_block_class = fast_class;
        }
    }
    if (!s_tex_ptr_ready) {
        for (int b = 0; b < BLK_COUNT; b++) {
            s_tex_ptr[b][0] = craft_block_texture((BlockId)b, FACE_PY);
            s_tex_ptr[b][1] = craft_block_texture((BlockId)b, FACE_PZ);
            s_tex_ptr[b][2] = craft_block_texture((BlockId)b, FACE_NY);
        }
        s_tex_ptr_ready = true;
    } else {
        /* Refresh only animated tiles (water, lava, portal). */
        const uint16_t *wt = craft_block_texture(BLK_WATER_L0, FACE_PY);
        const uint16_t *ws = craft_block_texture(BLK_WATER_L0, FACE_PZ);
        const uint16_t *wb = craft_block_texture(BLK_WATER_L0, FACE_NY);
        s_tex_ptr[BLK_WATER_L0][0] = wt;
        s_tex_ptr[BLK_WATER_L0][1] = ws;
        s_tex_ptr[BLK_WATER_L0][2] = wb;
        for (int b = BLK_WATER_L1; b <= BLK_WATER_L7; b++) {
            s_tex_ptr[b][0] = wt;
            s_tex_ptr[b][1] = ws;
            s_tex_ptr[b][2] = wb;
        }
        const uint16_t *lv = craft_block_texture(BLK_LAVA, FACE_PY);
        s_tex_ptr[BLK_LAVA][0] = s_tex_ptr[BLK_LAVA][1] = s_tex_ptr[BLK_LAVA][2] = lv;
        for (int b = BLK_LAVA_L1; b <= BLK_LAVA_L3; b++) {
            s_tex_ptr[b][0] = s_tex_ptr[b][1] = s_tex_ptr[b][2] = lv;
        }
        const uint16_t *pt = craft_block_texture(BLK_PORTAL, FACE_PY);
        s_tex_ptr[BLK_PORTAL][0] = s_tex_ptr[BLK_PORTAL][1] = s_tex_ptr[BLK_PORTAL][2] = pt;
    }

    update_basis(cam);
    /* Light each face's base shade by current brightness. */
    for (int i = 0; i < 6; i++) {
        int v = (int)face_shade[i] * s_brightness_q8 >> 8;
        if (v > 256) v = 256;
        s_face_shade_lit[i] = (uint16_t)v;
    }
    rebuild_sky_row();
    /* Tallest solid cell anywhere in the window — the sky early-out in
     * trace_ray uses it to terminate rays that travel only through the
     * empty air above all terrain (the bulk of the cost on open/horizon
     * views, where 80% of rays otherwise step the full distance and hit
     * nothing). One 4 KB scan per frame; trivially cheap vs the steps it
     * saves. */
    {
        const uint8_t *sh = craft_world_skyheight;
        memset(s_cmax, 0, sizeof s_cmax);
        int mx = 0;
        for (int lz = 0; lz < CRAFT_WORLD_Z; lz++) {
            int crow = (lz >> CM_SHIFT) * CGX;
            const uint8_t *srow = &sh[lz * CRAFT_WORLD_X];
            for (int lx = 0; lx < CRAFT_WORLD_X; lx++) {
                int v = srow[lx];
                /* skyheight excludes non-sky-blocking decoration (flowers
                 * / tall grass sit one cell above the surface). Bump the
                 * coarse top to cover such a cell so the empty-space skip
                 * doesn't jump the ray clean past it. One extra read per
                 * column — cheap vs the steps the skip saves. */
                if (v + 1 < CRAFT_WORLD_Y &&
                    craft_world_blocks[((v + 1) * CRAFT_WORLD_Z + lz)
                                       * CRAFT_WORLD_X + lx] != BLK_AIR)
                    v += 1;
                if (v > mx) mx = v;
                int ci = crow + (lx >> CM_SHIFT);
                if (v > s_cmax[ci]) s_cmax[ci] = (uint8_t)v;
            }
        }
        s_world_max_top = mx;
    }
    /* Hoist camera-origin coarse/fine DDA constants once per frame. */
    s_orig_vx = (int)fast_floorf(cam->pos.x);
    s_orig_vy = (int)fast_floorf(cam->pos.y);
    s_orig_vz = (int)fast_floorf(cam->pos.z);
    s_orig_cgx = (s_orig_vx - craft_world_origin_x) >> CM_SHIFT;
    s_orig_cgz = (s_orig_vz - craft_world_origin_z) >> CM_SHIFT;
    s_orig_tile_top = ((unsigned)s_orig_cgx < (unsigned)CGX &&
                       (unsigned)s_orig_cgz < (unsigned)CGZ)
        ? ((float)s_cmax[s_orig_cgz * CGX + s_orig_cgx] + 1.0f)
        : -1.0f;
    s_orig_dx_pos = (float)(((s_orig_cgx + 1) << CM_SHIFT) + craft_world_origin_x) - cam->pos.x;
    s_orig_dx_neg = (float)((s_orig_cgx << CM_SHIFT) + craft_world_origin_x) - cam->pos.x;
    s_orig_dz_pos = (float)(((s_orig_cgz + 1) << CM_SHIFT) + craft_world_origin_z) - cam->pos.z;
    s_orig_dz_neg = (float)((s_orig_cgz << CM_SHIFT) + craft_world_origin_z) - cam->pos.z;

    /* Precompute cloud RGB (5/6/5 channel scale) once per frame. */
    {
        int cr = 230, cg = 230, cb = 240;
        if (s_sun_y < 0.3f && s_sun_y > -0.3f) {
            float glow = 1.0f - fast_fabsf(s_sun_y) * (1.0f / 0.3f);
            cr = (int)(cr + (255 - cr) * glow);
            cg = (int)(cg + (150 - cg) * glow);
            cb = (int)(cb + ( 90 - cb) * glow);
        }
        s_cloud_r = cr >> 3;
        s_cloud_g = cg >> 2;
        s_cloud_b = cb >> 3;
        s_cloud_side_r = ((cr * 6) >> 3) >> 3;
        s_cloud_side_g = ((cg * 6) >> 3) >> 2;
        s_cloud_side_b = ((cb * 6) >> 3) >> 3;
    }
    /* Precompute the exact condition used by the cave-mouth lighting lift:
     * whether any valid neighbour has open sky below the hit Y. */
    for (int lz = 0; lz < CRAFT_WORLD_Z; lz++) {
        for (int lx = 0; lx < CRAFT_WORLD_X; lx++) {
            int min_sh = CRAFT_WORLD_Y - 1;
            for (int dz = -1; dz <= 1; dz++) {
                int nz = lz + dz;
                if ((unsigned)nz >= CRAFT_WORLD_Z) continue;
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = lx + dx;
                    if ((unsigned)nx >= CRAFT_WORLD_X) continue;
                    int sh = craft_world_skyheight[nz * CRAFT_WORLD_X + nx];
                    if (sh < min_sh) min_sh = sh;
                }
            }
            s_sky_min9[lz * CRAFT_WORLD_X + lx] = (uint8_t)min_sh;
        }
    }
    if (s_interlace_enabled) s_interlace_phase ^= 1;
}

CRAFT_HOT
/* --- Procedural cloud volume ------------------------------------
 *
 * Vanilla Minecraft clouds are flat-bottomed 3D prisms ~4 blocks
 * thick and ~12×12 blocks wide, built from individual square
 * pieces. We mimic that with a 4-block slab between Y=CLOUD_Y_BOT
 * and Y=CLOUD_Y_TOP, populated by a hash bitmap on an 8-block
 * grid (~40% coverage).
 *
 * Per upward ray: compute the two plane intersections t_bot/t_top,
 * then sample the hash at 3 evenly-spaced points between them.
 * If any sample hits a cloud cell, paint the pixel — the same
 * sampling renders the side walls of the boxes from below, which
 * is what gives clouds their characteristic Minecraft silhouette.
 *
 * Cost is ~40-50 cycles per sky pixel that survives the gating
 * (upward + below-cloud + not-deep-night).
 */
#define CLOUD_Y_BOT       110.0f
#define CLOUD_Y_TOP       114.0f
#define CLOUD_FINE         16.0f       /* fine cell — visible square edge */
#define CLOUD_COARSE       64.0f       /* coarse region — clump scale */
#define CLOUD_INV_FINE     (1.0f / CLOUD_FINE)
#define CLOUD_INV_COARSE   (1.0f / CLOUD_COARSE)

INLINE_HOT uint32_t cloud_hash(int x, int z) {
    uint32_t h = (uint32_t)x * 374761393u ^ (uint32_t)z * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Sample the cloud volume at world position (wx, wz).
 *
 * Two-scale clumping so clouds form connected patches instead of
 * white-noise speckle:
 *   1. Coarse 64-block region passes ~55 % of the time → roughly
 *      half the sky is "cloudy zones", the rest is open sky.
 *   2. Within a cloudy zone, the 16-block fine cell passes ~70 % →
 *      bulky connected blobs with the occasional internal gap that
 *      reads as classic Minecraft cloud silhouette.
 * Net coverage ≈ 38 %, organised into 64-block patches. */
INLINE_HOT bool cloud_at(float wx, float wz) {
    int gcx = (int)fast_floorf(wx * CLOUD_INV_COARSE);
    int gcz = (int)fast_floorf(wz * CLOUD_INV_COARSE);
    uint32_t gh = cloud_hash(gcx + 0x9E37, gcz - 0x517C);
    if ((gh & 0xFF) < 0x73) return false;   /* ~55 % regions are cloudy */

    int cx = (int)fast_floorf(wx * CLOUD_INV_FINE);
    int cz = (int)fast_floorf(wz * CLOUD_INV_FINE);
    uint32_t h = cloud_hash(cx, cz);
    return (h & 0xFF) < 0xB3;               /* ~70 % fine cells solid */
}

#define CLOUD_MAX_T       200.0f      /* fog horizon for cloud rays */

static __attribute__((noinline)) uint16_t cloud_overlay_slow(
    uint16_t sky_c, Vec3 origin, Vec3 dir)
{
    float inv_dy = fast_recipf(dir.y);
    float t_bot = (CLOUD_Y_BOT - origin.y) * inv_dy;
    if (t_bot > CLOUD_MAX_T) return sky_c;

    float wx0 = origin.x + dir.x * t_bot + s_cloud_drift;
    float wz0 = origin.z + dir.z * t_bot;
    bool hit_bottom = cloud_at(wx0, wz0);
    float t_hit;
    bool side_face;

    if (hit_bottom) {
        t_hit = t_bot;
        side_face = false;
    } else {
        float t_top = (CLOUD_Y_TOP - origin.y) * inv_dy;
        float t_mid = (t_bot + t_top) * 0.5f;
        float wx1 = origin.x + dir.x * t_mid + s_cloud_drift;
        float wz1 = origin.z + dir.z * t_mid;
        if (!cloud_at(wx1, wz1)) return sky_c;
        t_hit = t_mid;
        side_face = true;
    }

    float dist_fade = 1.0f - (t_hit * (1.0f / CLOUD_MAX_T));
    if (dist_fade < 0.10f) return sky_c;
    if (dist_fade > 1.0f) dist_fade = 1.0f;

    int cr = side_face ? s_cloud_side_r : s_cloud_r;
    int cg = side_face ? s_cloud_side_g : s_cloud_g;
    int cb = side_face ? s_cloud_side_b : s_cloud_b;

    int sr = (sky_c >> 11) & 0x1F;
    int sg = (sky_c >>  5) & 0x3F;
    int sb =  sky_c        & 0x1F;
    int alpha = (int)(dist_fade * 220.0f);
    int r = sr + (((cr - sr) * alpha) >> 8);
    int g = sg + (((cg - sg) * alpha) >> 8);
    int b = sb + (((cb - sb) * alpha) >> 8);
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

INLINE_HOT uint16_t cloud_overlay(uint16_t sky_c, Vec3 origin, Vec3 dir) {
    if (dir.y <= 0.08f) return sky_c;
    if (origin.y >= CLOUD_Y_BOT - 0.5f) return sky_c;
    if (s_sun_y < -0.30f) return sky_c;
    return cloud_overlay_slow(sky_c, origin, dir);
}

/* Outlined rare-block texel sampling (tall grass, lava/ice D4 shuffle, ice
 * macro noise, repeater delay indicator) to keep craft_render_strip compact. */
static __attribute__((noinline)) uint16_t sample_special_block(
    const TraceHit *h, const uint16_t *tex, int tu, int tv,
    int *ice_fx, int *ice_fz, int *ice_m)
{
    if (h->blk == BLK_TALL_GRASS) {
        const uint16_t *tg = craft_block_texture_slot(
            BLK_TALL_GRASS, tallgrass_slot(h->bx, h->by, h->bz));
        return tg[tv * CRAFT_TEX_SIZE + tu];
    }
    uint16_t c;
    if (craft_is_lava_id((uint8_t)h->blk) || h->blk == BLK_ICE) {
        uint32_t hsh = (uint32_t)(h->fx * 73856093)
                     ^ (uint32_t)(h->fy * 19349663)
                     ^ (uint32_t)(h->fz * 83492791);
        hsh ^= hsh >> 13; hsh *= 0x9E3779B1u; hsh ^= hsh >> 16;
        int u = tu, v = tv;
        if (hsh & 0x400) { int t = u; u = v; v = t; }
        if (hsh & 0x100) u = (CRAFT_TEX_SIZE - 1) - u;
        if (hsh & 0x200) v = (CRAFT_TEX_SIZE - 1) - v;
        u = (u + (int)(hsh        & (CRAFT_TEX_SIZE - 1))) & (CRAFT_TEX_SIZE - 1);
        v = (v + (int)((hsh >> 4) & (CRAFT_TEX_SIZE - 1))) & (CRAFT_TEX_SIZE - 1);
        c = tex[v * CRAFT_TEX_SIZE + u];
        if (h->blk == BLK_ICE) {
            if (h->fx != *ice_fx || h->fz != *ice_fz) {
                *ice_m = ice_macro_q8(h->fx, h->fz);
                *ice_fx = h->fx; *ice_fz = h->fz;
            }
            int m = *ice_m;
            int r = ((c >> 11) & 0x1F) * m >> 8;
            int g = ((c >>  5) & 0x3F) * m >> 8;
            int b = ( c        & 0x1F) * m >> 8;
            if (r > 31) r = 31; if (g > 63) g = 63; if (b > 31) b = 31;
            c = (uint16_t)((r << 11) | (g << 5) | b);
        }
        return c;
    }
    c = tex[tv * CRAFT_TEX_SIZE + tu];
    if ((h->blk == BLK_DELAY || h->blk == BLK_DELAY_ON) &&
        h->face == FACE_PY && tu >= 6 && tu <= 9) {
        int setting = (craft_torches_lookup_orient(h->fx, h->fy, h->fz) >> 3) & 0x03;
        int slide_v = 4 + setting * 3;
        if ((tv >= 1 && tv <= 2) || (tv >= slide_v && tv <= slide_v + 1))
            c = (h->blk == BLK_DELAY_ON)
                  ? (uint16_t)((31u << 11) | (20u << 5) | 10u)
                  : (uint16_t)((18u << 11) | (7u  << 5) | 3u);
    }
    return c;
}

static __attribute__((noinline)) uint16_t shade_bloom_block(
    const TraceHit *h, uint16_t c)
{
    int gg = (c >> 5) & 0x3F, rr = (c >> 11) & 0x1F, bb = c & 0x1F;
    if ((gg >> 1) > rr && (gg >> 1) >= bb) {
        int blx = h->fx - craft_world_origin_x;
        int blz = h->fz - craft_world_origin_z;
        if ((unsigned)blx < CRAFT_WORLD_X && (unsigned)blz < CRAFT_WORLD_Z)
            return biome_tint(c, s_biome_tint[craft_world_biome[blz * CRAFT_WORLD_X + blx]]);
        return c;
    }
    if (h->blk == BLK_FLOWER_VINE) {
        uint32_t bh = (uint32_t)((h->bx >> 2) * 73856093)
                    ^ (uint32_t)((h->by >> 2) * 19349663)
                    ^ (uint32_t)((h->bz >> 2) * 83492791);
        bh ^= bh >> 13; bh *= 0x9E3779B1u; bh ^= bh >> 16;
        return s_vine_bloom[bh & 3];
    }
    int blx = h->bx - craft_world_origin_x;
    int blz = h->bz - craft_world_origin_z;
    int biome = ((unsigned)blx < CRAFT_WORLD_X && (unsigned)blz < CRAFT_WORLD_Z)
              ? craft_world_biome[blz * CRAFT_WORLD_X + blx] : 0;
    if (biome == CRAFT_BIOME_SAVANNA) return s_acacia_bloom;
    uint32_t bh = (uint32_t)((h->bx >> 3) * 73856093)
                ^ (uint32_t)((h->bz >> 3) * 83492791);
    bh ^= bh >> 13; bh *= 0x9E3779B1u; bh ^= bh >> 16;
    return s_leaf_bloom[bh & 3];
}

/* Compact 16-byte per-pixel record for edge-aware 2x2 adaptive raycasting.
 * Two rows fit in 4 KB of stack. When two spanning pixels hit the exact same
 * opaque (bx, by, bz, face) or both hit open sky, the interior pixel skips the
 * DDA ray and interpolates UV/depth directly at full 128x128 resolution. */
enum {
    ROW_HIT_SOLID  = 1 << 0,
    ROW_HIT_INTERP = 1 << 1,
    ROW_HIT_CLOUD  = 1 << 2,
    ROW_HIT_HUD    = 1 << 3,
};

typedef struct {
    int16_t  bx, by, bz;
    uint8_t  blk;
    uint8_t  face;
    uint8_t  flags;
    uint8_t  z_q;
    uint16_t u_q15;      /* solid: u*32768; sky: final RGB565 pixel */
    uint16_t v_q15;      /* solid: v*32768 */
    uint16_t t_q10;      /* solid: t*1024  */
    uint16_t shade_v;    /* cached face_shade_v (0..256) */
    uint16_t biome_tgt;  /* cached biome tint RGB565 (0 if off-window) */
} RowHit;

static inline uint16_t apply_underwater(uint16_t out) {
    int r1 = (out >> 11) & 0x1F, g1 = (out >> 5) & 0x3F, b1 = out & 0x1F;
    r1 = (r1 * 85) >> 8;
    g1 = (g1 + 20) >> 1;
    b1 = (b1 + 28) >> 1;
    if (b1 > 31) b1 = 31;
    return (uint16_t)((r1 << 11) | (g1 << 5) | b1);
}

static inline int compute_face_shade(
    const CraftCamera *cam, int fx, int fy, int fz, int face,
    int lx, int lz, bool in_win, int col_idx,
    const uint8_t * __restrict__ skyheight,
    const uint8_t * __restrict__ lightmap)
{
    int face_shade_v;
    int eff_depth;
    if (!in_win) {
        eff_depth = -1;
    } else {
        int own_sh = skyheight[col_idx];
        eff_depth = own_sh - fy;
        if (eff_depth >= 4 && s_sky_min9[col_idx] < fy)
            eff_depth = 2;
    }
    if (eff_depth <= 0) {
        face_shade_v = s_face_shade_lit[face];
    } else {
        int shade_factor;
        if      (eff_depth <= 2) shade_factor = 180;
        else if (eff_depth <= 5) shade_factor = 130;
        else if (eff_depth <= 9) shade_factor = 70;
        else                     shade_factor = 0;
        int shaded = (int)s_face_shade_lit[face] * shade_factor >> 8;
        int deep_cave = ((int)face_shade[face] * 40) >> 8;
        face_shade_v = shaded > deep_cave ? shaded : deep_cave;
    }
    if (in_win && (unsigned)fy < CRAFT_WORLD_Y) {
        int lidx = (fy * CRAFT_WORLD_Z + lz) * CRAFT_WORLD_X + lx;
        int torch_level = (lightmap[lidx >> 2] >> ((lidx & 3) * 2)) & 3;
        if (torch_level > 0) {
            static const int TORCH_FLOOR[4] = { 0, 110, 165, 220 };
            int floor_v = TORCH_FLOOR[torch_level];
            if (face_shade_v < floor_v) face_shade_v = floor_v;
        }
    }
    if (__builtin_expect(s_player_light_on, 0)) {
        float ddx = (fx + 0.5f) - cam->pos.x;
        float ddy = (fy + 0.5f) - cam->pos.y;
        float ddz = (fz + 0.5f) - cam->pos.z;
        float d2 = ddx * ddx + ddy * ddy + ddz * ddz;
        int pfloor = 0;
        if      (d2 <  6.25f) pfloor = 220;
        else if (d2 < 20.25f) pfloor = 165;
        else if (d2 < 42.25f) pfloor = 110;
        if (face_shade_v < pfloor) face_shade_v = pfloor;
    }
    return face_shade_v;
}

static inline uint16_t shade_traced_pixel(
    const CraftCamera *cam, Vec3 dir, const TraceHit *h,
    int px, int py,
#ifdef CRAFT_RAYLEN_LUT
    const float *ray_len_row,
#endif
    float fog_start, float fog_inv_span, float zbuf_scale,
    const uint8_t * __restrict__ skyheight,
    const uint8_t * __restrict__ lightmap,
    const uint8_t * __restrict__ biome_map,
    bool underwater, int *ice_fx, int *ice_fz, int *ice_m,
    uint8_t *out_zq, uint16_t *out_shade_v, uint16_t *out_biome_tgt)
{
    uint16_t out;
    uint8_t z_q = 255;
    uint16_t cached_shade = 256;
    uint16_t cached_biome = 0;
    if (!h->hit) {
        out = sky_at(py);
        if (s_clouds_enabled) out = cloud_overlay(out, cam->pos, dir);
    } else {
        const uint16_t *tex = s_tex_ptr[h->blk][s_face_slot[h->face]];
        uint8_t bflags = s_block_flags[h->blk];
        uint16_t c;
        if (s_far_lod_enabled && h->t > CRAFT_FAR_LOD_T_THRESHOLD) {
            c = tex[(CRAFT_TEX_SIZE / 2) * CRAFT_TEX_SIZE + (CRAFT_TEX_SIZE / 2)];
        } else {
            int tu = (int)(h->u * CRAFT_TEX_SIZE);
            int tv = (int)(h->v * CRAFT_TEX_SIZE);
            if (tu < 0) tu = 0; else if (tu >= CRAFT_TEX_SIZE) tu = CRAFT_TEX_SIZE - 1;
            if (tv < 0) tv = 0; else if (tv >= CRAFT_TEX_SIZE) tv = CRAFT_TEX_SIZE - 1;
            if (__builtin_expect((bflags & BFLAG_SPECIAL_UV) != 0, 0)) {
                c = sample_special_block(h, tex, tu, tv, ice_fx, ice_fz, ice_m);
            } else {
                c = tex[tv * CRAFT_TEX_SIZE + tu];
            }
        }

        int lx = h->fx - craft_world_origin_x;
        int lz = h->fz - craft_world_origin_z;
        bool in_win = ((unsigned)lx < CRAFT_WORLD_X && (unsigned)lz < CRAFT_WORLD_Z);
        int col_idx = lz * CRAFT_WORLD_X + lx;

        if (bflags & BFLAG_BIOME_TINT) {
            if (in_win) {
                cached_biome = s_biome_tint[biome_map[col_idx]];
                bool do_tint = true;
                if (h->blk == BLK_GRASS && h->face != FACE_PY) {
                    int gg = (c >> 5) & 0x3F, rr = (c >> 11) & 0x1F, bb = c & 0x1F;
                    do_tint = ((gg >> 1) > rr && (gg >> 1) >= bb);
                }
                if (do_tint) c = biome_tint(c, cached_biome);
            }
        } else if (__builtin_expect((bflags & BFLAG_BLOOM) != 0, 0)) {
            c = shade_bloom_block(h, c);
        }

        int face_shade_v = compute_face_shade(
            cam, h->fx, h->fy, h->fz, h->face,
            lx, lz, in_win, col_idx, skyheight, lightmap);
        cached_shade = (uint16_t)face_shade_v;
        c = shade(c, face_shade_v);

        if (__builtin_expect(h->passed_water, 0)) {
            const uint16_t *wtex = s_tex_ptr[BLK_WATER_L0][s_face_slot[h->water_face]];
            int wtu = (int)(h->water_u * CRAFT_TEX_SIZE);
            int wtv = (int)(h->water_v * CRAFT_TEX_SIZE);
            if (wtu < 0) wtu = 0; else if (wtu >= CRAFT_TEX_SIZE) wtu = CRAFT_TEX_SIZE - 1;
            if (wtv < 0) wtv = 0; else if (wtv >= CRAFT_TEX_SIZE) wtv = CRAFT_TEX_SIZE - 1;
            uint16_t wc = wtex[wtv * CRAFT_TEX_SIZE + wtu];
            int r1 = (c  >> 11) & 0x1F, g1 = (c  >> 5) & 0x3F, b1 = c  & 0x1F;
            int r2 = (wc >> 11) & 0x1F, g2 = (wc >> 5) & 0x3F, b2 = wc & 0x1F;
            r1 = ((r1 + (r2 << 1)) * 85) >> 8;
            g1 = ((g1 + (g2 << 1)) * 85) >> 8;
            b1 = ((b1 + (b2 << 1)) * 85) >> 8;
            c = (uint16_t)((r1 << 11) | (g1 << 5) | b1);
        }
        if (__builtin_expect(h->passed_glass, 0)) {
            int r1 = (c >> 11) & 0x1F, g1 = (c >> 5) & 0x3F, b1 = c & 0x1F;
            r1 = (r1 * 13 + 26 * 3) >> 4;
            g1 = (g1 * 13 + 56 * 3) >> 4;
            b1 = (b1 * 13 + 28 * 3) >> 4;
            c = (uint16_t)((r1 << 11) | (g1 << 5) | b1);
        }

        float dl;
#ifdef CRAFT_RAYLEN_LUT
        dl = ray_len_row[s_ray_x_index[px]];
#else
        float len2 = dir.x * dir.x + dir.y * dir.y + dir.z * dir.z;
        dl = (len2 > 1.0001f) ? sqrtf(len2) : 1.0f;
#endif
        float t_world = h->t * dl;
        int q = (int)(t_world * zbuf_scale);
        if (q > 254) q = 254;
        if (q < 0)   q = 0;
        z_q = (uint8_t)q;

        int fog_t = 0;
        if (t_world > fog_start) {
            fog_t = (int)((t_world - fog_start) * fog_inv_span);
            if (fog_t > 255) fog_t = 255;
        }
        out = fog_mix(c, fog_t, py);
    }
    if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
    *out_zq = z_q;
    if (out_shade_v) *out_shade_v = cached_shade;
    if (out_biome_tgt) *out_biome_tgt = cached_biome;
    return out;
}

static inline void store_rowhit(RowHit *rh, const TraceHit *h, uint16_t out,
                                uint8_t z_q, uint16_t shade_v, uint16_t biome_tgt,
                                int py)
{
    if (!h->hit) {
        rh->flags = (out != sky_at(py)) ? ROW_HIT_CLOUD : 0;
        rh->z_q = 255;
        rh->u_q15 = out;
        return;
    }
    uint8_t cls = s_block_class[h->blk];
    bool interp = !h->passed_water && !h->passed_glass &&
                  (cls == BCLASS_NORMAL || cls == BCLASS_CUBE) &&
                  !(s_block_flags[h->blk] & (BFLAG_SPECIAL_UV | BFLAG_BLOOM));
    rh->bx = (int16_t)h->bx;
    rh->by = (int16_t)h->by;
    rh->bz = (int16_t)h->bz;
    rh->blk = (uint8_t)h->blk;
    rh->face = (uint8_t)h->face;
    rh->flags = (uint8_t)(ROW_HIT_SOLID | (interp ? ROW_HIT_INTERP : 0));
    rh->z_q = z_q;
    rh->shade_v = shade_v;
    rh->biome_tgt = biome_tgt;
    int uq = (int)(h->u * 32768.0f);
    int vq = (int)(h->v * 32768.0f);
    int tq = (int)(h->t * 1024.0f);
    if (uq < 0) uq = 0; else if (uq > 32767) uq = 32767;
    if (vq < 0) vq = 0; else if (vq > 32767) vq = 32767;
    if (tq < 0) tq = 0; else if (tq > 65535) tq = 65535;
    rh->u_q15 = (uint16_t)uq;
    rh->v_q15 = (uint16_t)vq;
    rh->t_q10 = (uint16_t)tq;
}

/* Shade an interpolated solid/cutout-cube pixel that lies between two samples
 * on the exact same (bx, by, bz, face) — zero DDA traversal, zero lightmap or
 * skyheight lookups (reuses cached shade_v & biome_tgt), full 128x128 UV. */
static inline bool shade_interp_solid(
    const RowHit *a, const RowHit *b,
    int px, int py,
#ifdef CRAFT_RAYLEN_LUT
    const float *ray_len_row,
#else
    Vec3 dir,
#endif
    float fog_start, float fog_inv_span,
    bool underwater, uint16_t *out_col, uint8_t *out_zq)
{
    uint8_t blk = a->blk;
    uint8_t face = a->face;
    const uint16_t *tex = s_tex_ptr[blk][s_face_slot[face]];
    int tu = ((int)a->u_q15 + (int)b->u_q15) >> 12;
    int tv = ((int)a->v_q15 + (int)b->v_q15) >> 12;
    uint16_t c = tex[tv * CRAFT_TEX_SIZE + tu];
    if (__builtin_expect(c == CRAFT_CUTOUT_KEY, 0)) return false;

    if (a->biome_tgt) {
        bool do_tint = true;
        if (blk == BLK_GRASS && face != FACE_PY) {
            int gg = (c >> 5) & 0x3F, rr = (c >> 11) & 0x1F, bb = c & 0x1F;
            do_tint = ((gg >> 1) > rr && (gg >> 1) >= bb);
        }
        if (do_tint) c = biome_tint(c, a->biome_tgt);
    }

    c = shade(c, a->shade_v);

    float t = (float)((int)a->t_q10 + (int)b->t_q10) * (0.5f / 1024.0f);
    float dl;
#ifdef CRAFT_RAYLEN_LUT
    dl = ray_len_row[s_ray_x_index[px]];
#else
    float len2 = dir.x * dir.x + dir.y * dir.y + dir.z * dir.z;
    dl = (len2 > 1.0001f) ? sqrtf(len2) : 1.0f;
#endif
    float t_world = t * dl;
    int fog_t = 0;
    if (t_world > fog_start) {
        fog_t = (int)((t_world - fog_start) * fog_inv_span);
        if (fog_t > 255) fog_t = 255;
    }
    uint16_t out = fog_mix(c, fog_t, py);
    if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
    *out_col = out;
    *out_zq = (uint8_t)(((int)a->z_q + (int)b->z_q) >> 1);
    return true;
}

/* Render one horizontal row using edge-aware 2x1 adaptive raycasting:
 * trace even columns, then interpolate odd columns when neighbours agree on
 * the same opaque block face (or open sky), tracing only at edges. */
static void render_row_adaptive_h(
    const CraftCamera *cam, uint16_t *fb, int py, RowHit *row,
    float fog_start, float fog_inv_span, float zbuf_scale,
    const uint8_t * __restrict__ skyheight,
    const uint8_t * __restrict__ lightmap,
    const uint8_t * __restrict__ biome_map,
    bool underwater, int *ice_fx, int *ice_fz, int *ice_m)
{
    float ndc_y = -((float)(py * 2 - CRAFT_FB_H + 1) * (1.0f / (float)CRAFT_FB_H));
    float vy = ndc_y * s_fov_tan_v;
    Vec3 up_vy = v3(s_up.x * vy, s_up.y * vy, s_up.z * vy);
#ifdef CRAFT_RAYLEN_LUT
    const float *ray_len_row = s_ray_len_lut[s_ray_y_index[py]];
#endif
    bool row_in_hud = (CRAFT_HUD_SCALE == 1) && (py >= CRAFT_HUD_PLATE_Y0);
    int row_base = py * CRAFT_FB_W;

    /* Pass 1: trace even pixels (0, 2, 4, ..., 126) plus right edge (127). */
    for (int px = 0; px < CRAFT_FB_W; px += 2) {
        if (row_in_hud && px >= CRAFT_HUD_PLATE_X0 && px <= CRAFT_HUD_PLATE_X1) {
            craft_zbuf[row_base + px] = 0;
            row[px].flags = ROW_HIT_HUD;
            continue;
        }
        Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                      s_col_basis[px].y + up_vy.y,
                      s_col_basis[px].z + up_vy.z);
        TraceHit h;
        trace_ray_ptr(cam->pos, dir, false, &h);
        uint8_t z_q;
        uint16_t shade_v, biome_tgt;
        uint16_t out = shade_traced_pixel(
            cam, dir, &h, px, py,
#ifdef CRAFT_RAYLEN_LUT
            ray_len_row,
#endif
            fog_start, fog_inv_span, zbuf_scale,
            skyheight, lightmap, biome_map, underwater,
            ice_fx, ice_fz, ice_m, &z_q, &shade_v, &biome_tgt);
        craft_zbuf[row_base + px] = z_q;
        fb[row_base + px] = out;
        store_rowhit(&row[px], &h, out, z_q, shade_v, biome_tgt, py);
    }
    /* Rightmost odd pixel (CRAFT_FB_W - 1) has no right neighbour. */
    {
        int px = CRAFT_FB_W - 1;
        if (row_in_hud && px >= CRAFT_HUD_PLATE_X0 && px <= CRAFT_HUD_PLATE_X1) {
            craft_zbuf[row_base + px] = 0;
            row[px].flags = ROW_HIT_HUD;
        } else {
            Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                          s_col_basis[px].y + up_vy.y,
                          s_col_basis[px].z + up_vy.z);
            TraceHit h;
            trace_ray_ptr(cam->pos, dir, false, &h);
            uint8_t z_q;
            uint16_t shade_v, biome_tgt;
            uint16_t out = shade_traced_pixel(
                cam, dir, &h, px, py,
#ifdef CRAFT_RAYLEN_LUT
                ray_len_row,
#endif
                fog_start, fog_inv_span, zbuf_scale,
                skyheight, lightmap, biome_map, underwater,
                ice_fx, ice_fz, ice_m, &z_q, &shade_v, &biome_tgt);
            craft_zbuf[row_base + px] = z_q;
            fb[row_base + px] = out;
            store_rowhit(&row[px], &h, out, z_q, shade_v, biome_tgt, py);
        }
    }

    /* Pass 2: fill odd pixels (1, 3, ..., 125) by interpolating or tracing. */
    for (int px = 1; px < CRAFT_FB_W - 1; px += 2) {
        if (row_in_hud && px >= CRAFT_HUD_PLATE_X0 && px <= CRAFT_HUD_PLATE_X1) {
            craft_zbuf[row_base + px] = 0;
            row[px].flags = ROW_HIT_HUD;
            continue;
        }
        const RowHit *a = &row[px - 1];
        const RowHit *b = &row[px + 1];
        uint8_t fa = a->flags, fb_f = b->flags;

        if (((fa | fb_f) & (ROW_HIT_SOLID | ROW_HIT_HUD)) == 0) {
            /* Both neighbours are sky. */
            uint16_t out;
            if (((fa | fb_f) & ROW_HIT_CLOUD) == 0) {
                out = sky_at(py);
                if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
                row[px].flags = 0;
            } else if (a->u_q15 == b->u_q15) {
                out = a->u_q15;
                row[px].flags = ROW_HIT_CLOUD;
            } else {
                Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                              s_col_basis[px].y + up_vy.y,
                              s_col_basis[px].z + up_vy.z);
                out = cloud_overlay(sky_at(py), cam->pos, dir);
                if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
                row[px].flags = (out != sky_at(py)) ? ROW_HIT_CLOUD : 0;
            }
            craft_zbuf[row_base + px] = 255;
            fb[row_base + px] = out;
            row[px].z_q = 255;
            row[px].u_q15 = out;
            continue;
        }

        if (((fa & fb_f) == (ROW_HIT_SOLID | ROW_HIT_INTERP)) &&
            a->bx == b->bx && a->by == b->by && a->bz == b->bz &&
            a->face == b->face && a->blk == b->blk) {
            uint16_t out;
            uint8_t z_q;
#ifndef CRAFT_RAYLEN_LUT
            Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                          s_col_basis[px].y + up_vy.y,
                          s_col_basis[px].z + up_vy.z);
#endif
            if (shade_interp_solid(
                    a, b, px, py,
#ifdef CRAFT_RAYLEN_LUT
                    ray_len_row,
#else
                    dir,
#endif
                    fog_start, fog_inv_span,
                    underwater, &out, &z_q)) {
                craft_zbuf[row_base + px] = z_q;
                fb[row_base + px] = out;
                row[px] = *a;
                row[px].z_q = z_q;
                row[px].u_q15 = (uint16_t)(((int)a->u_q15 + (int)b->u_q15) >> 1);
                row[px].v_q15 = (uint16_t)(((int)a->v_q15 + (int)b->v_q15) >> 1);
                row[px].t_q10 = (uint16_t)(((int)a->t_q10 + (int)b->t_q10) >> 1);
                continue;
            }
        }

        /* Edge / silhouette / special block — trace full exact ray. */
        Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                      s_col_basis[px].y + up_vy.y,
                      s_col_basis[px].z + up_vy.z);
        TraceHit h;
        trace_ray_ptr(cam->pos, dir, false, &h);
        uint8_t z_q;
        uint16_t shade_v, biome_tgt;
        uint16_t out = shade_traced_pixel(
            cam, dir, &h, px, py,
#ifdef CRAFT_RAYLEN_LUT
            ray_len_row,
#endif
            fog_start, fog_inv_span, zbuf_scale,
            skyheight, lightmap, biome_map, underwater,
            ice_fx, ice_fz, ice_m, &z_q, &shade_v, &biome_tgt);
        craft_zbuf[row_base + px] = z_q;
        fb[row_base + px] = out;
        store_rowhit(&row[px], &h, out, z_q, shade_v, biome_tgt, py);
    }
}

/* Fill an intermediate odd row vertically between two completed even rows. */
static void render_row_adaptive_v(
    const CraftCamera *cam, uint16_t *fb, int py,
    const RowHit *row_top, const RowHit *row_bot,
    float fog_start, float fog_inv_span, float zbuf_scale,
    const uint8_t * __restrict__ skyheight,
    const uint8_t * __restrict__ lightmap,
    const uint8_t * __restrict__ biome_map,
    bool underwater, int *ice_fx, int *ice_fz, int *ice_m)
{
    float ndc_y = -((float)(py * 2 - CRAFT_FB_H + 1) * (1.0f / (float)CRAFT_FB_H));
    float vy = ndc_y * s_fov_tan_v;
    Vec3 up_vy = v3(s_up.x * vy, s_up.y * vy, s_up.z * vy);
#ifdef CRAFT_RAYLEN_LUT
    const float *ray_len_row = s_ray_len_lut[s_ray_y_index[py]];
#endif
    bool row_in_hud = (CRAFT_HUD_SCALE == 1) && (py >= CRAFT_HUD_PLATE_Y0);
    int row_base = py * CRAFT_FB_W;

    for (int px = 0; px < CRAFT_FB_W; px++) {
        if (row_in_hud && px >= CRAFT_HUD_PLATE_X0 && px <= CRAFT_HUD_PLATE_X1) {
            craft_zbuf[row_base + px] = 0;
            continue;
        }
        const RowHit *a = &row_top[px];
        const RowHit *b = &row_bot[px];
        uint8_t fa = a->flags, fb_f = b->flags;

        if (((fa | fb_f) & (ROW_HIT_SOLID | ROW_HIT_HUD)) == 0) {
            uint16_t out;
            if (((fa | fb_f) & ROW_HIT_CLOUD) == 0) {
                out = sky_at(py);
                if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
            } else if (a->u_q15 == b->u_q15) {
                out = a->u_q15;
            } else {
                Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                              s_col_basis[px].y + up_vy.y,
                              s_col_basis[px].z + up_vy.z);
                out = cloud_overlay(sky_at(py), cam->pos, dir);
                if (__builtin_expect(underwater, 0)) out = apply_underwater(out);
            }
            craft_zbuf[row_base + px] = 255;
            fb[row_base + px] = out;
            continue;
        }

        if (((fa & fb_f) == (ROW_HIT_SOLID | ROW_HIT_INTERP)) &&
            a->bx == b->bx && a->by == b->by && a->bz == b->bz &&
            a->face == b->face && a->blk == b->blk) {
            uint16_t out;
            uint8_t z_q;
#ifndef CRAFT_RAYLEN_LUT
            Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                          s_col_basis[px].y + up_vy.y,
                          s_col_basis[px].z + up_vy.z);
#endif
            if (shade_interp_solid(
                    a, b, px, py,
#ifdef CRAFT_RAYLEN_LUT
                    ray_len_row,
#else
                    dir,
#endif
                    fog_start, fog_inv_span,
                    underwater, &out, &z_q)) {
                craft_zbuf[row_base + px] = z_q;
                fb[row_base + px] = out;
                continue;
            }
        }

        Vec3 dir = v3(s_col_basis[px].x + up_vy.x,
                      s_col_basis[px].y + up_vy.y,
                      s_col_basis[px].z + up_vy.z);
        TraceHit h;
        trace_ray_ptr(cam->pos, dir, false, &h);
        uint8_t z_q;
        uint16_t out = shade_traced_pixel(
            cam, dir, &h, px, py,
#ifdef CRAFT_RAYLEN_LUT
            ray_len_row,
#endif
            fog_start, fog_inv_span, zbuf_scale,
            skyheight, lightmap, biome_map, underwater,
            ice_fx, ice_fz, ice_m, &z_q, NULL, NULL);
        craft_zbuf[row_base + px] = z_q;
        fb[row_base + px] = out;
    }
}

void craft_render_strip(const CraftCamera *cam, uint16_t *fb,
                        int y_start, int y_end) {
    bool underwater = false;
    {
        int ix = (int)cam->pos.x;
        int iy = (int)cam->pos.y;
        int iz = (int)cam->pos.z;
        underwater = craft_is_water_id((uint8_t)craft_world_get(ix, iy, iz));
    }

    if (y_start < 0) y_start = 0;
    if (y_end > CRAFT_FB_H) y_end = CRAFT_FB_H;
    if (y_start >= y_end) return;

    int ice_fx = 0x7FFFFFFF, ice_fz = 0, ice_m = 256;
    const float fog_start = CRAFT_MAX_DIST * 0.45f;
    const float fog_inv_span = 255.0f / (CRAFT_MAX_DIST - fog_start);
    const float zbuf_scale = 255.0f / CRAFT_MAX_DIST_FOR_ZBUF;
    const uint8_t * __restrict__ skyheight = craft_world_skyheight;
    const uint8_t * __restrict__ lightmap  = craft_world_lightmap;
    const uint8_t * __restrict__ biome_map = craft_world_biome;

    /* Full-res default path: edge-aware 2x2 adaptive raycasting. */
    if (!s_lowres_enabled && !s_interlace_enabled && (y_end - y_start) >= 2) {
        RowHit row_buf[2][CRAFT_FB_W];
        int prev_idx = 0;
        render_row_adaptive_h(cam, fb, y_start, row_buf[prev_idx],
                              fog_start, fog_inv_span, zbuf_scale,
                              skyheight, lightmap, biome_map, underwater,
                              &ice_fx, &ice_fz, &ice_m);
        int py = y_start + 2;
        for (; py < y_end; py += 2) {
            int curr_idx = prev_idx ^ 1;
            render_row_adaptive_h(cam, fb, py, row_buf[curr_idx],
                                  fog_start, fog_inv_span, zbuf_scale,
                                  skyheight, lightmap, biome_map, underwater,
                                  &ice_fx, &ice_fz, &ice_m);
            render_row_adaptive_v(cam, fb, py - 1,
                                  row_buf[prev_idx], row_buf[curr_idx],
                                  fog_start, fog_inv_span, zbuf_scale,
                                  skyheight, lightmap, biome_map, underwater,
                                  &ice_fx, &ice_fz, &ice_m);
            prev_idx = curr_idx;
        }
        /* If strip height is even (e.g. TILE_H == 8), render the bottom row. */
        if (py == y_end) {
            render_row_adaptive_h(cam, fb, y_end - 1, row_buf[prev_idx ^ 1],
                                  fog_start, fog_inv_span, zbuf_scale,
                                  skyheight, lightmap, biome_map, underwater,
                                  &ice_fx, &ice_fz, &ice_m);
        }
        return;
    }

    /* Low-res or interlaced mode: direct strip path. */
    const int xstep = s_lowres_enabled ? 2 : 1;
    const int ystep = s_lowres_enabled ? 2 : 1;

    for (int py = y_start; py < y_end; py += ystep) {
        if (s_interlace_enabled && ((py & 1) != s_interlace_phase)) continue;

        float ndc_y = -((float)(py * 2 - CRAFT_FB_H + 1) * (1.0f / (float)CRAFT_FB_H));
        float vy = ndc_y * s_fov_tan_v;
        Vec3 up_vy = v3(s_up.x * vy, s_up.y * vy, s_up.z * vy);
#ifdef CRAFT_RAYLEN_LUT
        const float *ray_len_row = s_ray_len_lut[s_ray_y_index[py]];
#endif
        bool row_in_hud = (CRAFT_HUD_SCALE == 1) && (py >= CRAFT_HUD_PLATE_Y0);
        for (int px = 0; px < CRAFT_FB_W; px += xstep) {
            if (!s_lowres_enabled && row_in_hud &&
                px >= CRAFT_HUD_PLATE_X0 && px <= CRAFT_HUD_PLATE_X1) {
                craft_zbuf[py * CRAFT_FB_W + px] = 0;
                continue;
            }
            Vec3 dir = v3(
                s_col_basis[px].x + up_vy.x,
                s_col_basis[px].y + up_vy.y,
                s_col_basis[px].z + up_vy.z);

            TraceHit h;
            trace_ray_ptr(cam->pos, dir, false, &h);
            uint8_t z_q;
            uint16_t out = shade_traced_pixel(
                cam, dir, &h, px, py,
#ifdef CRAFT_RAYLEN_LUT
                ray_len_row,
#endif
                fog_start, fog_inv_span, zbuf_scale,
                skyheight, lightmap, biome_map, underwater,
                &ice_fx, &ice_fz, &ice_m, &z_q, NULL, NULL);

            for (int yy = 0; yy < ystep && (py + yy) < y_end; yy++) {
                int base = (py + yy) * CRAFT_FB_W + px;
                for (int xx = 0; xx < xstep && (px + xx) < CRAFT_FB_W; xx++) {
                    craft_zbuf[base + xx] = z_q;
                    fb[base + xx] = out;
                }
            }
        }
    }
}

void craft_render_frame(const CraftCamera *cam, uint16_t *fb) {
    craft_render_begin(cam);
    craft_render_strip(cam, fb, 0, CRAFT_FB_H);
    craft_render_celestials(cam, fb);
}

/* --- Sun + moon billboards ----------------------------------------
 * Sun travels in an arc — sin(angle) for altitude, cos(angle) for
 * east/west position. Moon is the antipode. World convention: +X
 * east, +Y up, +Z south.
 */
/* Z-buffer value at/above which a pixel counts as "sky" for celestial
 * occlusion. The sky sentinel is 255; terrain clamps to 254. When the draw
 * distance exceeds the 8-bit z-buffer range, far terrain also saturates to
 * 254, so only a true 255 may show the sun/moon/stars (Android). When draw ==
 * zbuf range (the RP2350) keep the original 254 far-edge — folds to a
 * constant, so the device build is unchanged. */
#define CRAFT_SKY_ZFLOOR ((CRAFT_MAX_DIST > CRAFT_MAX_DIST_FOR_ZBUF) ? 255 : 254)

static void draw_disc(uint16_t *fb, int cx, int cy, int radius,
                      uint16_t core, uint16_t halo) {
    int r2 = radius * radius;
    int h2 = (radius + 1) * (radius + 1);
    for (int dy = -radius - 1; dy <= radius + 1; dy++) {
        int y = cy + dy;
        if ((unsigned)y >= CRAFT_FB_H) continue;
        for (int dx = -radius - 1; dx <= radius + 1; dx++) {
            int x = cx + dx;
            if ((unsigned)x >= CRAFT_FB_W) continue;
            int idx = y * CRAFT_FB_W + x;
            /* Sun/moon live at infinity — only paint over sky.
             * Anything closer (block, tree, mob) occludes them. */
            if (craft_zbuf[idx] < CRAFT_SKY_ZFLOOR) continue;
            int d2 = dx * dx + dy * dy;
            if (d2 <= r2)        fb[idx] = core;
            else if (d2 <= h2)   fb[idx] = halo;
        }
    }
}

void craft_render_celestials(const CraftCamera *cam, uint16_t *fb) {
    /* Use the world clock that fed render_set_time. Re-derive the
     * angle from s_sun_y plus a sign bit — simpler: store the angle
     * too. Since set_time computed s_sun_y = sin(angle) and we want
     * cos for the east/west component, recover via sqrt of the
     * complement. Sign comes from cycle phase: we need the original
     * angle to know whether sun is east-rising or west-setting. */

    /* Keep it simple: read s_sun_y, compute a believable cos with a
     * fixed phase relationship — we'll stash cos at set_time. */

    extern float s_sun_cos;     /* defined below — populated by set_time */
    float sy = s_sun_y;
    float sc = s_sun_cos;

    float cy = cosf(cam->yaw), sye = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    Vec3 fwd   = v3(sye * cp, sp, cy * cp);
    Vec3 right = v3(cy, 0.0f, -sye);
    Vec3 up    = v3(
        fwd.y * right.z - fwd.z * right.y,
        fwd.z * right.x - fwd.x * right.z,
        fwd.x * right.y - fwd.y * right.x);
    float tan_h = tanf(cam->fov * 0.5f);

    /* Helper to project a unit world direction onto screen. */
    /* Sun first (only if above horizon). */
    if (sy > -0.05f) {
        Vec3 sun_dir = v3(sc, sy, 0.2f);
        float l = sqrtf(sun_dir.x*sun_dir.x + sun_dir.y*sun_dir.y + sun_dir.z*sun_dir.z);
        if (l > 0.001f) { sun_dir.x/=l; sun_dir.y/=l; sun_dir.z/=l; }
        float zf = v3_dot(sun_dir, fwd);
        if (zf > 0.05f) {
            float xs = v3_dot(sun_dir, right) / zf;
            float ys = v3_dot(sun_dir, up)    / zf;
            int   px = (int)(CRAFT_FB_W * 0.5f + xs * CRAFT_FB_H * 0.5f / tan_h);
            int   py = (int)(CRAFT_FB_H * 0.5f - ys * CRAFT_FB_H * 0.5f / tan_h);
            /* Bright yellow with faint glow halo. */
            uint16_t core = rgb565(255, 230, 140);
            uint16_t halo = rgb565(220, 180,  80);
            draw_disc(fb, px, py, 5, core, halo);
        }
    }

    /* Moon — opposite direction, only visible when sun is set. */
    if (sy < 0.10f) {
        Vec3 moon_dir = v3(-sc, -sy, -0.2f);
        float l = sqrtf(moon_dir.x*moon_dir.x + moon_dir.y*moon_dir.y + moon_dir.z*moon_dir.z);
        if (l > 0.001f) { moon_dir.x/=l; moon_dir.y/=l; moon_dir.z/=l; }
        float zf = v3_dot(moon_dir, fwd);
        if (zf > 0.05f) {
            float xs = v3_dot(moon_dir, right) / zf;
            float ys = v3_dot(moon_dir, up)    / zf;
            int   px = (int)(CRAFT_FB_W * 0.5f + xs * CRAFT_FB_H * 0.5f / tan_h);
            int   py = (int)(CRAFT_FB_H * 0.5f - ys * CRAFT_FB_H * 0.5f / tan_h);
            /* Cool pale white with darker halo. */
            uint16_t core = rgb565(230, 230, 240);
            uint16_t halo = rgb565(120, 120, 150);
            draw_disc(fb, px, py, 4, core, halo);
        }
    }
}

/* Companion to s_sun_y — populated by craft_render_set_time. */
float s_sun_cos = 1.0f;

/* --- Starfield ----------------------------------------------------
 * STAR_COUNT fixed positions on the upper celestial hemisphere.
 * Each is a unit direction in world space — projected through the
 * camera every frame. Lazy-initialised on first render call. */
#define STAR_COUNT 96

static Vec3     s_star_dirs[STAR_COUNT];
static uint16_t s_star_colors[STAR_COUNT];
static bool     s_stars_ready;

static uint32_t star_xs(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x; return x;
}
static float star_frand(uint32_t *s) {
    return (star_xs(s) & 0xFFFF) / 65535.0f;
}

static void stars_init(void) {
    uint32_t rng = 0xCAFE00BAu;
    for (int i = 0; i < STAR_COUNT; i++) {
        /* Upper hemisphere only. y in [0.05, 0.95] avoids the
         * pole-only crowding and the just-on-the-horizon cluster. */
        float v = star_frand(&rng) * 0.90f + 0.05f;
        float u = star_frand(&rng);
        float sin_phi = sqrtf(1.0f - v * v);
        float theta   = u * 6.2831853f;
        s_star_dirs[i] = v3(sin_phi * cosf(theta), v, sin_phi * sinf(theta));
        /* Slightly varied pale-blue-white colours. */
        int rr = 180 + (int)(star_xs(&rng) & 0x3F);
        int gg = 180 + (int)(star_xs(&rng) & 0x3F);
        int bb = 200 + (int)(star_xs(&rng) & 0x3F);
        if (rr > 240) rr = 240;
        if (gg > 240) gg = 240;
        if (bb > 255) bb = 255;
        s_star_colors[i] = rgb565(rr, gg, bb);
    }
    s_stars_ready = true;
}

/* --- Bresenham line draw — used by the pick outline -------------- */
static void draw_line(uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t c) {
    int dx =  (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = -((y1 > y0) ? (y1 - y0) : (y0 - y1));
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if ((unsigned)x0 < CRAFT_FB_W && (unsigned)y0 < CRAFT_FB_H)
            fb[y0 * CRAFT_FB_W + x0] = c;
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void craft_render_pick_outline(const CraftCamera *cam, uint16_t *fb) {
    CraftRayHit h = craft_render_pick(cam);
    if (!h.hit || h.distance > 8.0f) return;

    /* 8 corners of the targeted unit cube. Corner i = (i&1, (i>>1)&1, (i>>2)&1). */
    int  sx[8], sy[8];
    bool in_front[8];
    for (int i = 0; i < 8; i++) {
        Vec3 c = v3((float)(h.bx + ((i >> 0) & 1)),
                    (float)(h.by + ((i >> 1) & 1)),
                    (float)(h.bz + ((i >> 2) & 1)));
        uint8_t depth;
        in_front[i] = craft_render_project(cam, c, &sx[i], &sy[i], &depth, NULL);
    }

    /* Pass 1 — 12 cube edges in dark grey: "A breaks this block". */
    static const uint8_t edges[12][2] = {
        {0,1},{2,3},{4,5},{6,7},
        {0,2},{1,3},{4,6},{5,7},
        {0,4},{1,5},{2,6},{3,7},
    };
    uint16_t break_col = rgb565(30, 30, 30);
    for (int i = 0; i < 12; i++) {
        int a = edges[i][0], b = edges[i][1];
        if (!in_front[a] || !in_front[b]) continue;
        draw_line(fb, sx[a], sy[a], sx[b], sy[b], break_col);
    }

    /* Pass 2 — 4 perimeter edges of the hit face in bright white:
     * "B places a new block adhering to this face". The hit face is
     * the one the ray struck (from craft_render_pick), which is
     * exactly the face a placed block would attach to. */
    static const uint8_t face_corners[6][4] = {
        {1, 3, 7, 5},   /* FACE_PX — x = 1 */
        {0, 2, 6, 4},   /* FACE_NX — x = 0 */
        {2, 3, 7, 6},   /* FACE_PY — y = 1 */
        {0, 1, 5, 4},   /* FACE_NY — y = 0 */
        {4, 5, 7, 6},   /* FACE_PZ — z = 1 */
        {0, 1, 3, 2},   /* FACE_NZ — z = 0 */
    };
    if ((unsigned)h.face < 6) {
        const uint8_t *fc = face_corners[h.face];
        /* Light grey — still noticeably brighter than the dark-grey
         * break-edges (30,30,30) so the face reads as "active for
         * placement", but no longer the eye-grabbing near-white that
         * the earlier 240,240,200 was. */
        uint16_t place_col = rgb565(140, 140, 150);
        for (int e = 0; e < 4; e++) {
            int a = fc[e];
            int b = fc[(e + 1) & 3];
            if (!in_front[a] || !in_front[b]) continue;
            draw_line(fb, sx[a], sy[a], sx[b], sy[b], place_col);
        }
    }
}

void craft_render_stars(const CraftCamera *cam, uint16_t *fb) {
    /* Fade in as sun drops below the horizon, full strength after
     * sun_y < -0.4. */
    if (s_sun_y > -0.05f) return;
    float fade = (-s_sun_y - 0.05f) / 0.35f;
    if (fade <= 0.0f) return;
    if (fade > 1.0f)  fade = 1.0f;
    int alpha = (int)(fade * 256.0f);
    if (alpha < 32) return;

    if (!s_stars_ready) stars_init();

    /* Camera basis (matches craft_render_project / celestials). */
    float cy = cosf(cam->yaw),  sye = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    Vec3 fwd   = v3(sye * cp, sp, cy * cp);
    Vec3 right = v3(cy, 0.0f, -sye);
    Vec3 up    = v3(
        fwd.y * right.z - fwd.z * right.y,
        fwd.z * right.x - fwd.x * right.z,
        fwd.x * right.y - fwd.y * right.x);
    float tan_h   = tanf(cam->fov * 0.5f);
    /* Horizontal focal uses FB_H too so square pixels survive a wide
     * (non-square) framebuffer; on the square device FB_W==FB_H. */
    float focal_h = (CRAFT_FB_H * 0.5f) / tan_h;
    float focal_v = (CRAFT_FB_H * 0.5f) / tan_h;

    for (int i = 0; i < STAR_COUNT; i++) {
        Vec3 d = s_star_dirs[i];
        float zf = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
        if (zf <= 0.05f) continue;
        float xs = (d.x * right.x + d.y * right.y + d.z * right.z) / zf;
        float ys = (d.x * up.x    + d.y * up.y    + d.z * up.z   ) / zf;
        int   px = (int)(CRAFT_FB_W * 0.5f + xs * focal_h);
        int   py = (int)(CRAFT_FB_H * 0.5f - ys * focal_v);
        if ((unsigned)px >= CRAFT_FB_W) continue;
        if ((unsigned)py >= CRAFT_FB_H) continue;
        int idx = py * CRAFT_FB_W + px;
        /* Only paint over sky (zbuf at far-sentinel). */
        if (craft_zbuf[idx] < CRAFT_SKY_ZFLOOR) continue;
        uint16_t c = s_star_colors[i];
        int r = ((c >> 11) & 0x1F) * alpha >> 8;
        int g = ((c >>  5) & 0x3F) * alpha >> 8;
        int b = ( c        & 0x1F) * alpha >> 8;
        fb[idx] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

bool craft_render_project(const CraftCamera *cam, Vec3 world_pos,
                          int *out_sx, int *out_sy, uint8_t *out_depth,
                          float *out_dist) {
    /* Camera basis. */
    float cy = cosf(cam->yaw), sye = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    Vec3 fwd   = v3(sye * cp, sp, cy * cp);
    Vec3 right = v3(cy, 0.0f, -sye);
    Vec3 up    = v3(
        fwd.y * right.z - fwd.z * right.y,
        fwd.z * right.x - fwd.x * right.z,
        fwd.x * right.y - fwd.y * right.x);
    float tan_h = tanf(cam->fov * 0.5f);

    Vec3 rel = v3_sub(world_pos, cam->pos);
    float zf = v3_dot(rel, fwd);
    if (zf <= 0.05f) return false;       /* behind / at camera plane */
    float xs = v3_dot(rel, right) / zf;
    float ys = v3_dot(rel, up)    / zf;
    int sx = (int)(CRAFT_FB_W * 0.5f + xs * CRAFT_FB_H * 0.5f / tan_h);
    int sy = (int)(CRAFT_FB_H * 0.5f - ys * CRAFT_FB_H * 0.5f / tan_h);
    float dist = sqrtf(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);
    int q = (int)(dist * 255.0f / CRAFT_MAX_DIST_FOR_ZBUF);
    if (q > 254) q = 254;
    if (q < 0)   q = 0;
    if (out_sx) *out_sx = sx;
    if (out_sy) *out_sy = sy;
    if (out_depth) *out_depth = (uint8_t)q;
    if (out_dist) *out_dist = dist;
    return true;
}

/* --- Held-item viewport ------------------------------------------- *
 *
 * Renders the player's currently-held item into a small fixed
 * viewport at the bottom-right of the framebuffer using the same
 * per-pixel multi-cuboid pipeline as craft_mobs_render — only with a
 * virtual near-camera locked to the item's local frame instead of a
 * projected world AABB.
 *
 * No z-buffer interaction: the held item always overdraws whatever
 * was there. ~50 × 40 px × ~10 cuboid ray tests = a few thousand FMA
 * per frame, single-digit % of one core.
 */

#define HELD_VP_W      70
#define HELD_VP_H      56
#define HELD_VP_X0     (CRAFT_FB_W - HELD_VP_W)   /* 58 */
#define HELD_VP_Y0     (CRAFT_FB_H - HELD_VP_H)   /* 72 */
/* Camera sits this far in -Z from the model origin; the near-camera
 * FOV is wide enough that the model's ~0.5 m envelope fills the
 * viewport without clipping at idle. */
#define HELD_CAM_BACK  0.48f

/* Local ray-vs-AABB slab intersect — independent copy from
 * craft_mobs.c (which keeps its own static for the mob renderer) so
 * we don't have to expose either as global. Face id matches the mob
 * renderer's convention so we can reuse held_face_shade[]. */
static inline bool held_ray_aabb_inv(float ox, float oy, float oz,
                                     float dx, float dy, float dz,
                                     float inv_x, float inv_y, float inv_z,
                                     float bminx, float bminy, float bminz,
                                     float bmaxx, float bmaxy, float bmaxz,
                                     float *t_out, int *face_out) {
    float t_near = -1e30f, t_far = 1e30f;
    int   nf = -1;
    if (dx > -1e-6f && dx < 1e-6f) {
        if (ox < bminx || ox > bmaxx) return false;
    } else {
        float t1 = (bminx - ox) * inv_x;
        float t2 = (bmaxx - ox) * inv_x;
        int near_face = (dx > 0) ? 1 : 0;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; near_face ^= 1; }
        if (t1 > t_near) { t_near = t1; nf = near_face; }
        if (t2 < t_far)  t_far  = t2;
        if (t_near > t_far) return false;
    }
    if (dy > -1e-6f && dy < 1e-6f) {
        if (oy < bminy || oy > bmaxy) return false;
    } else {
        float t1 = (bminy - oy) * inv_y;
        float t2 = (bmaxy - oy) * inv_y;
        int near_face = (dy > 0) ? 3 : 2;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; near_face ^= 1; }
        if (t1 > t_near) { t_near = t1; nf = near_face; }
        if (t2 < t_far)  t_far  = t2;
        if (t_near > t_far) return false;
    }
    if (dz > -1e-6f && dz < 1e-6f) {
        if (oz < bminz || oz > bmaxz) return false;
    } else {
        float t1 = (bminz - oz) * inv_z;
        float t2 = (bmaxz - oz) * inv_z;
        int near_face = (dz > 0) ? 5 : 4;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; near_face ^= 1; }
        if (t1 > t_near) { t_near = t1; nf = near_face; }
        if (t2 < t_far)  t_far  = t2;
        if (t_near > t_far) return false;
    }
    if (t_near < 0.0f) return false;
    *t_out = t_near;
    *face_out = nf;
    return true;
}

static const uint16_t held_face_shade[6] = {
    220, 220, 256, 150, 200, 240
};

static inline uint16_t held_shade565(uint16_t c, int m) {
    int r = ((c >> 11) & 0x1F) * m >> 8;
    int g = ((c >>  5) & 0x3F) * m >> 8;
    int b = ( c        & 0x1F) * m >> 8;
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline uint16_t held_face_color(BlockId blk, Face face) {
    const uint16_t *tex = s_tex_ptr_ready
        ? s_tex_ptr[blk][s_face_slot[face]]
        : craft_block_texture(blk, face);
    return tex[(CRAFT_TEX_SIZE / 2) * CRAFT_TEX_SIZE + (CRAFT_TEX_SIZE / 2)];
}

void craft_render_held_item(BlockId held, uint16_t *fb, float swing_t,
                            float bow_draw_t) {
    if (held == BLK_AIR) return;
    if (swing_t < 0.0f) swing_t = 0.0f;
    if (swing_t > 1.0f) swing_t = 1.0f;
    if (bow_draw_t < 0.0f) bow_draw_t = 0.0f;
    if (bow_draw_t > 1.0f) bow_draw_t = 1.0f;
    float bow_extra_pitch = (held == BLK_BOW) ? -bow_draw_t * 0.45f : 0.0f;
    float bow_extra_yaw   = (held == BLK_BOW) ?  bow_draw_t * 0.15f : 0.0f;
    float bow_dip         = (held == BLK_BOW) ? -bow_draw_t * 0.03f : 0.0f;

    CraftToolModel tm = craft_tool_model(held);
    bool is_block = (tm.n_parts == 0) && craft_block_placeable(held);
    int n_parts = 0;
    if (tm.n_parts > 0) {
        n_parts = tm.n_parts;
    } else if (is_block) {
        n_parts = 1;
    } else {
        return;
    }

    const float CUBE_HX = 0.18f, CUBE_HY = 0.18f, CUBE_HZ = 0.18f;
    const float IDLE_YAW   =  0.4200f;
    const float IDLE_PITCH =  0.1800f;
    float yaw_rad   = IDLE_YAW   - 0.6000f * swing_t + bow_extra_yaw;
    float pitch_rad = IDLE_PITCH + 0.7000f * swing_t + bow_extra_pitch;
    float dip       =  0.05f * swing_t + bow_dip;
    float cos_p = cosf(pitch_rad), sin_p = sinf(pitch_rad);
    float cos_y = cosf(yaw_rad),   sin_y = sinf(yaw_rad);

    const float vp_tan_h = 0.85f;
    const float vp_tan_v = vp_tan_h * (float)HELD_VP_H / (float)HELD_VP_W;

    /* Hoist constant transformed ray origin out of the pixel loop. */
    float ay = -dip;
    float az = -HELD_CAM_BACK;
    float by =  cos_p * ay + sin_p * az;
    float bz = -sin_p * ay + cos_p * az;
    float lox = -sin_y * bz;
    float loy =  by;
    float loz =  cos_y * bz;

    /* Precompute per-face shaded colors for block mode, or tight outer AABB
     * across all tool parts to skip ~75% of empty viewport rays in 1 test. */
    uint16_t block_face_col[6];
    float omin_x = 1e30f, omin_y = 1e30f, omin_z = 1e30f;
    float omax_x = -1e30f, omax_y = -1e30f, omax_z = -1e30f;
    if (is_block) {
        static const Face map_f[6] = { FACE_PX, FACE_NX, FACE_PY, FACE_NY, FACE_PZ, FACE_NZ };
        for (int f = 0; f < 6; f++)
            block_face_col[f] = held_shade565(held_face_color(held, map_f[f]), held_face_shade[f]);
    } else {
        for (int p = 0; p < n_parts; p++) {
            const CraftToolPart *part = &tm.parts[p];
            float x0 = part->cx - part->hx, x1 = part->cx + part->hx;
            float y0 = part->cy - part->hy, y1 = part->cy + part->hy;
            float z0 = part->cz - part->hz, z1 = part->cz + part->hz;
            if (x0 < omin_x) omin_x = x0;
            if (x1 > omax_x) omax_x = x1;
            if (y0 < omin_y) omin_y = y0;
            if (y1 > omax_y) omax_y = y1;
            if (z0 < omin_z) omin_z = z0;
            if (z1 > omax_z) omax_z = z1;
        }
    }

    const int half_w = HELD_VP_W / 2;
    const int half_h = HELD_VP_H / 2;
    const float inv_half_w = 1.0f / (float)half_w;
    const float inv_half_h = 1.0f / (float)half_h;
    for (int hy = 0; hy < half_h; hy++) {
        int   py = HELD_VP_Y0 + hy * 2;
        float ndc_y = -((float)(hy * 2 - half_h + 1) * inv_half_h);
        float vy = ndc_y * vp_tan_v;
        float dby =  cos_p * vy + sin_p;
        float dbz = -sin_p * vy + cos_p;
        float ldy = dby;
        float inv_y = (ldy > -1e-6f && ldy < 1e-6f) ? 0.0f : fast_recipf(ldy);
        for (int hx = 0; hx < half_w; hx++) {
            int   px = HELD_VP_X0 + hx * 2;
            float ndc_x = ((float)(hx * 2 - half_w + 1) * inv_half_w);
            float vx = ndc_x * vp_tan_h;

            float ldx = cos_y * vx - sin_y * dbz;
            float ldz = sin_y * vx + cos_y * dbz;
            float inv_x = (ldx > -1e-6f && ldx < 1e-6f) ? 0.0f : fast_recipf(ldx);
            float inv_z = (ldz > -1e-6f && ldz < 1e-6f) ? 0.0f : fast_recipf(ldz);

            uint16_t out;
            if (is_block) {
                float t; int face;
                if (!held_ray_aabb_inv(lox, loy, loz, ldx, ldy, ldz,
                                       inv_x, inv_y, inv_z,
                                       -CUBE_HX, -CUBE_HY, -CUBE_HZ,
                                        CUBE_HX,  CUBE_HY,  CUBE_HZ,
                                        &t, &face))
                    continue;
                out = block_face_col[face];
            } else {
                float ot; int oface;
                if (!held_ray_aabb_inv(lox, loy, loz, ldx, ldy, ldz,
                                       inv_x, inv_y, inv_z,
                                       omin_x, omin_y, omin_z,
                                       omax_x, omax_y, omax_z, &ot, &oface))
                    continue;
                float    best_t = 1e30f;
                int      best_face = 0;
                uint16_t best_color = 0;
                for (int p = 0; p < n_parts; p++) {
                    const CraftToolPart *part = &tm.parts[p];
                    float t; int face;
                    if (held_ray_aabb_inv(lox, loy, loz, ldx, ldy, ldz,
                                          inv_x, inv_y, inv_z,
                                          part->cx - part->hx,
                                          part->cy - part->hy,
                                          part->cz - part->hz,
                                          part->cx + part->hx,
                                          part->cy + part->hy,
                                          part->cz + part->hz,
                                          &t, &face)) {
                        if (t < best_t) {
                            best_t = t;
                            best_face = face;
                            best_color = part->color;
                        }
                    }
                }
                if (best_t >= 1e29f) continue;
                out = held_shade565(best_color, held_face_shade[best_face]);
            }

            uint16_t *p0 = &fb[py * CRAFT_FB_W + px];
            p0[0] = out;
            p0[1] = out;
            p0[CRAFT_FB_W]     = out;
            p0[CRAFT_FB_W + 1] = out;
        }
    }
}
