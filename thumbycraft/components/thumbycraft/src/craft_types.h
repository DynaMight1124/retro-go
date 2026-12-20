/*
 * ThumbyCraft — shared types and small math helpers.
 *
 * No platform headers here — this file is shared by host and device
 * builds, and by every engine module.
 */
#ifndef CRAFT_TYPES_H
#define CRAFT_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#endif

/* Framebuffer size. Square 128x128 on the RP2350; a more powerful host
 * (Android) can override at compile time — e.g. a wide 256x128 to fill a
 * phone screen. Keep CRAFT_FB_H at 128 so the HUD layout is unchanged. */
#ifndef CRAFT_FB_W
#define CRAFT_FB_W 128
#endif
#ifndef CRAFT_FB_H
#define CRAFT_FB_H 128
#endif

/* HUD render scale. The HUD draws at fixed pixel sizes, so on a high-res
 * framebuffer it would look tiny. CRAFT_HUD_SCALE>1 makes it render into a
 * CRAFT_HUD_VW×CRAFT_HUD_VH overlay (the resolution it's designed for) which is
 * then nearest-upscaled onto the framebuffer, keeping the HUD a constant
 * on-screen size. Default 1 (RP2350/host): HUD dims == framebuffer dims and
 * the HUD draws straight into the framebuffer, unchanged. */
#ifndef CRAFT_HUD_SCALE
#define CRAFT_HUD_SCALE 1
#endif
#define CRAFT_HUD_VW (CRAFT_FB_W / CRAFT_HUD_SCALE)
#define CRAFT_HUD_VH (CRAFT_FB_H / CRAFT_HUD_SCALE)

/* CRAFT_HOT — function attribute that places the function in SRAM
 * on device so XIP flash latency doesn't stall the inner loop. On
 * host it's a no-op. PICO_ON_DEVICE is defined by the Pico SDK when
 * the target is the RP2350. */
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#  define CRAFT_HOT  __attribute__((section(".time_critical.craft")))
#elif !defined(CRAFT_HOT)
#  define CRAFT_HOT
#endif

/* Narrow code-placement hint for the renderer's per-pixel entry point.
 * ESP-IDF provides IRAM_ATTR across ESP32, ESP32-S3 and ESP32-P4. Pico keeps
 * the upstream time-critical placement; host builds leave placement alone. */
#ifndef CRAFT_RENDER_HOT
#  if defined(ESP_PLATFORM)
#    define CRAFT_RENDER_HOT IRAM_ATTR
#  elif defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#    define CRAFT_RENDER_HOT __attribute__((section(".time_critical.craft")))
#  else
#    define CRAFT_RENDER_HOT
#  endif
#endif

/* In-memory world window (a sliding window over the infinite X/Z plane).
 * 64^3 = 256 KB fits the RP2350; a host with more RAM (Android) can widen
 * X/Z to hold more blocks so a longer draw distance has world to show.
 * Indexing is by symbolic multiply (not bit-masks), so these need NOT be
 * powers of two. Keep the X/Z:draw-distance ratio ~ the default (64:60). */
#ifndef CRAFT_WORLD_X
#define CRAFT_WORLD_X 64
#endif
#ifndef CRAFT_WORLD_Y
#define CRAFT_WORLD_Y 64
#endif
#ifndef CRAFT_WORLD_Z
#define CRAFT_WORLD_Z 64
#endif
#define CRAFT_WORLD_VOXELS (CRAFT_WORLD_X * CRAFT_WORLD_Y * CRAFT_WORLD_Z)

typedef struct { float x, y, z; } Vec3;

static inline Vec3 v3(float x, float y, float z) {
    Vec3 v = { x, y, z }; return v;
}
static inline Vec3 v3_add(Vec3 a, Vec3 b) { return v3(a.x+b.x, a.y+b.y, a.z+b.z); }
static inline Vec3 v3_sub(Vec3 a, Vec3 b) { return v3(a.x-b.x, a.y-b.y, a.z-b.z); }
static inline Vec3 v3_scl(Vec3 a, float s) { return v3(a.x*s, a.y*s, a.z*s); }
static inline float v3_dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline float v3_len(Vec3 a) { return sqrtf(v3_dot(a, a)); }

/* Fast single-precision reciprocal: inline Xtensa FPU recip0.s + two Newton
 * steps on ESP32/ESP32-S3 (no Flash libgcc call, no float register spills),
 * portable 1.0f / x on ESP32-P4 and host. */
static inline __attribute__((always_inline)) float craft_fast_recipf(float x) {
#if defined(ESP_PLATFORM) && defined(__XTENSA__)
    float r, t;
    __asm__(
        "recip0.s %0, %2\n"
        "const.s  %1, 1\n"
        "msub.s   %1, %2, %0\n"
        "madd.s   %0, %0, %1\n"
        "const.s  %1, 1\n"
        "msub.s   %1, %2, %0\n"
        "madd.s   %0, %0, %1\n"
        : "=&f"(r), "=&f"(t)
        : "f"(x)
    );
    return r;
#else
    return 1.0f / x;
#endif
}
static inline Vec3 v3_norm(Vec3 a) {
    float l = v3_len(a);
    if (l <= 1e-6f) return v3(0, 0, 0);
    return v3_scl(a, 1.0f / l);
}

/* Pack 5-6-5 RGB565 from 0..255 channels. */
static inline uint16_t rgb565(int r, int g, int b) {
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

#endif
