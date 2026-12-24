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
 * Cartridge.c
 * ----------------------------------------------------------------------------
 */
#include "Cartridge.h"
#include "Equates.h"
#include "Memory.h"
#include "Hash.h"
#include "Pokey.h"
#include "BupChip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CARTRIDGE_SOURCE "Cartridge.cpp"

char cartridge_digest[33];
uint8_t cartridge_type;
uint8_t cartridge_region;
uint16_t cartridge_pokey_address;
uint8_t cartridge_controller[2];
uint8_t cartridge_bank;
uint32_t cartridge_flags;
bool cartridge_bupchip;

/* SOUPER-specific stuff, used for "Rikki & Vikki" */
uint8_t cartridge_souper_chr_bank[2];
uint8_t cartridge_souper_mode;
uint8_t cartridge_souper_ram_page_bank[2];

uint8_t* cartridge_buffer      = NULL;
static uint32_t cartridge_size = 0;

#define BANK_CACHE_MAX_SLOTS 4
typedef struct {
   uint8_t *data;
   uint32_t offset;
   uint32_t last_used;
} bank_cache_slot_t;

static bank_cache_slot_t bank_cache[BANK_CACHE_MAX_SLOTS];
static int bank_cache_extra_count = 0;
static uint32_t bank_cache_tick   = 0;

void cartridge_InvalidateBankCache(void)
{
   for(int i = 0; i < BANK_CACHE_MAX_SLOTS; i++)
   {
      bank_cache[i].offset = 0xFFFFFFFFu;
      bank_cache[i].last_used = 0;
   }
   bank_cache_tick = 0;
}

void cartridge_SetBankCache(uint8_t **slots, int count)
{
   if(count > BANK_CACHE_MAX_SLOTS - 1)
      count = BANK_CACHE_MAX_SLOTS - 1;
   bank_cache_extra_count = count;
   for(int i = 0; i < count; i++)
      bank_cache[i + 1].data = slots[i];
   cartridge_InvalidateBankCache();
}

char* cartridge_GetNextNonemptyLine(const char **stream, size_t* size)
{
   while(*size != 0)
   {
      char *line_buffer;
      const char *end;
      const char* line = *stream;
      while(*size > 0 && **stream != '\r' && **stream != '\n')
      {
         (*stream)++;
         (*size)--;
      }

      /* Skip CR/LF. */
      end = *stream;
      while(*size > 0 && (**stream == '\r' || **stream == '\n'))
      {
         (*stream)++;
         (*size)--;
      }

      if(line == end || line[0] == '\n' || line[0] == '\r')
         continue;

      line_buffer = (char*)malloc(end - line + 1);
      memcpy(line_buffer, line, end - line);
      line_buffer[end - line] = '\0';
      return line_buffer;
   }

   return NULL;
}

bool cartridge_ReadFile(uint8_t** outData, size_t* outSize, const char* subpath, const char* relativeTo)
{
   FILE *file;
   long len       = 0;
   size_t pathLen = strlen(subpath) + strlen(relativeTo) + 1;
   char* path     = (char*)malloc(pathLen + 1);
#ifdef _WIN32
   char pathSeparator = '\\';
#else
   char pathSeparator = '/';
#endif
   if (!path)
      return false;
   sprintf(path, "%s%c%s", relativeTo, pathSeparator, subpath);

   file = fopen(path, "rb");
   free(path);
   if (!file)
      return false;

   if (fseek(file, 0, SEEK_END) != 0 || (len = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET) != 0)
   {
      fclose(file);
      return false;
   }

   *outData = (uint8_t*)malloc((size_t)len);
   if (!*outData || fread(*outData, 1, (size_t)len, file) != (size_t)len)
   {
      free(*outData);
      *outData = NULL;
      fclose(file);
      return false;
   }

   fclose(file);
   *outSize = (size_t)len;
   return true;
}

