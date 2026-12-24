/* ----------------------------------------------------------------------------
 *   ___  ___  ___  ___       ___  ____  ___  _  _
 *  /__/ /__/ /  / /__  /__/ /__    /   /_   / |/ /
 * /    / \  /__/ ___/ ___/ ___/   /   /__  /    /  emulator
 *
 * ----------------------------------------------------------------------------
 * Copyright 2005 Greg Stanton
 * 
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 * ----------------------------------------------------------------------------
 * PokeySound is Copyright(c) 1997 by Ron Fries
 *                                                                           
 * This library is free software; you can redistribute it and/or modify it   
 * under the terms of version 2 of the GNU Library General Public License    
 * as published by the Free Software Foundation.                             
 *                                                                           
 * This library is distributed in the hope that it will be useful, but       
 * WITHOUT ANY WARRANTY; without even the implied warranty of                
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Library 
 * General Public License for more details.                                  
 * To obtain a copy of the GNU Library General Public License, write to the  
 * Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.   
 *                                                                           
 * Any permitted reproduction of these routines, in whole or in part, must   
 * bear this legend.                                                         
 * ----------------------------------------------------------------------------
 * Pokey.c
 * ----------------------------------------------------------------------------
 */
#include <stdlib.h>
#include "Pokey.h"
#include "ProSystem.h"
#define POKEY_NOTPOLY5 0x80
#define POKEY_POLY4 0x40
#define POKEY_PURE 0x20
#define POKEY_VOLUME_ONLY 0x10
#define POKEY_VOLUME_MASK 0x0f
#define POKEY_POLY9 0x80 
#define POKEY_CH1_179 0x40
#define POKEY_CH3_179 0x20
#define POKEY_CH1_CH2 0x10
#define POKEY_CH3_CH4 0x08
#define POKEY_CH1_FILTER 0x04
#define POKEY_CH2_FILTER 0x02
#define POKEY_CLOCK_15 0x01
#define POKEY_DIV_64 28
#define POKEY_DIV_15 114
#define POKEY_POLY4_SIZE 0x000f
#define POKEY_POLY5_SIZE 0x001f
#define POKEY_POLY9_SIZE 0x01ff
#define POKEY_POLY17_SIZE 0x0001ffff
#define POKEY_CHANNEL1 0
#define POKEY_CHANNEL2 1
#define POKEY_CHANNEL3 2
#define POKEY_CHANNEL4 3
#define POKEY_SAMPLE 4

uint8_t pokey_buffer[POKEY_BUFFER_SIZE] = {0};
uint32_t pokey_size = 524;

static uint32_t pokey_frequency = 1787520;
static uint32_t pokey_sampleRate = 31440;
uint32_t pokey_soundCntr = 0;
uint8_t pokey_audf[4];
uint8_t pokey_audc[4];
uint8_t pokey_audctl;
uint8_t pokey_output[4];
uint8_t pokey_outVol[4];
static uint8_t pokey_poly04[POKEY_POLY4_SIZE];
static uint8_t pokey_poly05[POKEY_POLY5_SIZE];
static uint8_t pokey_poly09[POKEY_POLY9_SIZE];
uint32_t pokey_poly17Size;
uint32_t pokey_polyAdjust;
uint32_t pokey_poly04Cntr;
uint32_t pokey_poly05Cntr;
uint32_t pokey_poly17Cntr;
uint32_t pokey_divideMax[4];
uint32_t pokey_divideCount[4];
uint32_t pokey_sampleMax;
uint32_t pokey_sampleCount[2];
uint32_t pokey_baseMultiplier;
uint8_t pokey_skctl;
uint8_t pokey_filterSample[2];

/* Generate poly4 or poly5 using XNOR left-shift LFSR (matches MAME poly_init_4_5).
 * Produces maximal-length sequences of period 15 (size=4) or 31 (size=5). */
