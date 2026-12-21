/*
    SN76489 emulation
    by Maxim in 2001 and 2002
    converted from my original Delphi implementation

    I'm a C newbie so I'm sure there are loads of stupid things
    in here which I'll come back to some day and redo

    Includes:
    - Super-high quality tone channel "oversampling" by calculating fractional positions on transitions
    - Noise output pattern reverse engineered from actual SMS output
    - Volume levels taken from actual SMS output

    07/08/04  Charles MacDonald
    Modified for use with SMS Plus:
    - Added support for multiple PSG chips.
    - Added reset/config/update routines.
    - Added context management routines.
    - Removed SN76489_GetValues().
    - Removed some unused variables.

    07/08/04  bzhxx few simplication for gwenesis to fit on MCU
*/


#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <signal.h>
#include <stdio.h>
#include <math.h>
#include <limits.h>
#include "gwenesis_bus.h"
#include "gwenesis_sn76489.h"
#include "gwenesis_savestate.h"

#define NoiseInitialState   0x8000  /* Initial state of shift register */
#define PSG_CUTOFF          0x6     /* Value below which PSG does not output */

// #define PSG_MAX_VOLUME 2800
// static const uint16 chanVolume[16] = {
//   PSG_MAX_VOLUME,               /*  MAX  */
//   PSG_MAX_VOLUME * 0.794328234, /* -2dB  */
//   PSG_MAX_VOLUME * 0.630957344, /* -4dB  */
//   PSG_MAX_VOLUME * 0.501187233, /* -6dB  */
//   PSG_MAX_VOLUME * 0.398107170, /* -8dB  */
//   PSG_MAX_VOLUME * 0.316227766, /* -10dB */
//   PSG_MAX_VOLUME * 0.251188643, /* -12dB */
//   PSG_MAX_VOLUME * 0.199526231, /* -14dB */
//   PSG_MAX_VOLUME * 0.158489319, /* -16dB */
//   PSG_MAX_VOLUME * 0.125892541, /* -18dB */
//   PSG_MAX_VOLUME * 0.1,         /* -20dB */
//   PSG_MAX_VOLUME * 0.079432823, /* -22dB */
//   PSG_MAX_VOLUME * 0.063095734, /* -24dB */
//   PSG_MAX_VOLUME * 0.050118723, /* -26dB */
//   PSG_MAX_VOLUME * 0.039810717, /* -28dB */
//   0                             /*  OFF  */
// };

#define PSG_MAX_VOLUME 3100

static const int PSGVolumeValues[16] = {
  PSG_MAX_VOLUME,                          /*  0: MAX    */
  (int)(PSG_MAX_VOLUME * 0.794328234),     /*  1: -2dB   */
  (int)(PSG_MAX_VOLUME * 0.630957344),     /*  2: -4dB   */
  (int)(PSG_MAX_VOLUME * 0.501187233),     /*  3: -6dB   */
  (int)(PSG_MAX_VOLUME * 0.398107170),     /*  4: -8dB   */
  (int)(PSG_MAX_VOLUME * 0.316227766),     /*  5: -10dB  */
  (int)(PSG_MAX_VOLUME * 0.251188643),     /*  6: -12dB  */
  (int)(PSG_MAX_VOLUME * 0.199526231),     /*  7: -14dB  */
  (int)(PSG_MAX_VOLUME * 0.158489319),     /*  8: -16dB  */
  (int)(PSG_MAX_VOLUME * 0.125892541),     /*  9: -18dB  */
  (int)(PSG_MAX_VOLUME * 0.1),             /* 10: -20dB  */
  (int)(PSG_MAX_VOLUME * 0.079432823),     /* 11: -22dB  */
  (int)(PSG_MAX_VOLUME * 0.063095734),     /* 12: -24dB  */
  (int)(PSG_MAX_VOLUME * 0.050118723),     /* 13: -26dB  */
  (int)(PSG_MAX_VOLUME * 0.039810717),     /* 14: -28dB  */
  0                                        /* 15: OFF    */
};

static SN76489_Context gwenesis_SN76489;

void gwenesis_SN76489_Init( int PSGClockValue, int SamplingRate,int freq_divisor)
{
    gwenesis_SN76489.dClock=(float)PSGClockValue/16/SamplingRate;
    gwenesis_SN76489.divisor = freq_divisor;

    gwenesis_SN76489_Reset();
}

