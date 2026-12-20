/*
 * ThumbyCraft — Retro-Go settings persistence. See craft_settings.h.
 *
 * settings.bin is one Settings struct: a 4-byte magic, a version byte,
 * then one byte per setting. Every field is a uint8_t, so the struct has
 * no padding and can be compared and written as raw bytes. A file whose
 * magic, version or size does not match is ignored, and the next change
 * overwrites it.
 */
#include "craft_settings.h"

#include "craft_audio.h"
#include "craft_main.h"
#include "craft_menu.h"
#include "craft_render.h"
#include "rg_system.h"

#include "esp_log.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "craft_settings";

#define SETTINGS_VERSION 1

typedef struct {
    uint8_t magic[4];          /* "TCS1" */
    uint8_t version;
    uint8_t invert_y;
    uint8_t show_fps;
    uint8_t far_lod;
    uint8_t groundcover;
    uint8_t interlace;
    uint8_t lowres;
    uint8_t torch_light;
    uint8_t music_on;
    uint8_t music_vol_pct;     /* 0..100 */
    uint8_t master_vol_pct;    /* 0..100 */
    uint8_t autosave_level;
    uint8_t scheme;            /* CRAFT_SCHEME_MIN..CRAFT_SCHEME_MAX */
} Settings;

static char     s_root[240];
static char     s_path[256];
static Settings s_stored;      /* what settings.bin holds now */
static bool     s_have_stored;

void craft_settings_set_root(const char *root) {
    if (!root || !root[0]) return;
    int rn = snprintf(s_root, sizeof s_root, "%s", root);
    int pn = snprintf(s_path, sizeof s_path, "%s/settings.bin", root);
    if (rn < 0 || (size_t)rn >= sizeof s_root ||
        pn < 0 || (size_t)pn >= sizeof s_path) {
        /* A truncated path would read and write some other file. */
        ESP_LOGE(TAG, "root too long for settings path: %s", root);
        s_root[0] = '\0';
        s_path[0] = '\0';
    }
}

static void capture(Settings *s) {
    memset(s, 0, sizeof *s);
    memcpy(s->magic, "TCS1", 4);
    s->version        = SETTINGS_VERSION;
    s->invert_y       = craft_main_get_invert_y();
    s->show_fps       = craft_main_get_show_fps();
    s->far_lod        = craft_render_get_far_lod();
    s->groundcover    = craft_render_get_groundcover();
    s->interlace      = craft_render_get_interlace();
    s->lowres         = craft_render_get_lowres();
    s->torch_light    = craft_render_get_torch_light();
    s->music_on       = craft_audio_music_is_enabled();
    s->music_vol_pct  = (uint8_t)(craft_audio_music_get_volume() * 100.0f + 0.5f);
    s->master_vol_pct = (uint8_t)(craft_main_get_master_volume() * 100.0f + 0.5f);
    s->autosave_level = (uint8_t)craft_main_autosave_level();
    s->scheme         = (uint8_t)craft_main_scheme();
}

void craft_settings_apply(void) {
    if (!s_path[0]) return;

    Settings s;
    FILE *f = fopen(s_path, "rb");
    size_t got = 0;
    if (f) {
        got = fread(&s, 1, sizeof s, f);
        fclose(f);
    }
    if (got != sizeof s || memcmp(s.magic, "TCS1", 4) != 0 ||
        s.version != SETTINGS_VERSION) {
        if (f) ESP_LOGW(TAG, "%s unrecognised, using defaults", s_path);
        /* Record the defaults as stored so poll() only writes once the
         * player actually changes something. */
        capture(&s_stored);
        s_have_stored = true;
        return;
    }

    craft_main_set_invert_y(s.invert_y != 0);
    craft_main_set_show_fps(s.show_fps != 0);
    craft_render_set_far_lod(s.far_lod != 0);
    craft_render_set_groundcover(s.groundcover != 0);
    craft_render_set_interlace(s.interlace != 0);
    craft_render_set_lowres(s.lowres != 0);
    craft_render_set_torch_light(s.torch_light != 0);
    craft_audio_music_enable(s.music_on != 0);
    craft_audio_music_set_volume((s.music_vol_pct > 100 ? 100 : s.music_vol_pct) / 100.0f);
    craft_main_set_master_volume((s.master_vol_pct > 100 ? 100 : s.master_vol_pct) / 100.0f);
    if (s.autosave_level >= 1 && s.autosave_level <= 4)
        craft_main_set_autosave_level(s.autosave_level);
    if (s.scheme >= CRAFT_SCHEME_MIN && s.scheme <= CRAFT_SCHEME_MAX)
        craft_main_set_scheme(s.scheme);

    /* Re-read rather than copy the file, so s_stored reflects any value
     * the engine clamped. */
    capture(&s_stored);
    s_have_stored = true;
    ESP_LOGI(TAG, "settings loaded from %s", s_path);
}

void craft_settings_poll(void) {
    if (!s_path[0] || craft_menu_is_open()) return;

    Settings now;
    capture(&now);
    if (s_have_stored && memcmp(&now, &s_stored, sizeof now) == 0) return;

    if (s_root[0]) rg_storage_mkdir(s_root);

    FILE *f = fopen(s_path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "open %s for write failed", s_path);
        /* Remember it anyway so a read-only root does not retry every
         * frame; the next change tries again. */
        s_stored = now;
        s_have_stored = true;
        return;
    }
    size_t put = fwrite(&now, 1, sizeof now, f);
    bool ok = (fclose(f) == 0) && put == sizeof now;
    if (!ok) ESP_LOGE(TAG, "settings write failed (%u/%u bytes)",
                      (unsigned)put, (unsigned)sizeof now);
    else     ESP_LOGI(TAG, "settings saved");
    s_stored = now;
    s_have_stored = true;
}