static bool cartridge_HasHeader(const uint8_t* header)
{
   unsigned index;
   const char HEADER_ID[ ] = {"ATARI7800"};

   for (index = 0; index < 9; index++)
   {
      if(HEADER_ID[index] != header[index + 1])
         return false;
   }
   return true;
}

/* ----------------------------------------------------------------------------
 * Header for CC2 hack
 * ----------------------------------------------------------------------------
 */
static bool cartridge_CC2(const uint8_t* header)
{
   unsigned index;
   const char HEADER_ID[ ] = {">>"};

   for (index = 0; index < 2; index++)
   {
      if(HEADER_ID[index] != header[index+1])
         return false;
   }
   return true;
}

static uint32_t cartridge_GetBankOffset(uint8_t bank)
{
   if (
         (
          cartridge_type == CARTRIDGE_TYPE_SUPERCART || 
          cartridge_type == CARTRIDGE_TYPE_SUPERCART_ROM || 
          cartridge_type == CARTRIDGE_TYPE_SUPERCART_RAM) && cartridge_size <= 65536
      )
   {
      /* for some of these carts, there are only 4 banks. in this case we ignore bit 3
       * previously, games of this type had to be doubled. The first 4 banks needed to be duplicated at the end of the ROM */
      return (bank & 3) * 16384;
   }

   return bank * 16384;
}

static void cartridge_WriteBank(uint16_t address, uint8_t bank)
{
   uint32_t offset = cartridge_GetBankOffset(bank);

   if(offset < cartridge_size)
   {
      int total_slots = 1 + bank_cache_extra_count;
      bank_cache[0].data = &memory_ram[address];

      for(int i = 0; i < total_slots; i++)
      {
         if(bank_cache[i].offset == offset)
         {
            bank_cache[i].last_used = ++bank_cache_tick;
            memory_MapROM(address, 16384, bank_cache[i].data);
            cartridge_bank = bank;
            return;
         }
      }

      int victim = 0;
      uint32_t oldest = bank_cache[0].last_used;
      for(int i = 1; i < total_slots; i++)
      {
         if(bank_cache[i].last_used < oldest)
         {
            oldest = bank_cache[i].last_used;
            victim = i;
         }
      }

      memcpy(bank_cache[victim].data, cartridge_buffer + offset, 16384);
      bank_cache[victim].offset = offset;
      bank_cache[victim].last_used = ++bank_cache_tick;
      memory_MapROM(address, 16384, bank_cache[victim].data);
      cartridge_bank = bank;
   }
}

static void cartridge_souper_StoreChrBank(uint8_t page, uint8_t bank)
{
  if (page < 2)
    cartridge_souper_chr_bank[page] = bank;
}

static void cartridge_souper_SetMode(uint8_t data)
{
  cartridge_souper_mode = data;
  memory_UpdateSouperPages();
}

static void cartridge_souper_SetRamPageBank(uint8_t which, uint8_t data)
{
  if (which < 2)
  {
    cartridge_souper_ram_page_bank[which] = data & 7;
    memory_UpdateSouperPages();
  }
}

