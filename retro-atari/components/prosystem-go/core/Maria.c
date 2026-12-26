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
 * Maria.c
 * ----------------------------------------------------------------------------
 */
#include <string.h>
#include "Maria.h"
#include "Equates.h"
#include "Pair.h"
#include "Memory.h"
#include "Sally.h"
#include "Cartridge.h"
#define MARIA_LINERAM_SIZE 160

rect maria_displayArea = {0, 16, 319, 258};
rect maria_visibleArea = {0, 26, 319, 248};
uint8_t *maria_surface = NULL;
uint32_t maria_surface_size = MARIA_SURFACE_SIZE;
uint16_t maria_surface_stride = 320;
uint8_t maria_frame_rmode320 = 0;
bool maria_render_enabled = true;
uint16_t maria_scanline = 1;

static uint8_t maria_lineRAM[260];
static uint32_t maria_pal_cache[8];
static uint8_t maria_lut8_cache[32];
static uint16_t maria_lut16_cache[32];
static bool maria_pal_valid = false;
static uint32_t maria_cycles;
static pair maria_dpp;
static pair maria_dp;
static pair maria_pp;
static uint8_t maria_horizontal;
static uint8_t maria_palette;
static int8_t maria_offset;
static uint8_t maria_h08;
static uint8_t maria_h16;
static uint8_t maria_wmode;
static uint8_t maria_kmode;
static bool maria_line_dirty;

static uint8_t maria_ReadByteSouper(uint16_t address)
{
   uint32_t page, chrOffset;
   if((cartridge_souper_mode & CARTRIDGE_SOUPER_MODE_MFT) == 0 || address < 0x8000 ||
      ((cartridge_souper_mode & CARTRIDGE_SOUPER_MODE_CHR) == 0 && address < 0xc000))
   {
      return memory_Read(address);
   }
   if(address >= 0xc000) /* EXRAM */
      return memory_Read(address - 0x8000);
   if(address < 0xa000)  /* Fixed ROM */
      return memory_Read(address + 0x4000);
   page      = (uint16_t)cartridge_souper_chr_bank[(address & 0x80) != 0? 1: 0];
   chrOffset = (((page & 0xfe) << 4) | (page & 1)) << 7;
   return cartridge_LoadROM((address & 0x0f7f) | chrOffset);
}

static inline uint8_t maria_ReadByte(uint16_t address)
{
   if(__builtin_expect(cartridge_type != CARTRIDGE_TYPE_SOUPER, 1))
      return memory_page_base[address >> 12][address];
   return maria_ReadByteSouper(address);
}

static inline void maria_DrawByteNormal(uint8_t data, uint8_t *line, uint8_t *horiz_ptr, uint8_t pal, uint8_t kmode)
{
   uint8_t h = *horiz_ptr;
   if(__builtin_expect(h <= 252, 1))
   {
      if(data == 0)
      {
         if(__builtin_expect(kmode, 0))
         {
            line[h] = 0; line[h + 1] = 0; line[h + 2] = 0; line[h + 3] = 0;
         }
         *horiz_ptr = (uint8_t)(h + 4);
         return;
      }

      uint8_t p0 = data >> 6;
      uint8_t p1 = (data >> 4) & 3;
      uint8_t p2 = (data >> 2) & 3;
      uint8_t p3 = data & 3;

      if(__builtin_expect(!kmode, 1))
      {
         if(p0) line[h]     = pal | p0;
         if(p1) line[h + 1] = pal | p1;
         if(p2) line[h + 2] = pal | p2;
         if(p3) line[h + 3] = pal | p3;
      }
      else
      {
         line[h]     = p0 ? (pal | p0) : 0;
         line[h + 1] = p1 ? (pal | p1) : 0;
         line[h + 2] = p2 ? (pal | p2) : 0;
         line[h + 3] = p3 ? (pal | p3) : 0;
      }
      *horiz_ptr = (uint8_t)(h + 4);
   }
   else
   {
      uint8_t p0 = data >> 6;
      uint8_t p1 = (data >> 4) & 3;
      uint8_t p2 = (data >> 2) & 3;
      uint8_t p3 = data & 3;
      if(p0) line[h] = pal | p0; else if(kmode) line[h] = 0;
      h++;
      if(p1) line[h] = pal | p1; else if(kmode) line[h] = 0;
      h++;
      if(p2) line[h] = pal | p2; else if(kmode) line[h] = 0;
      h++;
      if(p3) line[h] = pal | p3; else if(kmode) line[h] = 0;
      h++;
      *horiz_ptr = h;
   }
}

