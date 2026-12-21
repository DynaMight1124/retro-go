/*
Gwenesis : Genesis & megadrive Emulator.

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.
This program is distributed in the hope that it will be useful, but WITHOUT
ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
You should have received a copy of the GNU General Public License along with
this program. If not, see <http://www.gnu.org/licenses/>.

__author__ = "Sylver Bruneau"
__contact__ = "https://github.com/sylverb"
__license__ = "GPLv3"

I2C serial EEPROM (24Cxx) support, ported from Genesis Plus GX
(core/cart_hw/eeprom_i2c.c).
*/

#ifndef _GWENESIS_EEPROM_H_
#define _GWENESIS_EEPROM_H_

#pragma once

#include <stdint.h>
#include <stddef.h>

/* 1 = a serial I2C EEPROM chip was detected for the loaded cartridge. */
extern int gwenesis_eeprom_enabled;

/*
 * Detect whether the loaded cartridge uses a serial I2C EEPROM (or J-CART)
 * and configure the EEPROM type / board mapper.
 * Returns 1 if an EEPROM chip was detected, 0 otherwise.
 */
int gwenesis_eeprom_detect(const char *product, uint16_t checksum,
                           uint32_t rom_first_long,
                           int sram_detected,
                           uint32_t sram_start, uint32_t sram_end,
                           uint8_t header_type);

/* Bind the backing storage buffer (reusing SRAM_DATA for .sram persistence). */
void gwenesis_eeprom_set_storage(unsigned char *buffer, unsigned int mask);

/* 1 = any EEPROM or J-CART board mapper is active. */
int gwenesis_eeprom_mapper_active(void);

/* Lowest cartridge address intercepted for reads (for gwenesis_rom_fast_limit). */
unsigned int gwenesis_eeprom_min_read_addr(void);

/* Persisted EEPROM size in bytes (0 if no EEPROM chip). */
uint32_t gwenesis_eeprom_size(void);

/* Returns 1 if address is handled by the active EEPROM/J-CART mapper for read/write. */
int gwenesis_eeprom_handles_read(unsigned int address);
int gwenesis_eeprom_handles_write(unsigned int address);

unsigned int gwenesis_eeprom_read8(unsigned int address);
unsigned int gwenesis_eeprom_read16(unsigned int address);
void gwenesis_eeprom_write8(unsigned int address, unsigned int data);
void gwenesis_eeprom_write16(unsigned int address, unsigned int data);

#endif /* _GWENESIS_EEPROM_H_ */