static void cartridge_ReadHeader(const uint8_t* header)
{
   cartridge_size  = header[49] << 24;
   cartridge_size |= header[50] << 16;
   cartridge_size |= header[51] << 8;
   cartridge_size |= header[52];

   if(header[53] & 0x01)
      cartridge_type = CARTRIDGE_TYPE_ABSOLUTE;
   else if(header[53] & 0x02)
      cartridge_type = CARTRIDGE_TYPE_ACTIVISION;
   else if(header[53] & 0x10)
      cartridge_type = CARTRIDGE_TYPE_SOUPER;
   else
   {
      /* Bit-priority parse of the A78 cart-type bitmask (byte 54).
       * Highest-priority bit wins. Backwards-compatible with the previous
       * value-equality form (each former bucket's dominant bit picks the same
       * branch) and additionally handles real-world carts where bit 4
       * (Bank 6 @ $4000) co-occurs with bit 1 (SuperGame), e.g. value 0x12
       * used by Pac-Man Collection 40th Anniversary Edition, as well as carts
       * with non-mapper flags (e.g. POKEY/YM2151) set in header[53]. */
      uint8_t b = header[54];
      if(cartridge_size > 131072)
         cartridge_type = CARTRIDGE_TYPE_SUPERCART_LARGE;
      else if(b & 0x10)             /* bit 4: bank 6 fixed at $4000 */
         cartridge_type = CARTRIDGE_TYPE_SUPERCART_ROM;
      else if(b & 0x08)             /* bit 3: ROM at $4000 */
         cartridge_type = CARTRIDGE_TYPE_SUPERCART_ROM;
      else if(b & 0x04)             /* bit 2: RAM at $4000 */
         cartridge_type = CARTRIDGE_TYPE_SUPERCART_RAM;
      else if(b & 0x02)             /* bit 1: SuperGame bankswitched */
         cartridge_type = CARTRIDGE_TYPE_SUPERCART;
      else
         cartridge_type = CARTRIDGE_TYPE_NORMAL;
   }

   /* Detect POKEY address from A78 header bitmask.
    * header[53] = high byte (bits 8-15), header[54] = low byte (bits 0-7).
    * Priority: $800 > $440 > $450 > $4000 (highest-numbered bits checked first). */
   if(header[53] & 0x80)       /* bit 15 = POKEY at $0800 */
      cartridge_pokey_address = 0x0800;
   else if(header[53] & 0x04)  /* bit 10 = POKEY at $0440 */
      cartridge_pokey_address = 0x0440;
   else if(header[54] & 0x40)  /* bit  6 = POKEY at $0450 */
      cartridge_pokey_address = 0x0450;
   else if(header[54] & 0x01)  /* bit  0 = POKEY at $4000 */
      cartridge_pokey_address = 0x4000;
   else
      cartridge_pokey_address = 0;
   cartridge_controller[0] = header[55];
   cartridge_controller[1] = header[56];
   cartridge_region        = header[57] & 1;
   cartridge_flags         = 0;
   cartridge_bupchip       = false;
}

uint8_t cartridge_LoadROM(uint32_t address)
{
   if(address >= cartridge_size)
      return 0;
   return cartridge_buffer[address];
}

bool cartridge_LoadFromCDF(const char* data, size_t size,
		const char *workingDir)
{
   static const char *cartridgeTypes[ ] = {
      "EMPTY",
      "SUPER",
      NULL,
      NULL,
      NULL,
      "ABSOLUTE",
      "ACTIVISION",
      "SOUPER",
   };
   int i;
   char* line;
   size_t cart_size;
   if((line = cartridge_GetNextNonemptyLine(&data, &size)) == NULL)
      return false;
   if (strcmp(line, "ProSystem") != 0)
      return false;
   free(line);

   if((line = cartridge_GetNextNonemptyLine(&data, &size)) == NULL)
      return false;
   for(i = 0; i < sizeof(cartridgeTypes) / sizeof(cartridgeTypes[0]); i++)
   {
      if(cartridgeTypes[i] != NULL && strcmp(line, cartridgeTypes[i]) == 0)
      {
         cartridge_type = i;
         break;
      }
   }
   free(line);

   if((line = cartridge_GetNextNonemptyLine(&data, &size)) == NULL)
      return false;
   /* Just ignore the cartridge title in `libretro`. */
   free(line);

   /* Read binary file. */
   if((line = cartridge_GetNextNonemptyLine(&data, &size)) == NULL)
      return false;
   if(!cartridge_ReadFile(&cartridge_buffer, &cart_size, line, workingDir))
      return false;
   free(line);

   cartridge_size = (uint32_t)cart_size;
   hash_Compute(cartridge_digest, cartridge_buffer, cart_size);

   cartridge_bupchip = false;
   if((line = cartridge_GetNextNonemptyLine(&data, &size)))
   {
      cartridge_bupchip = strcmp(line, "CORETONE") == 0;
      free(line);
   }

   if(cartridge_bupchip)
   {
      if(!bupchip_InitFromCDF(&data, &size, workingDir))
      {
         free(cartridge_buffer);
         return false;
      }
   }

   return true;
}

