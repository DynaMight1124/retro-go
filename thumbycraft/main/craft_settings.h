/*
 * ThumbyCraft — Retro-Go settings persistence.
 *
 * The engine keeps pause-menu settings in RAM only: craft_main_init
 * resets invert Y and music, and the render toggles, Show FPS, control
 * scheme and autosave level reset on every boot. This file stores them
 * in <root>/settings.bin, next to the world saves, so they apply to
 * every world and survive a restart.
 */
#ifndef CRAFT_SETTINGS_H
#define CRAFT_SETTINGS_H

/* Directory to keep settings.bin in. Without a call, nothing is read or
 * written (no writable storage). */
void craft_settings_set_root(const char *root);

/* Read settings.bin and push its values into the engine. Call after the
 * world is initialised or loaded, since craft_main_init resets some of
 * them. A missing or unrecognised file leaves the engine defaults. */
void craft_settings_apply(void);

/* Call once per frame. Writes settings.bin when a setting differs from
 * what was last stored, but only while the menu is closed, so holding a
 * slider does not write on every step. */
void craft_settings_poll(void);

#endif
