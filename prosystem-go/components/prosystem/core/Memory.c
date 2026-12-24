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
 * Memory.c
 * ----------------------------------------------------------------------------
 */
#include <stdlib.h>
#include <string.h>
#include "Memory.h"
#include "Equates.h"
#include "Sally.h"
#include "Cartridge.h"
#include "Bios.h"
#include "Pokey.h"
#include "Tia.h"
#include "Riot.h"

#ifdef ESP_PLATFORM
#include <rg_system.h>
uint8_t *memory_ram = NULL;
const uint8_t *memory_page_base[16] = {0};
static uint32_t *memory_rom_bits = NULL;
#else
uint8_t memory_ram[MEMORY_SIZE] = {0};
const uint8_t *memory_page_base[16] = {
   memory_ram, memory_ram, memory_ram, memory_ram,
   memory_ram, memory_ram, memory_ram, memory_ram,
   memory_ram, memory_ram, memory_ram, memory_ram,
   memory_ram, memory_ram, memory_ram, memory_ram
};
static uint32_t memory_rom_bits[MEMORY_SIZE / 32] = {0};
#endif
uint8_t *memory_souper_ram = NULL;

static inline bool memory_IsROM(uint16_t address)
{
   return (memory_rom_bits[address >> 5] & (1u << (address & 31))) != 0;
}

static inline void memory_SetROM(uint16_t address)
{
   memory_rom_bits[address >> 5] |= (1u << (address & 31));
}

static inline void memory_ClearROMBit(uint16_t address)
{
   memory_rom_bits[address >> 5] &= ~(1u << (address & 31));
}

extern bool cartridge_IsLoaded(void);
extern void cartridge_Store(void);
extern void cartridge_Write(uint16_t address, uint8_t data);
extern void bios_Store(void);

void memory_Reset(void)
{
#ifdef ESP_PLATFORM
   if (!memory_rom_bits)
      memory_rom_bits = (uint32_t *)rg_alloc((MEMORY_SIZE / 32) * sizeof(uint32_t), MEM_FAST);
#endif
   memset(memory_ram, 0, MEMORY_SIZE);
   memset(memory_rom_bits, 0xFF, (MEMORY_SIZE / 32) * sizeof(uint32_t));
   for(int i = 0; i < 16384 / 32; i++)
      memory_rom_bits[i] = 0;
   for(int i = 0; i < 16; i++)
      memory_page_base[i] = memory_ram;
}

void memory_UpdateSouperPages(void)
{
   if(cartridge_type != CARTRIDGE_TYPE_SOUPER || !memory_souper_ram)
      return;
   memory_page_base[4] = memory_souper_ram + 0x0000 - 0x4000;
   memory_page_base[5] = memory_souper_ram + 0x1000 - 0x5000;
   if(cartridge_souper_mode & CARTRIDGE_SOUPER_MODE_EXS)
   {
      memory_page_base[6] = memory_souper_ram + ((uint32_t)cartridge_souper_ram_page_bank[0] << 12) - 0x6000;
      memory_page_base[7] = memory_souper_ram + ((uint32_t)cartridge_souper_ram_page_bank[1] << 12) - 0x7000;
   }
   else
   {
      memory_page_base[6] = memory_souper_ram + 0x2000 - 0x6000;
      memory_page_base[7] = memory_souper_ram + 0x3000 - 0x7000;
   }
}

uint16_t memory_souper_GetRamAddress(uint16_t address)
{
  uint8_t page = (address - 0x4000) >> 12;
  if((cartridge_souper_mode & CARTRIDGE_SOUPER_MODE_EXS) != 0)
  {
    if(address >= 0x6000 && address < 0x7000)
      page = cartridge_souper_ram_page_bank[0];
    else if(address >= 0x7000 && address < 0x8000)
      page = cartridge_souper_ram_page_bank[1];
  }
  return (address & 0x0fff) | ((uint16_t)page << 12);
}

uint8_t memory_Read(uint16_t address)
{
   if((address & 0xFFFC) == 0x0284)
   {
      memory_ram[INTFLG] &= 0x7f;
      return memory_ram[(address & 1) ? INTFLG : INTIM];
   }
   return memory_page_base[address >> 12][address];
}