static void pokey_gen_poly45(uint8_t *poly, int size)
{
   uint32_t mask   = (uint32_t)((1 << size) - 1);
   uint32_t lfsr   = 0;
   int      xorbit = size - 1;
   int      i;
   for(i = 0; i < (int)mask; i++)
   {
      lfsr    = ((lfsr << 1) | (~((lfsr >> 2) ^ (lfsr >> xorbit)) & 1u)) & mask;
      poly[i] = (uint8_t)(lfsr & 1);
   }
}

/* Generate poly9 using XOR right-shift LFSR (matches MAME poly_init_9_17, size=9).
 * Taps at bits 0 and 5; period 511. */
static void pokey_gen_poly9(uint8_t *poly)
{
   uint32_t lfsr = (uint32_t)POKEY_POLY9_SIZE; /* 0x1ff: all 9 bits set */
   uint32_t i, bit;
   for(i = 0; i < POKEY_POLY9_SIZE; i++)
   {
      bit     = ((lfsr >> 0) ^ (lfsr >> 5)) & 1u;
      poly[i] = (uint8_t)(lfsr & 1);
      lfsr    = (lfsr >> 1) | (bit << 8);
   }
}

void pokey_Reset(void)
{
   int channel;

   pokey_gen_poly45(pokey_poly04, 4);
   pokey_gen_poly45(pokey_poly05, 5);
   pokey_gen_poly9(pokey_poly09);

   pokey_polyAdjust = 0;
   pokey_poly04Cntr = 0;
   pokey_poly05Cntr = 0;
   pokey_poly17Cntr = 0;

   pokey_sampleRate = ((uint32_t)prosystem_frequency * prosystem_scanlines) << 1;
   if (pokey_sampleRate == 0)
      pokey_sampleRate = 31440;
   pokey_sampleMax = ((uint32_t)pokey_frequency << 8) / pokey_sampleRate;

   pokey_sampleCount[0] = 0;
   pokey_sampleCount[1] = 0;

   pokey_poly17Size = POKEY_POLY17_SIZE;

   for(channel = POKEY_CHANNEL1; channel <= POKEY_CHANNEL4; channel++)
   {
      pokey_outVol[channel] = 0;
      pokey_output[channel] = 0;
      pokey_divideCount[channel] = 0;
      pokey_divideMax[channel] = 0x7fffffffL;
      pokey_audc[channel] = 0;
      pokey_audf[channel] = 0;
   }

   pokey_audctl = 0;
   pokey_baseMultiplier = POKEY_DIV_64;
   pokey_skctl = 0x03;
   pokey_filterSample[0] = 0;
   pokey_filterSample[1] = 0;
}                           

