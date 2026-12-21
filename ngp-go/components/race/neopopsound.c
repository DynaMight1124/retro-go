/* Flavor modified sound.c and sound.h from NEOPOP
 *  which was originally based on sn76496.c from MAME
 *  some ideas also taken from NeoPop-SDL code

 *---------------------------------------------------------------------------
 * Originally from
 * NEOPOP : Emulator as in Dreamland
 *
 * Copyright (c) 2001-2002 by neopop_uk
 *---------------------------------------------------------------------------

 *---------------------------------------------------------------------------
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License as published by
 *	the Free Software Foundation; either version 2 of the License, or
 *	(at your option) any later version. See also the license.txt file for
 *	additional informations.
 *---------------------------------------------------------------------------
 */


/************************************************************************
 *                                                                      *
 *	Portions, but not all of this source file are based on MAME v0.60	*
 *	File "sn76496.c". All copyright goes to the original author.		*
 *	The remaining parts, including DAC processing, by neopop_uk			*
 *                                                                      *
 ************************************************************************/

#include "types.h"

#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define SOUND_HOT_ATTR IRAM_ATTR
#else
#define SOUND_HOT_ATTR
#endif

#include "neopopsound.h"

/* Lock-free SPSC queue for Core 0 -> Core 1 PSG register writes.
 * Avoids spinlock stalls on Core 0 during Core 1 audio synthesis. */
#define PSG_WRITE_QUEUE_SIZE 256
#define PSG_WRITE_QUEUE_MASK (PSG_WRITE_QUEUE_SIZE - 1)
typedef struct {
    _u8 is_noise;
    _u8 data;
} psg_write_event_t;
static psg_write_event_t s_psg_queue[PSG_WRITE_QUEUE_SIZE];
static volatile unsigned int s_psg_q_read = 0;
static volatile unsigned int s_psg_q_write = 0;
static int s_sound_sample_rate = 44100;
static int s_dac_accum = 0;

/* ============================================================================= */

SoundChip *toneChip;
SoundChip *noiseChip;
int *fixsoundmahjong;

/* ==== DAC */
#define DAC_BUFFERSIZE		(4 * 1024)
#define DAC_BUFFERMASK		(DAC_BUFFERSIZE - 1)

static _u16* dacBufferL = NULL;

// Lock-free SPSC ring indices (written by Core 0, read by Core 1)
static volatile int dacLBufferRead  = 0;
static volatile int dacLBufferWrite = 0;

/* ============================================================================= */

#define SOUNDCHIPCLOCK	(3072000)	/* Unverified / sounds correct */

#define MAX_OUTPUT 0x7fff
#define STEP 0x10000		/* Fixed point adjuster */

#define MAX_OUTPUT_STEP 0x7fff0000
#define STEP_SHIFT 16

static _u32 VolTable[16];
static _u32 UpdateStep = 0;	/* Number of steps during one sample. */

int sound_allocate_state(void)
{
    if (!toneChip)
        toneChip = (SoundChip*)calloc(1, sizeof(*toneChip));

    if (!noiseChip)
        noiseChip = (SoundChip*)calloc(1, sizeof(*noiseChip));

    if (!fixsoundmahjong)
        fixsoundmahjong = (int*)calloc(1, sizeof(*fixsoundmahjong));

    if (!toneChip || !noiseChip || !fixsoundmahjong)
        return 0;

    return 1;
}

/* Formulas for noise generator */
/* bit0 = output */

/* noise feedback for white noise mode (verified on real SN76489 by John Kortink) */
#define FB_WNOISE 0x14002	/* (16bits) bit16 = bit0(out) ^ bit2 ^ bit15 */

/* noise feedback for periodic noise mode */
#define FB_PNOISE 0x08000	/* 15bit rotate */

/* noise generator start preset (for periodic noise) */
#define NG_PRESET 0x0f35

#define max(a,b) (a>b?a:b)
#define min(a,b) (a<b?a:b)

/* ============================================================================= */

void audio_dac_init(void)
{
    if (!dacBufferL) {
        dacBufferL = (_u16*)malloc(DAC_BUFFERSIZE * sizeof(_u16));
    }

    dacLBufferRead  = 0;
    dacLBufferWrite = 0;
    s_dac_accum     = 0;
    if (dacBufferL)
        memset(dacBufferL, 0, DAC_BUFFERSIZE * sizeof(_u16));
}