static inline void maria_DrawByteWide(uint8_t data, uint8_t *line, uint8_t *horiz_ptr, uint8_t pal, uint8_t kmode)
{
   uint8_t h = *horiz_ptr;
   if(data == 0)
   {
      if(__builtin_expect(kmode, 0))
      {
         line[h] = 0;
         line[(uint8_t)(h + 1)] = 0;
      }
      *horiz_ptr = (uint8_t)(h + 2);
      return;
   }

   uint8_t pmask = pal & 16;
   uint8_t c0 = (data & 12) | ((data & 192) >> 6);
   uint8_t c1 = ((data & 48) >> 4) | ((data & 3) << 2);

   if(c0) line[h] = pmask | c0; else if(kmode) line[h] = 0;
   h++;
   if(c1) line[h] = pmask | c1; else if(kmode) line[h] = 0;
   h++;
   *horiz_ptr = h;
}

static void maria_UpdatePaletteCache(uint8_t bg)
{
   if(!maria_pal_valid || memcmp(maria_pal_cache, &memory_ram[BACKGRND], 32) != 0)
   {
      memcpy(maria_pal_cache, &memory_ram[BACKGRND], 32);
      const uint8_t *pal = (const uint8_t *)maria_pal_cache;
      uint16_t bg16 = (uint16_t)(bg | (bg << 8));
      for(int i = 0; i < 32; i++)
      {
         uint8_t c8 = (i & 3) ? pal[i] : bg;
         maria_lut8_cache[i] = c8;
         maria_lut16_cache[i] = (i & 3) ? (uint16_t)(c8 | (c8 << 8)) : bg16;
      }
      maria_pal_valid = true;
   }
}

static void maria_WriteLineRAM(uint8_t* buffer)
{
   uint8_t rmode = memory_ram[CTRL] & 3;
   uint8_t bg = memory_ram[BACKGRND];

   if(maria_surface_stride == 160)
   {
      if(!maria_line_dirty)
      {
         memset(buffer, bg, 160);
         return;
      }

      maria_UpdatePaletteCache(bg);

      if(__builtin_expect(rmode == 0, 1))
      {
         const uint8_t *lut = maria_lut8_cache;
         const uint32_t *line32 = (const uint32_t *)maria_lineRAM;
         uint32_t *dst32 = (uint32_t *)buffer;
         for(int i = 0; i < (MARIA_LINERAM_SIZE / 4); i++)
         {
            uint32_t w = line32[i];
            dst32[i] = (uint32_t)lut[w & 0xFF] |
                       ((uint32_t)lut[(w >> 8) & 0xFF] << 8) |
                       ((uint32_t)lut[(w >> 16) & 0xFF] << 16) |
                       ((uint32_t)lut[w >> 24] << 24);
         }
         return;
      }

      if(rmode == 2 || rmode == 3)
      {
         /* 320-pixel mode detected: request surface upgrade and output 160px fallback for this frame */
         maria_frame_rmode320 = rmode;
         const uint8_t *lut = maria_lut8_cache;
         const uint8_t *line = maria_lineRAM;
         if(rmode == 2)
         {
            for(int i = 0; i < MARIA_LINERAM_SIZE; i++)
            {
               uint8_t cell = line[i];
               buffer[i] = lut[(cell & 16) | ((cell & 8) >> 3) | (cell & 2)];
            }
         }
         else
         {
            for(int i = 0; i < MARIA_LINERAM_SIZE; i++)
               buffer[i] = lut[line[i] & 30];
         }
      }
      return;
   }

   if(!maria_line_dirty)
   {
      memset(buffer, bg, 320);
      return;
   }

   maria_UpdatePaletteCache(bg);

   if(rmode == 0)
   {
      const uint16_t *lut16 = maria_lut16_cache;
      const uint32_t *line32 = (const uint32_t *)maria_lineRAM;
      uint32_t *dst32 = (uint32_t *)buffer;
      for(int i = 0; i < (MARIA_LINERAM_SIZE / 4); i++)
      {
         uint32_t w = line32[i];
         dst32[i * 2 + 0] = (uint32_t)lut16[w & 0xFF] | ((uint32_t)lut16[(w >> 8) & 0xFF] << 16);
         dst32[i * 2 + 1] = (uint32_t)lut16[(w >> 16) & 0xFF] | ((uint32_t)lut16[w >> 24] << 16);
      }
      return;
   }

   if(rmode == 2 || rmode == 3)
      maria_frame_rmode320 = rmode;

   const uint8_t *color_lut = maria_lut8_cache;
   uint32_t line_buf[80];
   uint8_t *dst = (uint8_t *)line_buf;
   const uint8_t *line = maria_lineRAM;
   int pixel = 0;

   if(rmode == 2)
   {
      for(int index = 0; index < MARIA_LINERAM_SIZE; index++)
      {
         uint8_t cell = line[index];
         dst[pixel++] = color_lut[(cell & 16) | ((cell & 8) >> 3) | (cell & 2)];
         dst[pixel++] = color_lut[(cell & 16) | ((cell & 4) >> 2) | ((cell & 1) << 1)];
      }
      memcpy(buffer, line_buf, 320);
   }
   else if(rmode == 3)
   {
      for(int index = 0; index < MARIA_LINERAM_SIZE; index++)
      {
         uint8_t cell = line[index];
         dst[pixel++] = color_lut[cell & 30];
         dst[pixel++] = color_lut[(cell & 28) | ((cell & 1) << 1)];
      }
      memcpy(buffer, line_buf, 320);
   }
}

