#ifndef RETROGO_PLATFORM_RG_H_
#define RETROGO_PLATFORM_RG_H_

#include <stdint.h>

/* Callbacks / state shared between main.c and platform_rg.c */
extern int rg_atari_port0;
extern int rg_atari_trig0;
extern int rg_atari_key_code;
extern int rg_atari_key_shift;
extern int rg_atari_key_consol;
extern int rg_atari_pot_x;
extern int rg_atari_pot_y;
extern int rg_atari_audio_samples;
extern int rg_atari_fb_width;
extern int rg_atari_fb_xoff;
extern int rg_atari_fb_stride;

typedef void (*rg_atari_palette_cb_t)(void);
extern rg_atari_palette_cb_t rg_atari_palette_cb;

#endif /* RETROGO_PLATFORM_RG_H_ */