static inline _u16 sample_chip_tone(void)
{
   SoundChip *chip = toneChip;
   int i;
   unsigned int out = 0;

   if (!chip)
      return 0;

   for (i = 0; i < 3; i++)
   {
      const _u32 volume = chip->Volume[i];
      if (!volume)
         continue;

      int vol = 0;
      const int period = chip->Period[i];
      if (chip->Output[i]) vol += chip->Count[i];
      chip->Count[i] -= STEP;

      if (chip->Count[i] <= 0)
      {
         const int period2 = period << 1;
         if (period2 > 0 && -chip->Count[i] >= (period2 << 2))
         {
            const int skip = (-chip->Count[i]) / period2;
            chip->Count[i] += skip * period2;
            vol += skip * period;
         }
         while (chip->Count[i] <= 0)
         {
            chip->Count[i] += period;
            if (chip->Count[i] > 0)
            {
               chip->Output[i] ^= 1;
               if (chip->Output[i]) vol += period;
               break;
            }
            chip->Count[i] += period;
            vol += period;
         }
      }
      if (chip->Output[i]) vol -= chip->Count[i];
      out += (unsigned int)vol * volume;
   }

   if (out > MAX_OUTPUT_STEP)
      out = MAX_OUTPUT_STEP;

   return out>>STEP_SHIFT;
}

/* ============================================================================= */

static inline _u16 sample_chip_noise(void)
{
   SoundChip *chip = noiseChip;
   int vol3 = 0;
   unsigned int out;
   int left;

   if (!chip || !chip->Volume[3])
      return 0;

   /* vol[] keeps track of how long each square wave stays */
   /* in the 1 position during the sample period. */
   {
      left = STEP;
      do
      {
         int nextevent = min(chip->Count[3],left);

         if (chip->Output[3])
            vol3 += chip->Count[3];
         chip->Count[3] -= nextevent;
         if (chip->Count[3] <= 0)
         {
            if (chip->RNG & 1)
               chip->RNG ^= chip->NoiseFB;
            chip->RNG >>= 1;
            chip->Output[3] = chip->RNG & 1;
            chip->Count[3] += chip->Period[3];
            if (chip->Output[3])
               vol3 += chip->Period[3];
         }
         if (chip->Output[3])
            vol3 -= chip->Count[3];

         left -= nextevent;
      } while (left > 0);
   }
   out = (unsigned int)vol3 * chip->Volume[3];

   if (out > MAX_OUTPUT_STEP)
      out = MAX_OUTPUT_STEP;

   return out>>STEP_SHIFT;
}

/* ============================================================================= */

static void apply_sound_chip_write(SoundChip* chip, _u8 data);

void sound_flush_writes(void)
{
   unsigned int r = s_psg_q_read;
   const unsigned int w = s_psg_q_write;
   while (r != w)
   {
      const psg_write_event_t ev = s_psg_queue[r];
      r = (r + 1) & PSG_WRITE_QUEUE_MASK;
      apply_sound_chip_write(ev.is_noise ? noiseChip : toneChip, ev.data);
   }
   s_psg_q_read = r;
}

void SOUND_HOT_ATTR sound_update(_u16* chip_buffer, int length_bytes)
{
   if (!toneChip || !noiseChip)
   {
      memset(chip_buffer, 0, length_bytes);
      return;
   }

   sound_flush_writes();

   int samples = length_bytes >> 1; /* turn it into words */
   while (samples-- > 0)
   {
      /* Mix a mono track out of: (Tone + Noise) >> 1
       * Write it to the sound buffer */
      *(chip_buffer++) = (sample_chip_tone() + sample_chip_noise()) >> 1;
   }
}

/* ============================================================================= */

void WriteSoundChip(SoundChip* chip, _u8 data)
{
   if (!chip)
      return;

   const unsigned int w = s_psg_q_write;
   const unsigned int next_w = (w + 1) & PSG_WRITE_QUEUE_MASK;
   if (next_w == s_psg_q_read)
      return; /* queue full, drop oldest/newest safely without blocking Core 0 */

   s_psg_queue[w].is_noise = (chip == noiseChip) ? 1 : 0;
   s_psg_queue[w].data = data;
   s_psg_q_write = next_w;
}