void pokey_SetRegister(uint16_t address, uint8_t value)
{
   uint8_t channel;
   uint8_t channelMask;
   uint32_t newValue = 0;

   switch(address)
   {
      case POKEY_AUDF1:
         pokey_audf[POKEY_CHANNEL1] = value;
         channelMask = 1 << POKEY_CHANNEL1;
         if(pokey_audctl & POKEY_CH1_CH2)
            channelMask |= 1 << POKEY_CHANNEL2;
         break;

      case POKEY_AUDC1:
         pokey_audc[POKEY_CHANNEL1] = value;
         channelMask = 1 << POKEY_CHANNEL1;
         break;

      case POKEY_AUDF2:
         pokey_audf[POKEY_CHANNEL2] = value;
         channelMask = 1 << POKEY_CHANNEL2;
         break;

      case POKEY_AUDC2:
         pokey_audc[POKEY_CHANNEL2] = value;
         channelMask = 1 << POKEY_CHANNEL2;
         break;

      case POKEY_AUDF3:
         pokey_audf[POKEY_CHANNEL3] = value;
         channelMask = 1 << POKEY_CHANNEL3;

         if(pokey_audctl & POKEY_CH3_CH4)
            channelMask |= 1 << POKEY_CHANNEL4;
         break;

      case POKEY_AUDC3:
         pokey_audc[POKEY_CHANNEL3] = value;
         channelMask = 1 << POKEY_CHANNEL3;
         break;

      case POKEY_AUDF4:
         pokey_audf[POKEY_CHANNEL4] = value;
         channelMask = 1 << POKEY_CHANNEL4;
         break;

      case POKEY_AUDC4:
         pokey_audc[POKEY_CHANNEL4] = value;
         channelMask = 1 << POKEY_CHANNEL4;
         break;

      case POKEY_AUDCTL:
         pokey_audctl = value;
         channelMask = 15;
         if(pokey_audctl & POKEY_POLY9)
            pokey_poly17Size = POKEY_POLY9_SIZE;
         else
            pokey_poly17Size = POKEY_POLY17_SIZE;
         if(pokey_audctl & POKEY_CLOCK_15)
            pokey_baseMultiplier = POKEY_DIV_15;
         else
            pokey_baseMultiplier = POKEY_DIV_64;
         break;

      case POKEY_SKCTL:
         pokey_skctl = value;
         if((pokey_skctl & 0x03) == 0)
         {
            pokey_poly04Cntr = 0;
            pokey_poly05Cntr = 0;
            pokey_poly17Cntr = 0;
         }
         channelMask = 0;
         break;

      default:
         channelMask = 0;
         break;
   }

   if(channelMask & (1 << POKEY_CHANNEL1))
   {
      if(pokey_audctl & POKEY_CH1_179)
         newValue = pokey_audf[POKEY_CHANNEL1] + 4;
      else
         newValue = (pokey_audf[POKEY_CHANNEL1] + 1) * pokey_baseMultiplier;

      if(newValue != pokey_divideMax[POKEY_CHANNEL1])
      {
         pokey_divideMax[POKEY_CHANNEL1] = newValue;
         if(pokey_divideCount[POKEY_CHANNEL1] > newValue)
            pokey_divideCount[POKEY_CHANNEL1] = 0;
      }
   }

   if(channelMask & (1 << POKEY_CHANNEL2))
   {
      if(pokey_audctl & POKEY_CH1_CH2)
      {
         if(pokey_audctl & POKEY_CH1_179)
            newValue = pokey_audf[POKEY_CHANNEL2] * 256 + pokey_audf[POKEY_CHANNEL1] + 7;
         else
            newValue = (pokey_audf[POKEY_CHANNEL2] * 256 + pokey_audf[POKEY_CHANNEL1] + 1) * pokey_baseMultiplier;
      }
      else
         newValue = (pokey_audf[POKEY_CHANNEL2] + 1) * pokey_baseMultiplier;

      if(newValue != pokey_divideMax[POKEY_CHANNEL2])
      {
         pokey_divideMax[POKEY_CHANNEL2] = newValue;
         if(pokey_divideCount[POKEY_CHANNEL2] > newValue)
            pokey_divideCount[POKEY_CHANNEL2] = newValue;
      }
   }

   if(channelMask & (1 << POKEY_CHANNEL3))
   {
      if(pokey_audctl & POKEY_CH3_179)
         newValue = pokey_audf[POKEY_CHANNEL3] + 4;
      else
         newValue= (pokey_audf[POKEY_CHANNEL3] + 1) * pokey_baseMultiplier;

      if(newValue!= pokey_divideMax[POKEY_CHANNEL3])
      {
         pokey_divideMax[POKEY_CHANNEL3] = newValue;
         if(pokey_divideCount[POKEY_CHANNEL3] > newValue)
            pokey_divideCount[POKEY_CHANNEL3] = newValue;
      }
   }

   if(channelMask & (1 << POKEY_CHANNEL4))
   {
      if(pokey_audctl & POKEY_CH3_CH4)
      {
         if(pokey_audctl & POKEY_CH3_179)
            newValue = pokey_audf[POKEY_CHANNEL4] * 256 + pokey_audf[POKEY_CHANNEL3] + 7;
         else
            newValue = (pokey_audf[POKEY_CHANNEL4] * 256 + pokey_audf[POKEY_CHANNEL3] + 1) * pokey_baseMultiplier;
      }
      else
         newValue = (pokey_audf[POKEY_CHANNEL4] + 1) * pokey_baseMultiplier;

      if(newValue != pokey_divideMax[POKEY_CHANNEL4])
      {
         pokey_divideMax[POKEY_CHANNEL4] = newValue;
         if(pokey_divideCount[POKEY_CHANNEL4] > newValue)
            pokey_divideCount[POKEY_CHANNEL4] = newValue;
      }
   }

   for(channel = POKEY_CHANNEL1; channel <= POKEY_CHANNEL4; channel++)
   {
      if(channelMask & (1 << channel))
      {
         if((pokey_audc[channel] & POKEY_VOLUME_ONLY) || ((pokey_audc[channel] & POKEY_VOLUME_MASK) == 0) || (pokey_divideMax[channel] < (pokey_sampleMax >> 8)))
         {
            pokey_outVol[channel] = pokey_audc[channel] & POKEY_VOLUME_MASK;
            pokey_divideCount[channel] = 0x7fffffff;
            pokey_divideMax[channel] = 0x7fffffff;
         }
      }
   } 
}