bool cartridge_Load(bool persistent_data, const uint8_t* data, uint32_t size)
{
   int index;
   uint32_t offset     = 0;
   uint8_t header[128] = {0};

   /* Cartridge data is invalid. */
   if(size <= 128)
      return false;

   for(index = 0; index < 128; index++)
      header[index] = data[index];

   /* Prosystem doesn't support CC2 hacks. */
   if (cartridge_CC2(header))
      return false;

   if(cartridge_HasHeader(header))
   {
      cartridge_ReadHeader(header);
      size   -= 128;
      offset  = 128;
   }

   cartridge_size      = size;
   if (persistent_data)
      cartridge_buffer = (uint8_t*)data + offset;
   else
   {
      cartridge_buffer = (uint8_t*)malloc(cartridge_size * sizeof(uint8_t));

      for(index = 0; index < cartridge_size; index++)
         cartridge_buffer[index] = data[index + offset];
   }

   hash_Compute(cartridge_digest, cartridge_buffer, cartridge_size);

   return true;
}

void cartridge_Store(void)
{
   cartridge_InvalidateBankCache();
   switch(cartridge_type)
   {
      case CARTRIDGE_TYPE_NORMAL:
         memory_WriteROM(65536 - cartridge_size, cartridge_size, cartridge_buffer);
         break;
      case CARTRIDGE_TYPE_SUPERCART:
         if(cartridge_GetBankOffset(7) < cartridge_size)
            memory_WriteROM(49152, 16384, cartridge_buffer + cartridge_GetBankOffset(7));
         break;
      case CARTRIDGE_TYPE_SUPERCART_LARGE:
         if(cartridge_GetBankOffset(8) < cartridge_size)
         {
            memory_WriteROM(49152, 16384, cartridge_buffer + cartridge_GetBankOffset(8));
            memory_WriteROM(16384, 16384, cartridge_buffer + cartridge_GetBankOffset(0));
         }
         break;
      case CARTRIDGE_TYPE_SUPERCART_RAM:
         if(cartridge_GetBankOffset(7) < cartridge_size)
         {
            memory_WriteROM(49152, 16384, cartridge_buffer + cartridge_GetBankOffset(7));
            memory_ClearROM(16384, 16384);
         }
         break;
      case CARTRIDGE_TYPE_SUPERCART_ROM:
         if(cartridge_GetBankOffset(7) < cartridge_size && 
               cartridge_GetBankOffset(6) < cartridge_size)
         {
            memory_WriteROM(49152, 16384, cartridge_buffer + cartridge_GetBankOffset(7));
            memory_WriteROM(16384, 16384, cartridge_buffer + cartridge_GetBankOffset(6));
         }
         break;
      case CARTRIDGE_TYPE_ABSOLUTE:
         memory_WriteROM(16384, 16384, cartridge_buffer);
         memory_WriteROM(32768, 32768, cartridge_buffer + cartridge_GetBankOffset(2));
         break;
      case CARTRIDGE_TYPE_ACTIVISION:
         if(122880 < cartridge_size)
         {
            memory_WriteROM(40960, 16384, cartridge_buffer);
            memory_WriteROM(16384, 8192, cartridge_buffer + 106496);
            memory_WriteROM(24576, 8192, cartridge_buffer + 98304);
            memory_WriteROM(32768, 8192, cartridge_buffer + 122880);
            memory_WriteROM(57344, 8192, cartridge_buffer + 114688);
         }
         break;
      case CARTRIDGE_TYPE_SOUPER:
         memory_WriteROM(0xc000, 0x4000, cartridge_buffer + cartridge_GetBankOffset(31));
         memory_WriteROM(0x8000, 0x4000, cartridge_buffer + cartridge_GetBankOffset(0));
         memory_ClearROM(0x4000, 0x4000);
         memory_UpdateSouperPages();
         break;
   }
}