static void apply_sound_chip_write(SoundChip* chip, _u8 data)
{
	if (!chip)
		return;

	/* Command */
	if (data & 0x80)
	{
		int r = (data & 0x70) >> 4;
		int c = r>>1;

		chip->LastRegister = r;
		chip->Register[r] = (chip->Register[r] & 0x3f0) | (data & 0x0f);

		switch(r)
      {
         case 0:	/* tone 0 : frequency */
         case 2:	/* tone 1 : frequency */
         case 4:	/* tone 2 : frequency */
            chip->Period[c] = UpdateStep * chip->Register[r];
            if (chip->Period[c] == 0)
               chip->Period[c] = UpdateStep;
            if (r == 4)
            {
               /* update noise shift frequency */
               if ((chip->Register[6] & 0x03) == 0x03)
                  chip->Period[3] = chip->Period[2]<<1;
            }
            break;

         case 1:	/* tone 0 : volume */
         case 3:	/* tone 1 : volume */
         case 5:	/* tone 2 : volume */
         case 7:	/* noise  : volume */
#ifdef NEOPOP_DEBUG
            if (filter_sound)
            {
               if (chip == toneChip)
                  system_debug_message("sound (T): Set Tone %d Volume to %d (0 = min, 15 = max)", c, 15 - (data & 0xF));
               else
                  system_debug_message("sound (N): Set Tone %d Volume to %d (0 = min, 15 = max)", c, 15 - (data & 0xF));
            }
#endif
            chip->Volume[c] = VolTable[data & 0xF];
            break;

         case 6:	/* noise  : frequency, mode */
            {
               int n = chip->Register[6];
#ifdef NEOPOP_DEBUG
               if (filter_sound)
               {
                  char *pm, *nm = "White";
                  if ((n & 4)) nm = "Periodic";

                  switch(n & 3)
                  {
                     case 0: pm = "N/512"; break;
                     case 1: pm = "N/1024"; break;
                     case 2: pm = "N/2048"; break;
                     case 3: pm = "Tone#2"; break;
                  }

                  if (chip == toneChip)
                     system_debug_message("sound (T): Set Noise Mode to %s, Period = %s", nm, pm);
                  else
                     system_debug_message("sound (N): Set Noise Mode to %s, Period = %s", nm, pm);
               }
#endif
               chip->NoiseFB = (n & 4) ? FB_WNOISE : FB_PNOISE;
               n &= 3;
               /* N/512,N/1024,N/2048,Tone #2 output */
               chip->Period[3] = (n == 3) ? 2 * chip->Period[2] : (UpdateStep << (5+n));

               /* reset noise shifter */
               chip->RNG = NG_PRESET;
               chip->Output[3] = chip->RNG & 1;

            }
            break;
      }
	}
	else
	{
		int r = chip->LastRegister;
		int c = r/2;

		switch (r)
      {
         case 0:	/* tone 0 : frequency */
         case 2:	/* tone 1 : frequency */
         case 4:	/* tone 2 : frequency */
            chip->Register[r] = (chip->Register[r] & 0x0f) | ((data & 0x3f) << 4);
            chip->Period[c] = UpdateStep * chip->Register[r];
            if (chip->Period[c] == 0) chip->Period[c] = UpdateStep;
            if (r == 4)
            {
               /* update noise shift frequency */
               if ((chip->Register[6] & 0x03) == 0x03)
                  chip->Period[3] = chip->Period[2]<<1;
            }
#ifdef NEOPOP_DEBUG
            if (filter_sound)
            {
               if (chip == toneChip)
                  system_debug_message("sound (T): Set Tone %d Frequency to %d", c, chip->Register[r]);
               else
                  system_debug_message("sound (N): Set Tone %d Frequency to %d", c, chip->Register[r]);
            }
#endif
            break;
      }
	}
}

/* ============================================================================= */