static inline uint32_t pokey_mod_mersenne(uint32_t v, uint32_t shift, uint32_t mask)
{
   v = (v & mask) + (v >> shift);
   v = (v & mask) + (v >> shift);
   if(v >= mask)
      v -= mask;
   return v;
}

static inline uint8_t pokey_poly17_bit(uint32_t cntr)
{
   uint32_t x = cntr * 2654435761u;
   return (uint8_t)((x >> 31) ^ ((x >> 15) & 1u));
}

void pokey_Process(uint32_t length)
{
   uint8_t* buffer = pokey_buffer + pokey_soundCntr;
#ifdef MSB_FIRST
   uint32_t* sampleCntrPtr = (uint32_t*)((uint8_t*)(&pokey_sampleCount[0]) + 3);
#else
   uint32_t* sampleCntrPtr = (uint32_t*)((uint8_t*)(&pokey_sampleCount[0]) + 1);
#endif
   uint32_t size = length;
   uint32_t d0 = pokey_divideCount[0];
   uint32_t d1 = pokey_divideCount[1];
   uint32_t d2 = pokey_divideCount[2];
   uint32_t d3 = pokey_divideCount[3];
   uint32_t sampleCnt = *sampleCntrPtr;

   while(length)
   {
      uint8_t nextEvent = POKEY_SAMPLE;
      uint32_t eventMin = sampleCnt;

      if(d0 <= eventMin) { eventMin = d0; nextEvent = 0; }
      if(d1 <= eventMin) { eventMin = d1; nextEvent = 1; }
      if(d2 <= eventMin) { eventMin = d2; nextEvent = 2; }
      if(d3 <= eventMin) { eventMin = d3; nextEvent = 3; }

      d0 -= eventMin;
      d1 -= eventMin;
      d2 -= eventMin;
      d3 -= eventMin;
      sampleCnt -= eventMin;
      pokey_polyAdjust += eventMin;

      if(nextEvent != POKEY_SAMPLE)
      {
         /* Advance poly counters by elapsed clocks unless SKCTL resets them */
         if((pokey_skctl & 0x03) != 0)
         {
            pokey_poly04Cntr = pokey_mod_mersenne(pokey_poly04Cntr + pokey_polyAdjust, 4, POKEY_POLY4_SIZE);
            pokey_poly05Cntr = pokey_mod_mersenne(pokey_poly05Cntr + pokey_polyAdjust, 5, POKEY_POLY5_SIZE);
            if(pokey_poly17Size == POKEY_POLY17_SIZE)
               pokey_poly17Cntr = pokey_mod_mersenne(pokey_poly17Cntr + pokey_polyAdjust, 17, POKEY_POLY17_SIZE);
            else
               pokey_poly17Cntr = pokey_mod_mersenne(pokey_poly17Cntr + pokey_polyAdjust, 9, POKEY_POLY9_SIZE);
         }
         pokey_polyAdjust = 0;

         switch(nextEvent)
         {
            case 0: d0 += pokey_divideMax[0]; break;
            case 1: d1 += pokey_divideMax[1]; break;
            case 2: d2 += pokey_divideMax[2]; break;
            default: d3 += pokey_divideMax[3]; break;
         }

         /* In 16-bit joined mode, the low channel (1 or 3) is the prescaler.
          * It ticks the poly counters above but produces no audio output. */
         if((nextEvent == POKEY_CHANNEL1 && (pokey_audctl & POKEY_CH1_CH2)) ||
            (nextEvent == POKEY_CHANNEL3 && (pokey_audctl & POKEY_CH3_CH4)))
         {
            /* prescaler tick only - skip audio output */
         }
         else
         {
            /* When a filter-clock channel fires, latch the filtered channel's
             * current output and immediately silence it (XOR with itself = 0). */
            if(nextEvent == POKEY_CHANNEL3 && (pokey_audctl & POKEY_CH1_FILTER))
            {
               pokey_filterSample[0] = pokey_output[POKEY_CHANNEL1];
               pokey_outVol[POKEY_CHANNEL1] = 0;
            }
            if(nextEvent == POKEY_CHANNEL4 && (pokey_audctl & POKEY_CH2_FILTER))
            {
               pokey_filterSample[1] = pokey_output[POKEY_CHANNEL2];
               pokey_outVol[POKEY_CHANNEL2] = 0;
            }

            /* Compute this channel's output via poly / pure / volume modes */
            uint8_t audc = pokey_audc[nextEvent];
            if((audc & POKEY_NOTPOLY5) || pokey_poly05[pokey_poly05Cntr])
            {
               if(audc & POKEY_PURE)
                  pokey_output[nextEvent] = !pokey_output[nextEvent];
               else if(audc & POKEY_POLY4)
                  pokey_output[nextEvent] = pokey_poly04[pokey_poly04Cntr];
               else if(pokey_poly17Size == POKEY_POLY9_SIZE)
                  pokey_output[nextEvent] = pokey_poly09[pokey_poly17Cntr];
               else
                  pokey_output[nextEvent] = pokey_poly17_bit(pokey_poly17Cntr);
            }

            /* Apply high-pass filter for ch1/ch2 if enabled:
             * output is heard only when it differs from the latched filter sample. */
            uint8_t filteredOutput = pokey_output[nextEvent];
            if(nextEvent == POKEY_CHANNEL1 && (pokey_audctl & POKEY_CH1_FILTER))
               filteredOutput = pokey_output[POKEY_CHANNEL1] ^ pokey_filterSample[0];
            else if(nextEvent == POKEY_CHANNEL2 && (pokey_audctl & POKEY_CH2_FILTER))
               filteredOutput = pokey_output[POKEY_CHANNEL2] ^ pokey_filterSample[1];

            pokey_outVol[nextEvent] = filteredOutput ? (audc & POKEY_VOLUME_MASK) : 0;
         }
      }
      else
      {
         *sampleCntrPtr = sampleCnt;
#ifdef MSB_FIRST
         *(pokey_sampleCount + 1) += pokey_sampleMax;
#else
         *pokey_sampleCount += pokey_sampleMax;
#endif
         sampleCnt = *sampleCntrPtr;

         uint8_t currentValue = (uint8_t)(pokey_outVol[0] + pokey_outVol[1] + pokey_outVol[2] + pokey_outVol[3]);
         *buffer++ = (uint8_t)((currentValue << 2) + 8);
         length--;
      }
   }

   pokey_divideCount[0] = d0;
   pokey_divideCount[1] = d1;
   pokey_divideCount[2] = d2;
   pokey_divideCount[3] = d3;
   *sampleCntrPtr = sampleCnt;

   pokey_soundCntr += size;
   if(pokey_soundCntr >= pokey_size)
      pokey_soundCntr = 0;
}

void pokey_Clear(void)
{
   int index;

   for(index = 0; index < POKEY_BUFFER_SIZE; index++)
      pokey_buffer[index] = 0;
}