static __attribute__((noinline)) void maria_StoreLineRAMSouper(bool draw_pixels)
{
   const uint16_t holy_mask = (uint16_t)((maria_h16 ? 4096 : 0) | (maria_h08 ? 2048 : 0));
   uint16_t dp = maria_dp.w;
   uint8_t mode = maria_ReadByteSouper(dp + 1);

   if(!(mode & 0x5f))
   {
      maria_line_dirty = false;
      return;
   }

   uint8_t * const line = maria_lineRAM;
   uint8_t kmode = 0;
   if(draw_pixels)
   {
      memset(line, 0, MARIA_LINERAM_SIZE);
      kmode = maria_ReadByteSouper(CTRL) & 4;
      maria_kmode = kmode;
      maria_line_dirty = true;
   }

   uint8_t wmode = maria_wmode;
   uint32_t cycles = maria_cycles;

   while(mode & 0x5f)
   {
      uint8_t width, indirect = 0, pal, horiz;
      uint16_t pp = (uint16_t)(maria_ReadByteSouper(dp) | (maria_ReadByteSouper(dp + 2) << 8));
      if(mode & 31)
      {
         cycles += 8;
         pal = (mode & 224) >> 3;
         horiz = maria_ReadByteSouper(dp + 3);
         width = ((~mode) & 31) + 1;
         dp += 4;
      }
      else
      {
         uint8_t b3 = maria_ReadByteSouper(dp + 3);
         cycles += 10;
         pal = (b3 & 224) >> 3;
         horiz = maria_ReadByteSouper(dp + 4);
         indirect = mode & 32;
         wmode = mode & 128;
         width = b3 & 31;
         width = (width == 0) ? 32 : (((~width) & 31) + 1);
         dp += 5;
      }

      if(!indirect)
      {
         cycles += width * 3;
         if(draw_pixels)
         {
            pp = (uint16_t)((pp & 0x00FF) | (((uint8_t)((pp >> 8) + maria_offset)) << 8));
            for(int i = 0; i < width; i++)
            {
               uint8_t data = ((pp > 32767) && (pp & holy_mask)) ? 0 : maria_ReadByteSouper(pp);
               if(!wmode) maria_DrawByteNormal(data, line, &horiz, pal, kmode);
               else       maria_DrawByteWide(data, line, &horiz, pal, kmode);
               pp++;
            }
         }
      }
      else
      {
         uint8_t cwidth = maria_ReadByteSouper(CTRL) & 16;
         cycles += width * (cwidth ? 12 : 9);
         if(draw_pixels)
         {
            uint16_t basePP = pp;
            uint16_t char_hi = (uint16_t)((uint8_t)(maria_ReadByteSouper(CHARBASE) + maria_offset)) << 8;
            for(int i = 0; i < width; i++)
            {
               uint16_t caddr = (uint16_t)(char_hi | maria_ReadByteSouper(basePP++));
               uint8_t d0 = ((caddr > 32767) && (caddr & holy_mask)) ? 0 : maria_ReadByteSouper(caddr);
               if(!wmode) maria_DrawByteNormal(d0, line, &horiz, pal, kmode);
               else       maria_DrawByteWide(d0, line, &horiz, pal, kmode);
               if(cwidth)
               {
                  caddr++;
                  uint8_t d1 = ((caddr > 32767) && (caddr & holy_mask)) ? 0 : maria_ReadByteSouper(caddr);
                  if(!wmode) maria_DrawByteNormal(d1, line, &horiz, pal, kmode);
                  else       maria_DrawByteWide(d1, line, &horiz, pal, kmode);
               }
            }
         }
      }
      mode = maria_ReadByteSouper(dp + 1);
   }

   maria_dp.w = dp;
   maria_wmode = wmode;
   maria_cycles = cycles;
}