void cartridge_Write(uint16_t address, uint8_t data)
{
   switch(cartridge_type)
   {
      case CARTRIDGE_TYPE_SUPERCART:
      case CARTRIDGE_TYPE_SUPERCART_RAM:
      case CARTRIDGE_TYPE_SUPERCART_ROM:
         if(address >= 32768 && address < 49152 && data < 9)
            cartridge_StoreBank(data);
         break;
      case CARTRIDGE_TYPE_SUPERCART_LARGE:
         if(address >= 32768 && address < 49152 && data < 9)
            cartridge_StoreBank(data + 1);
         break;
      case CARTRIDGE_TYPE_ABSOLUTE:
         if(address == 32768 && (data == 1 || data == 2))
            cartridge_StoreBank(data - 1);
         break;
      case CARTRIDGE_TYPE_ACTIVISION:
         if(address >= 65408)
            cartridge_StoreBank(address & 7);
         break;
    case CARTRIDGE_TYPE_SOUPER:
         if(address >= 0x4000 && address < 0x8000) {
            memory_souper_ram[memory_souper_GetRamAddress(address)] = data;
            break;
         }

         switch(address)
         {
            case CARTRIDGE_SOUPER_BANK_SEL:
               cartridge_StoreBank(data & 31);
               break;
            case CARTRIDGE_SOUPER_CHR_A_SEL:
               cartridge_souper_StoreChrBank(0, data);
               break;
            case CARTRIDGE_SOUPER_CHR_B_SEL:
               cartridge_souper_StoreChrBank(1, data);
               break;
            case CARTRIDGE_SOUPER_MODE_SEL:
               cartridge_souper_SetMode(data);
               break;
            case CARTRIDGE_SOUPER_EXRAM_V_SEL:
               cartridge_souper_SetRamPageBank(0, data);
               break;
            case CARTRIDGE_SOUPER_EXRAM_D_SEL:
               cartridge_souper_SetRamPageBank(1, data);
               break;
            case CARTRIDGE_SOUPER_AUDIO_CMD:
               bupchip_ProcessAudioCommand(data);
               break;
         }
         break;
   }

   /* Route writes to POKEY at $4000 (cartridge ROM space).
    * Non-$4000 POKEY addresses live in RAM space and are intercepted in memory_Write. */
   if(cartridge_pokey_address == 0x4000 &&
      address >= 0x4000 && address < 0x400a)
   {
      pokey_SetRegister((uint16_t)(POKEY_AUDF1 + (address - 0x4000)), data);
   }
}

void cartridge_StoreBank(uint8_t bank)
{
   switch(cartridge_type)
   {
      case CARTRIDGE_TYPE_SUPERCART:
         cartridge_WriteBank(32768, bank);
         break;
      case CARTRIDGE_TYPE_SUPERCART_RAM:
         cartridge_WriteBank(32768, bank);
         break;
      case CARTRIDGE_TYPE_SUPERCART_ROM:
         cartridge_WriteBank(32768, bank);
         break;
      case CARTRIDGE_TYPE_SUPERCART_LARGE:
         cartridge_WriteBank(32768, bank);        
         break;
      case CARTRIDGE_TYPE_ABSOLUTE:
         cartridge_WriteBank(16384, bank);
         break;
      case CARTRIDGE_TYPE_ACTIVISION:
         cartridge_WriteBank(40960, bank);
         break;
      case CARTRIDGE_TYPE_SOUPER:
         cartridge_WriteBank(32768, bank);
         break;
   }  
}

bool cartridge_IsLoaded(void)
{
  return (cartridge_buffer != NULL)? true: false;
}

void cartridge_Release(bool persistent_data)
{
   if (!persistent_data)
   {
      if (cartridge_buffer)
         free(cartridge_buffer);
   }
   cartridge_buffer = NULL;
   cartridge_size   = 0;
}