void memory_Write(uint16_t address, uint8_t data)
{
   if(!memory_IsROM(address))
   {
      if(address >= 0x02A0)
      {
         if(__builtin_expect(cartridge_type == CARTRIDGE_TYPE_SOUPER && address >= 0x4000 && address < 0x8000, 0))
         {
            memory_souper_ram[memory_souper_GetRamAddress(address)] = data;
            return;
         }
         /* Route writes to POKEY mapped below $4000 ($0440, $0450, $0800).
          * Writes to POKEY at $4000 are handled in cartridge_Write (ROM space). */
         if(__builtin_expect(cartridge_pokey_address && cartridge_pokey_address < 0x4000 &&
            address >= cartridge_pokey_address &&
            address < (uint16_t)(cartridge_pokey_address + 10), 0))
         {
            pokey_SetRegister((uint16_t)(POKEY_AUDF1 + (address - cartridge_pokey_address)), data);
            return;
         }
         memory_ram[address] = data;
         if(address >= 8256 && address <= 8702)
         {
            if(address <= 8447 || address >= 8512)
               memory_ram[address - 8192] = data;
         }
         return;
      }

      switch(address)
      {
         case WSYNC:
            if(!(cartridge_flags & 128))
               memory_ram[WSYNC] = true;
            break;
         case INPTCTRL:
            if(data == 22 && cartridge_IsLoaded()) 
               cartridge_Store(); 
            else if(data == 2 && bios_enabled)
               bios_Store();
            break;
         case INPT0:
         case INPT1:
         case INPT2:
         case INPT3:
         case INPT4:
         case INPT5:
            break;
         case AUDC0:
            tia_SetRegister(AUDC0, data);
            break;
         case AUDC1:
            tia_SetRegister(AUDC1, data);
            break;
         case AUDF0:
            tia_SetRegister(AUDF0, data);
            break;
         case AUDF1:
            tia_SetRegister(AUDF1, data);
            break;
         case AUDV0:
            tia_SetRegister(AUDV0, data);
            break;
         case AUDV1:
            tia_SetRegister(AUDV1, data);
            break;
         case SWCHA:	/*gdement:  Writing here actually writes to DRA inside the RIOT chip.
                       This value only indirectly affects output of SWCHA.  Ditto for SWCHB.*/
            riot_SetDRA(data);
            break;
         case SWCHB:
            riot_SetDRB(data);
            break;
         case TIM1T:
         case TIM1T | 0x8:
         case TIM8T:
         case TIM8T | 0x8:
         case TIM64T:
         case TIM64T | 0x8:
         case T1024T:
         case T1024T | 0x8:
            riot_SetTimer((uint8_t)address, data);
            break;
         default:
            if(cartridge_type == CARTRIDGE_TYPE_SOUPER && address >= 0x4000 && address < 0x8000)
            {
               memory_souper_ram[memory_souper_GetRamAddress(address)] = data;
               break;
            }
            memory_ram[address] = data;
            if(address >= 8256 && address <= 8447)
               memory_ram[address - 8192] = data;
            else if(address >= 8512 && address <= 8702)
               memory_ram[address - 8192] = data;
            else if(address >= 64 && address <= 255)
               memory_ram[address + 8192] = data;
            else if(address >= 320 && address <= 511)
               memory_ram[address + 8192] = data;
            break;
            /*TODO: gdement:  test here for debug port.  Don't put it in the switch because that will change behavior.*/
      }
   }
   else
      cartridge_Write(address, data);
}

void memory_WriteROM(uint16_t address, uint16_t size, const uint8_t* data)
{
   if((address + size) <= MEMORY_SIZE && data != NULL)
   {
      if(size > 0)
      {
         uint32_t first_page = address >> 12;
         uint32_t last_page  = (address + size - 1) >> 12;
         for(uint32_t p = first_page; p <= last_page; p++)
            memory_page_base[p] = memory_ram;
      }
      memcpy(&memory_ram[address], data, size);
      if((address & 31) == 0 && (size & 31) == 0)
      {
         memset(&memory_rom_bits[address >> 5], 0xFF, size >> 3);
      }
      else
      {
         for(uint32_t index = 0; index < size; index++)
            memory_SetROM((uint16_t)(address + index));
      }
   }
}

void memory_MapROM(uint16_t address, uint16_t size, const uint8_t* data)
{
   if((address + size) <= MEMORY_SIZE && data != NULL)
   {
      if((address & 0x0FFF) == 0 && (size & 0x0FFF) == 0 && size > 0)
      {
         uint32_t first_page = address >> 12;
         uint32_t num_pages  = size >> 12;
         const uint8_t *base = data - address;
         for(uint32_t i = 0; i < num_pages; i++)
            memory_page_base[first_page + i] = base;
         if(!memory_IsROM(address))
            memset(&memory_rom_bits[address >> 5], 0xFF, size >> 3);
      }
      else
      {
         memory_WriteROM(address, size, data);
      }
   }
}

void memory_ClearROM(uint16_t address, uint16_t size)
{
   if((address + size) <= MEMORY_SIZE)
   {
      if(size > 0)
      {
         uint32_t first_page = address >> 12;
         uint32_t last_page  = (address + size - 1) >> 12;
         for(uint32_t p = first_page; p <= last_page; p++)
            memory_page_base[p] = memory_ram;
      }
      memset(&memory_ram[address], 0, size);
      if((address & 31) == 0 && (size & 31) == 0)
      {
         memset(&memory_rom_bits[address >> 5], 0, size >> 3);
      }
      else
      {
         for(uint32_t index = 0; index < size; index++)
            memory_ClearROMBit((uint16_t)(address + index));
      }
   }
}