void gwenesis_SN76489_Reset()
{
    int i;

    for(i = 0; i <= 3; i++)
    {
        /* Initialise PSG state */
        gwenesis_SN76489.Registers[2*i] = 1;         /* tone freq=1 */
        gwenesis_SN76489.Registers[2*i+1] = 0xf;     /* vol=off */
        gwenesis_SN76489.NoiseFreq = 0x10;

        /* Set counters to 0 */
        gwenesis_SN76489.ToneFreqVals[i] = 0;

        /* Set flip-flops to 1 */
        gwenesis_SN76489.ToneFreqPos[i] = 1;

        /* Set intermediate positions to do-not-use value */
        gwenesis_SN76489.IntermediatePos[i] = LONG_MIN;
    }

    gwenesis_SN76489.LatchedRegister=0;

    /* Initialise noise generator */
    gwenesis_SN76489.NoiseShiftRegister=NoiseInitialState;

    /* Zero clock */
    gwenesis_SN76489.Clock=0;
    sn76489_index=0;
    sn76489_clock=0;

}

void gwenesis_SN76489_SetContext(uint8 *data)
{
    memcpy(&gwenesis_SN76489, data, sizeof(SN76489_Context));
}

void gwenesis_SN76489_GetContext(uint8 *data)
{
    memcpy(data, &gwenesis_SN76489, sizeof(SN76489_Context));
}

uint8 *gwenesis_SN76489_GetContextPtr()
{
    return (uint8 *)&gwenesis_SN76489;
}

int gwenesis_SN76489_GetContextSize(void)
{
    return sizeof(SN76489_Context);
}
static inline void gwenesis_SN76489_Update(INT16 *buffer, int length)
{
    int i, j;

    for(j = 0; j < length; j++)
    {
        for (i=0;i<=2;++i)
            if (gwenesis_SN76489.IntermediatePos[i]!=LONG_MIN)
                gwenesis_SN76489.Channels[i]=PSGVolumeValues[gwenesis_SN76489.Registers[2*i+1]]*gwenesis_SN76489.IntermediatePos[i]/65536;
            else
                gwenesis_SN76489.Channels[i]=PSGVolumeValues[gwenesis_SN76489.Registers[2*i+1]]*gwenesis_SN76489.ToneFreqPos[i];

        gwenesis_SN76489.Channels[3]=(short)(PSGVolumeValues[gwenesis_SN76489.Registers[7]]*(gwenesis_SN76489.NoiseShiftRegister & 0x1));

        gwenesis_SN76489.Channels[3]<<=1; /* Double noise volume to make some people happy */

        buffer[j] = (gwenesis_SN76489.Channels[0]);
        buffer[j] += (gwenesis_SN76489.Channels[1]);
        buffer[j] += (gwenesis_SN76489.Channels[2]);
        buffer[j] += (gwenesis_SN76489.Channels[3]);

        gwenesis_SN76489.Clock+=gwenesis_SN76489.dClock;
        gwenesis_SN76489.NumClocksForSample=(int)gwenesis_SN76489.Clock;  /* truncates */
        gwenesis_SN76489.Clock-=gwenesis_SN76489.NumClocksForSample;  /* remove integer part */

        /* Decrement tone channel counters */
        for (i=0;i<=2;++i)
            gwenesis_SN76489.ToneFreqVals[i]-=gwenesis_SN76489.NumClocksForSample;

        gwenesis_SN76489.ToneFreqVals[3]-=gwenesis_SN76489.NumClocksForSample;

        /* Tone channels: */
        for (i=0;i<=2;++i) {
            if (gwenesis_SN76489.ToneFreqVals[i]<=0) {   /* If it gets below 0... */
                int reg = gwenesis_SN76489.Registers[i*2];
                if (reg>PSG_CUTOFF) {
                    /* Calculate how much of the sample is + and how much is - */
                    /* Go to floating point and include the clock fraction for extreme accuracy :D */
                    /* Store as long int, maybe it's faster? I'm not very good at this */
                    gwenesis_SN76489.IntermediatePos[i]=(long)((gwenesis_SN76489.NumClocksForSample-gwenesis_SN76489.Clock+2*gwenesis_SN76489.ToneFreqVals[i])*gwenesis_SN76489.ToneFreqPos[i]/(gwenesis_SN76489.NumClocksForSample+gwenesis_SN76489.Clock)*65536);
                    gwenesis_SN76489.ToneFreqPos[i]=-gwenesis_SN76489.ToneFreqPos[i]; /* Flip the flip-flop */
                } else {
                    gwenesis_SN76489.ToneFreqPos[i]=1;   /* stuck value */
                    gwenesis_SN76489.IntermediatePos[i]=LONG_MIN;
                }
                if (reg <= 0) reg = 1;
                gwenesis_SN76489.ToneFreqVals[i]+=reg*(gwenesis_SN76489.NumClocksForSample/reg+1);
            } else gwenesis_SN76489.IntermediatePos[i]=LONG_MIN;
        }

        /* Noise channel, at its own frequency or at tone2's. */
        {
            int noise_step = (gwenesis_SN76489.NoiseFreq != 0x80) ? gwenesis_SN76489.NoiseFreq : gwenesis_SN76489.Registers[4];
            if (noise_step <= 0) noise_step = 1;
            while (gwenesis_SN76489.ToneFreqVals[3] <= 0) {
                gwenesis_SN76489.ToneFreqVals[3] += noise_step;
                gwenesis_SN76489.ToneFreqPos[3] = -gwenesis_SN76489.ToneFreqPos[3]; /* Flip the flip-flop */
                if (gwenesis_SN76489.ToneFreqPos[3] == 1) {    /* Only once per cycle... */
                    int Feedback = gwenesis_SN76489.NoiseShiftRegister;
                    /* white noise feeds back parity of bits 0 and 3, periodic noise bit 0 */
                    if (gwenesis_SN76489.Registers[6] & 0x4)
                        Feedback ^= Feedback >> 3;
                    gwenesis_SN76489.NoiseShiftRegister = (gwenesis_SN76489.NoiseShiftRegister >> 1) | ((Feedback & 1) << 15);
                }
            }
        }
    }
}
/* SN76589 execution */
extern int scan_line;
void gwenesis_SN76489_run(int target) {
 
if ( sn76489_clock >= target) return;

  int sn76489_prev_index = sn76489_index;
  sn76489_index += (target-sn76489_clock) / gwenesis_SN76489.divisor;
  if (sn76489_index > sn76489_prev_index) {
    gwenesis_SN76489_Update(gwenesis_sn76489_buffer + sn76489_prev_index, sn76489_index-sn76489_prev_index);
    sn76489_clock = sn76489_index*gwenesis_SN76489.divisor;
  } else {
    sn76489_index = sn76489_prev_index;
  }
}
extern int gwenesis_audio_queue_write(int target, unsigned int addr, unsigned int val);

