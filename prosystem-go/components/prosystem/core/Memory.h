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
 * Memory.h
 * ----------------------------------------------------------------------------
 */
#ifndef MEMORY_H
#define MEMORY_H

#define MEMORY_SIZE 65536
#define MEMORY_SOUPER_EXRAM_SIZE 32768

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern void memory_Reset(void);
extern uint8_t memory_Read(uint16_t address);
extern void memory_Write(uint16_t address, uint8_t data);
extern void memory_WriteROM(uint16_t address, uint16_t size, const uint8_t* data);
extern void memory_MapROM(uint16_t address, uint16_t size, const uint8_t* data);
extern void memory_ClearROM(uint16_t address, uint16_t size);
extern void memory_UpdateSouperPages(void);
extern uint16_t memory_souper_GetRamAddress(uint16_t address);
#ifdef ESP_PLATFORM
extern uint8_t *memory_ram;
#else
extern uint8_t memory_ram[MEMORY_SIZE];
#endif
extern const uint8_t *memory_page_base[16];
extern uint8_t *memory_souper_ram;

#ifdef __cplusplus
}
#endif

#endif