static void maria_StoreLineRAM(bool draw_pixels)
{
   if(__builtin_expect(cartridge_type == CARTRIDGE_TYPE_SOUPER, 0))
   {
      maria_StoreLineRAMSouper(draw_pixels);
      return;
   }

   const uint8_t * const ram = memory_ram;
   const uint8_t * const * const pages = memory_page_base;
   const uint16_t holy_mask = (uint16_t)((maria_h16 ? 4096 : 0) | (maria_h08 ? 2048 : 0));
   uint16_t dp = maria_dp.w;
   uint16_t dp1 = (uint16_t)(dp + 1);
   uint8_t mode = pages[dp1 >> 12][dp1];

   if(!(mode & 0x5f))
   {
      maria_line_dirty = false;
      return;
   }

   uint8_t * const line = maria_lineRAM;
   uint8_t kmode = 0;
   if(draw_pixels)
   {
      memset(line, 0, MARIA_LINERAM_SIZE);
      kmode = ram[CTRL] & 4;
      maria_kmode = kmode;
      maria_line_dirty = true;
   }

   uint8_t wmode = maria_wmode;
   uint32_t cycles = maria_cycles;

   while(mode & 0x5f)
   {
      uint8_t width;
      uint8_t indirect = 0;
      uint8_t pal;
      uint8_t horiz;
      uint16_t pp;

      const uint8_t *dp_p = pages[dp >> 12];
      if(__builtin_expect((dp & 0x0FFF) <= 0x0FFA, 1))
      {
         pp = (uint16_t)(dp_p[dp] | (dp_p[dp + 2] << 8));
         if(mode & 31)
         {
            cycles += 8;
            pal = (mode & 224) >> 3;
            horiz = dp_p[dp + 3];
            width = ((~mode) & 31) + 1;
            dp += 4;
         }
         else
         {
            uint8_t b3 = dp_p[dp + 3];
            cycles += 10;
            pal = (b3 & 224) >> 3;
            horiz = dp_p[dp + 4];
            indirect = mode & 32;
            wmode = mode & 128;
            width = b3 & 31;
            width = (width == 0) ? 32 : (((~width) & 31) + 1);
            dp += 5;
         }
      }
      else
      {
         uint16_t dp2 = (uint16_t)(dp + 2);
         uint16_t dp3 = (uint16_t)(dp + 3);
         pp = (uint16_t)(dp_p[dp] | (pages[dp2 >> 12][dp2] << 8));
         if(mode & 31)
         {
            cycles += 8;
            pal = (mode & 224) >> 3;
            horiz = pages[dp3 >> 12][dp3];
            width = ((~mode) & 31) + 1;
            dp += 4;
         }
         else
         {
            uint16_t dp4 = (uint16_t)(dp + 4);
            uint8_t b3 = pages[dp3 >> 12][dp3];
            cycles += 10;
            pal = (b3 & 224) >> 3;
            horiz = pages[dp4 >> 12][dp4];
            indirect = mode & 32;
            wmode = mode & 128;
            width = b3 & 31;
            width = (width == 0) ? 32 : (((~width) & 31) + 1);
            dp += 5;
         }
      }

      if(!indirect)
      {
         cycles += width * 3;
         if(draw_pixels)
         {
            pp = (uint16_t)((pp & 0x00FF) | (((uint8_t)((pp >> 8) + maria_offset)) << 8));
            if(__builtin_expect((pp & 0x07FF) <= (uint16_t)(0x0800 - width), 1))
            {
               if((pp > 32767) && (pp & holy_mask))
               {
                  if(kmode)
                  {
                     for(int i = 0; i < width; i++)
                     {
                        if(!wmode) maria_DrawByteNormal(0, line, &horiz, pal, kmode);
                        else       maria_DrawByteWide(0, line, &horiz, pal, kmode);
                     }
                  }
               }
               else
               {
                  const uint8_t *gfx = pages[pp >> 12];
                  if(!wmode)
                  {
                     for(int i = 0; i < width; i++)
                        maria_DrawByteNormal(gfx[pp++], line, &horiz, pal, kmode);
                  }
                  else
                  {
                     for(int i = 0; i < width; i++)
                        maria_DrawByteWide(gfx[pp++], line, &horiz, pal, kmode);
                  }
               }
            }
            else
            {
               for(int i = 0; i < width; i++)
               {
                  uint8_t data = ((pp > 32767) && (pp & holy_mask)) ? 0 : pages[pp >> 12][pp];
                  if(!wmode) maria_DrawByteNormal(data, line, &horiz, pal, kmode);
                  else       maria_DrawByteWide(data, line, &horiz, pal, kmode);
                  pp++;
               }
            }
         }
      }
      else
      {
         uint8_t cwidth = ram[CTRL] & 16;
         cycles += width * (cwidth ? 12 : 9);
         if(draw_pixels)
         {
            uint16_t basePP = pp;
            uint16_t char_hi = (uint16_t)((uint8_t)(ram[CHARBASE] + maria_offset)) << 8;
            bool holy_char = (char_hi > 32767) && ((char_hi & holy_mask) != 0);

            if(holy_char && !kmode)
            {
               /* Entire indirect row is Holy DMA transparent */
            }
            else
            {
               const uint8_t *char_page = pages[char_hi >> 12];
               const uint8_t *base_page = ((basePP & 0x0FFF) <= (uint16_t)(0x1000 - width)) ? pages[basePP >> 12] : NULL;
               for(int i = 0; i < width; i++)
               {
                  uint8_t ch = base_page ? base_page[basePP] : pages[basePP >> 12][basePP];
                  basePP++;
                  uint16_t caddr = (uint16_t)(char_hi | ch);
                  uint8_t d0 = holy_char ? 0 : char_page[caddr];
                  if(!wmode) maria_DrawByteNormal(d0, line, &horiz, pal, kmode);
                  else       maria_DrawByteWide(d0, line, &horiz, pal, kmode);
                  if(cwidth)
                  {
                     caddr++;
                     uint8_t d1;
                     if(__builtin_expect(ch != 0xFF, 1))
                        d1 = holy_char ? 0 : char_page[caddr];
                     else
                        d1 = ((caddr > 32767) && (caddr & holy_mask)) ? 0 : pages[caddr >> 12][caddr];
                     if(!wmode) maria_DrawByteNormal(d1, line, &horiz, pal, kmode);
                     else       maria_DrawByteWide(d1, line, &horiz, pal, kmode);
                  }
               }
            }
         }
      }

      dp1 = (uint16_t)(dp + 1);
      mode = pages[dp1 >> 12][dp1];
   }

   maria_dp.w = dp;
   maria_wmode = wmode;
   maria_cycles = cycles;
}