void gwenesis_SN76489_WriteDirect(int data)
{
  int reg, val;
  if (data & 0x80) {
    /* Latch/data byte  %1 cc t dddd */
    reg = ((data >> 4) & 0x07);
    gwenesis_SN76489.LatchedRegister = reg;
    val = (gwenesis_SN76489.Registers[reg] & 0x3f0) | (data & 0xf);
  } else {
    /* Data byte        %0 - dddddd */
    reg = gwenesis_SN76489.LatchedRegister;
    if (!(reg % 2) && (reg < 5))
      val = (gwenesis_SN76489.Registers[reg] & 0x00f) | ((data & 0x3f) << 4);
    else
      val = data & 0x0f;
  }
  switch (reg) {
    case 0:
    case 2:
    case 4: /* Tone channels */
      if (val == 0) val = 1; /* Zero frequency changed to 1 to avoid div/0 */
      gwenesis_SN76489.Registers[reg] = val;
      break;
    case 6: /* Noise */
      gwenesis_SN76489.Registers[reg] = val;
      gwenesis_SN76489.NoiseShiftRegister = NoiseInitialState;   /* reset shift register */
      gwenesis_SN76489.NoiseFreq = 0x10 << (val & 0x3);          /* set noise signal generator frequency */
      break;
    default:
      gwenesis_SN76489.Registers[reg] = val;
      break;
  }
}

void gwenesis_SN76489_Write(int data, int target)
{
  if (gwenesis_audio_queue_write(target, 0xFFFF, data))
    return;

  if (GWENESIS_AUDIO_ACCURATE == 1)
    gwenesis_SN76489_run(target);

  gwenesis_SN76489_WriteDirect(data);
}

void gwenesis_sn76489_save_state() {
  SaveState* state;
  state = saveGwenesisStateOpenForWrite("sn76489");
  saveGwenesisStateSetBuffer(state, "gwenesis_SN76489", &gwenesis_SN76489, sizeof(gwenesis_SN76489));

}

void gwenesis_sn76489_load_state() {
  SaveState* state = saveGwenesisStateOpenForRead("sn76489");
  saveGwenesisStateGetBuffer(state, "gwenesis_SN76489", &gwenesis_SN76489, sizeof(gwenesis_SN76489));

}