void dac_writeL(unsigned char data)
{
   unsigned i;
   unsigned conv;

   /* Scale 8 kHz DAC writes to the active output sample rate
    * (e.g. 22050/8000 = 2.756, 44100/8000 = 5.5125). */
   s_dac_accum += s_sound_sample_rate;
   conv = (unsigned)(s_dac_accum / 8000);
   s_dac_accum %= 8000;

   /* Arregla el sonido del Super Real Mahjong */
   if (fixsoundmahjong && *fixsoundmahjong > 500 && conv > 2)
      conv = (conv + 1) >> 1;

   if (!dacBufferL)
      return;

	   int w = dacLBufferWrite;
	   const int r = dacLBufferRead;
	   const _u16 sample = (_u16)((data - 0x80) << 8);
	   for(i=0;i<conv;i++)
	   {
	      int next_w = (w + 1) & DAC_BUFFERMASK;
	      if (next_w == r)
	         break;
	      dacBufferL[w] = sample;
	      w = next_w;
	   }
	   dacLBufferWrite = w;

}
 
void SOUND_HOT_ATTR dac_update(_u16* dac_buffer, int length_bytes)
{
	if (!dacBufferL)
	{
		memset(dac_buffer, 0, length_bytes);
		return;
	}

	int r = dacLBufferRead;
	const int w = dacLBufferWrite;
	int samples = length_bytes >> 1;
	while (samples-- > 0)
	{
		if (r != w)
		{
			*(dac_buffer++) = dacBufferL[r];
			r = (r + 1) & DAC_BUFFERMASK;
		}
		else
		{
			*(dac_buffer++) = 0;
		}
	}
	dacLBufferRead = r;
}

/*============================================================================= */

/*Resets the sound chips, also used whenever sound options are changed */
void sound_init(int SampleRate)
{
	int i;
	double out;

	if (!sound_allocate_state())
		return;

	s_sound_sample_rate = SampleRate > 0 ? SampleRate : 44100;
	s_psg_q_read = 0;
	s_psg_q_write = 0;
	s_dac_accum = 0;

	/* the base clock for the tone generators is the chip clock divided by 16; */
	/* for the noise generator, it is clock / 256. */
	/* Here we calculate the number of steps which happen during one sample */
	/* at the given sample rate. No. of events = sample rate / (clock/16). */
	/* STEP is a multiplier used to turn the fraction into a fixed point */
	/* number. */
	UpdateStep = (_u32)(((double)STEP * SampleRate * 16) / SOUNDCHIPCLOCK);

	/* Initialise Left Chip */
	memset(toneChip, 0, sizeof(*toneChip));

	/* Initialise Right Chip */
	memset(noiseChip, 0, sizeof(*noiseChip));
	*fixsoundmahjong = 0;

	/* Default register settings */
	for (i = 0;i < 8;i+=2)
	{
		toneChip->Register[i] = 0;
		toneChip->Register[i + 1] = 0x0f;	/* volume = 0 */
		noiseChip->Register[i] = 0;
		noiseChip->Register[i + 1] = 0x0f;	/* volume = 0 */
	}

	for (i = 0;i < 4;i++)
	{
		toneChip->Output[i] = 0;
		toneChip->Period[i] = toneChip->Count[i] = UpdateStep;
		noiseChip->Output[i] = 0;
		noiseChip->Period[i] = noiseChip->Count[i] = UpdateStep;
	}

	/* Build the volume table */
	out = MAX_OUTPUT / 3;

	/* build volume table (2dB per step) */
	for (i = 0;i < 15;i++)
	{
		VolTable[i] = (_u32)out;
		out /= 1.258925412;	/* = 10 ^ (2/20) = 2dB */
	}
	VolTable[15] = 0;

	/* Clear the DAC buffer */
	if (dacBufferL)
	{
		for (i = 0; i < DAC_BUFFERSIZE; i++)
			dacBufferL[i] = 0;
	}

	dacLBufferRead  = 0;
	dacLBufferWrite = 0;
}

/* ============================================================================= */

void system_sound_chipreset(void)
{
   /* Initialises sound chips, matching frequencies */
   sound_init(44100);
}

int sound_system_init(void)
{
   if (!sound_allocate_state())
      return 0;

   system_sound_chipreset();	/* Resets chips */
   return 1;
}