void maria_Reset(void)
{
   maria_scanline = 1;
   maria_pal_valid = false;
   maria_frame_rmode320 = 0;
   maria_Clear();
}

uint32_t maria_RenderScanline(void)
{
   maria_cycles = 0;
   if((maria_ReadByte(CTRL) & 96) == 64 && maria_scanline >= maria_displayArea.top && maria_scanline <= maria_displayArea.bottom)
   {
      maria_cycles += 31;
      if(maria_scanline == maria_displayArea.top)
      {
         uint8_t dpp0;
         maria_cycles += 7;
         maria_dpp.b.l = maria_ReadByte(DPPL);
         maria_dpp.b.h = maria_ReadByte(DPPH);
         dpp0 = maria_ReadByte(maria_dpp.w);
         maria_h08 = dpp0 & 32;
         maria_h16 = dpp0 & 64;
         maria_offset = dpp0 & 15;
         maria_dp.b.l = maria_ReadByte(maria_dpp.w + 2);
         maria_dp.b.h = maria_ReadByte(maria_dpp.w + 1);

         if(dpp0 & 128)
            sally_ExecuteNMI();
      }
      else if(maria_render_enabled && maria_surface && maria_scanline >= maria_visibleArea.top && maria_scanline <= maria_visibleArea.bottom)
         maria_WriteLineRAM(maria_surface + ((maria_scanline - maria_visibleArea.top) * maria_surface_stride));

      if(maria_scanline != maria_displayArea.bottom)
      {
         bool next_visible = maria_render_enabled &&
                             (maria_scanline + 1 >= maria_visibleArea.top) &&
                             (maria_scanline + 1 <= maria_visibleArea.bottom);
         maria_dp.b.l = maria_ReadByte(maria_dpp.w + 2);
         maria_dp.b.h = maria_ReadByte(maria_dpp.w + 1);
         maria_StoreLineRAM(next_visible);
         maria_offset--;
         if(maria_offset < 0)
         {
            uint8_t dpp0;
            maria_dpp.w += 3;
            dpp0 = maria_ReadByte(maria_dpp.w);
            maria_h08 = dpp0 & 32;
            maria_h16 = dpp0 & 64;
            maria_offset = dpp0 & 15;

            if(dpp0 & 128)
               sally_ExecuteNMI();
         }
      }    
   }
   return maria_cycles;
}

void maria_Clear(void)
{
   if(maria_surface)
      memset(maria_surface, 0, maria_surface_size);
}
