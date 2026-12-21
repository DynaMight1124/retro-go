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

__author__ = "bzhxx"
__contact__ = "https://github.com/bzhxx"
__license__ = "GPLv3"

*/
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <ctype.h>
#ifdef RETRO_GO
#include <rg_system.h>
#endif

#include "m68k.h"

#include "ym2612.h"
#include "z80inst.h"
#include "gwenesis_bus.h"
#include "gwenesis_eeprom.h"
#include "gwenesis_io.h"
#include "gwenesis_vdp.h"
#include "gwenesis_sn76489.h"
#include "gwenesis_savestate.h"

#if GNW_TARGET_MARIO !=0 || GNW_TARGET_ZELDA!=0
  #pragma GCC optimize("Ofast")
#endif

#define BUS_DISABLE_LOGGING 1

#if !BUS_DISABLE_LOGGING
#include <stdarg.h>
void bus_log(const char *subs, const char *fmt, ...) {
  extern int frame_counter;
  extern int scan_line;

  va_list va;

  printf("%06d:%03d :[%s] vc:%04x hc:%04x hv:%04x ", frame_counter, scan_line, subs,gwenesis_vdp_vcounter(),gwenesis_vdp_hcounter(),gwenesis_vdp_hvcounter());

  va_start(va, fmt);
  vfprintf(stdout, fmt, va);
  va_end(va);
  printf("\n");
}
#else
	#define bus_log(...)  do {} while(0)
#endif

// Setup M68k memories ROM & RAM
#if GNW_TARGET_MARIO != 0 | GNW_TARGET_ZELDA != 0

#include "rom_manager.h"
unsigned char *M68K_RAM=(void *)(uint32_t)(0); // 68K RAM 
#else

unsigned char *ROM_DATA; // 68K Main Program (uncompressed)
unsigned char M68K_RAM[MAX_RAM_SIZE];    // 68K RAM
#endif


// Setup Z80 Memory
unsigned char ZRAM[MAX_Z80_RAM_SIZE]; // Z80 RAM
unsigned char TMSS[0x4];
extern unsigned short gwenesis_vdp_status;

// TMSS
int tmss_state = 0;
int tmss_count = 0;

// Cartridge battery-backed SRAM & S&K standalone lock-on slot
unsigned int gwenesis_rom_fast_limit = 0x800000;
int gwenesis_region_override = GWENESIS_REGION_AUTO;
unsigned int gwenesis_rom_length = 0;
int gwenesis_ssf2_enabled = 0;
unsigned char gwenesis_ssf2_banks[8] = {0, 1, 2, 3, 4, 5, 6, 7};
static int gwenesis_sk_alone = 0;
static unsigned char *SRAM_DATA = NULL;
static unsigned int sram_alloc_size = 0;
static unsigned int sram_start = 0;
static unsigned int sram_end = 0;
static unsigned int sram_size = 0;
static unsigned int sram_mask = 0;
static int sram_enabled = 0;
static int sram_active = 0;
static int sram_readonly = 0;
static int sram_odd_only = 0;
static int sram_even_only = 0;
static int sram_dirty = 0;

static inline unsigned int gwenesis_rom_fast_limit_compute(void)
{
  unsigned int limit = 0x800000;
  if (gwenesis_ssf2_enabled && limit > 0x80000)
    limit = 0x80000;
  if (gwenesis_sk_alone && limit > 0x200000)
    limit = 0x200000;
  if (sram_active && limit > sram_start)
    limit = sram_start;
  if (gwenesis_eeprom_mapper_active())
  {
    unsigned int eeprom_min = gwenesis_eeprom_min_read_addr();
    if (limit > eeprom_min)
      limit = eeprom_min;
  }
  return limit;
}

unsigned char *gwenesis_sram_get_data(size_t *size)
{
  if (!sram_enabled || !SRAM_DATA || sram_size == 0)
    return NULL;
  if (size)
    *size = sram_size;
  return SRAM_DATA;
}

int gwenesis_sram_is_dirty(void)
{
  return sram_dirty;
}

void gwenesis_sram_clear_dirty(void)
{
  sram_dirty = 0;
}

void gwenesis_sram_mark_dirty(void)
{
  sram_dirty = 1;
}

static void gwenesis_sram_init(size_t rom_size)
{
  gwenesis_rom_length = (unsigned int)rom_size;
  gwenesis_ssf2_enabled = 0;
  for (int i = 0; i < 8; i++)
    gwenesis_ssf2_banks[i] = (unsigned char)i;

  gwenesis_rom_fast_limit = 0x800000;
  gwenesis_sk_alone = 0;
  sram_enabled = 0;
  sram_active = 0;
  sram_readonly = 0;
  sram_odd_only = 0;
  sram_even_only = 0;
  sram_dirty = 0;
  sram_size = 0;
  sram_mask = 0;

  if (rom_size < 0x200)
    return;

  if (rom_size > 0x400000)
  {
    gwenesis_ssf2_enabled = 1;
    printf("SSF2 mapper enabled (ROM size: %u KB)\n", (unsigned)(rom_size / 1024));
  }

  /* Sonic & Knuckles standalone (2 MB): leave $200000-$3FFFFF lock-on slot empty */
  if (rom_size <= 0x200000)
  {
    char title[49];
    for (int i = 0; i < 48; i++)
      title[i] = (char)FETCH8ROM(0x150 + i);
    title[48] = '\0';
    if (strstr(title, "SONIC & KNUCKLES") != NULL)
    {
      gwenesis_sk_alone = 1;
      gwenesis_rom_fast_limit = gwenesis_rom_fast_limit_compute();
      return;
    }
  }

  int hdr_sram_detected = 0;
  unsigned char hdr_sram_type = 0;
  unsigned int hdr_sram_start = 0;
  unsigned int hdr_sram_end = 0;

  if (FETCH8ROM(0x1B0) == 'R' && FETCH8ROM(0x1B1) == 'A')
  {
    hdr_sram_detected = 1;
    hdr_sram_type = FETCH8ROM(0x1B2);
    hdr_sram_start = ((unsigned int)FETCH8ROM(0x1B4) << 24) |
                     ((unsigned int)FETCH8ROM(0x1B5) << 16) |
                     ((unsigned int)FETCH8ROM(0x1B6) << 8)  |
                     ((unsigned int)FETCH8ROM(0x1B7));
    hdr_sram_end   = ((unsigned int)FETCH8ROM(0x1B8) << 24) |
                     ((unsigned int)FETCH8ROM(0x1B9) << 16) |
                     ((unsigned int)FETCH8ROM(0x1BA) << 8)  |
                     ((unsigned int)FETCH8ROM(0x1BB));

    /* Standard SRAM (skip EEPROM headers where start == end or type == 0xE8) */
    if ((hdr_sram_type & 0xA0) == 0xA0 && hdr_sram_type != 0xE8 &&
        hdr_sram_end > hdr_sram_start && hdr_sram_start < 0x800000)
    {
      unsigned int start = hdr_sram_start & ~1u;
      unsigned int end = hdr_sram_end | 1u;
      unsigned int span = (end - start) + 1;
      sram_odd_only = ((hdr_sram_type & 0x18) == 0x18);
      sram_even_only = ((hdr_sram_type & 0x18) == 0x10);
      unsigned int bytes = (sram_odd_only || sram_even_only) ? (span >> 1) : span;
      if (bytes > 0x10000)
        bytes = 0x10000;
      unsigned int pow2 = 0x400; /* minimum 1 KB */
      while (pow2 < bytes && pow2 < 0x10000)
        pow2 <<= 1;

      sram_start = start;
      sram_end = end;
      sram_size = pow2;
      sram_mask = pow2 - 1;
      if (!SRAM_DATA || sram_alloc_size < sram_size)
      {
#ifdef RETRO_GO
        SRAM_DATA = rg_alloc(sram_size, MEM_SLOW);
#else
        SRAM_DATA = calloc(1, sram_size);
#endif
        sram_alloc_size = SRAM_DATA ? sram_size : 0;
      }
      if (SRAM_DATA)
      {
        memset(SRAM_DATA, 0xFF, sram_size);
        sram_enabled = 1;
        /* If SRAM does not overlap ROM, enable it by default (e.g. Sonic 3). */
        sram_active = (rom_size <= sram_start) ? 1 : 0;
        printf("Cartridge SRAM: %u bytes @ 0x%06X-0x%06X (type=0x%02X, active=%d)\n",
               sram_size, sram_start, sram_end, hdr_sram_type, sram_active);
      }
    }
  }

  /* Serial I2C EEPROM & J-CART autodetection (GPGX database + header hint) */
  char product[15];
  for (int i = 0; i < 14; i++)
    product[i] = (char)FETCH8ROM(0x180 + i);
  product[14] = '\0';
  uint16_t checksum = (uint16_t)(((unsigned int)FETCH8ROM(0x18E) << 8) | FETCH8ROM(0x18F));
  uint32_t rom_first_long = ((uint32_t)FETCH8ROM(0) << 24) |
                            ((uint32_t)FETCH8ROM(1) << 16) |
                            ((uint32_t)FETCH8ROM(2) << 8)  |
                            ((uint32_t)FETCH8ROM(3));

  if (gwenesis_eeprom_detect(product, checksum, rom_first_long,
                             hdr_sram_detected, hdr_sram_start, hdr_sram_end,
                             hdr_sram_type))
  {
    unsigned int eeprom_sz = gwenesis_eeprom_size();
    sram_active = 0;
    sram_readonly = 0;
    sram_odd_only = 0;
    sram_even_only = 0;
    sram_size = eeprom_sz;
    sram_mask = eeprom_sz - 1;
    if (!SRAM_DATA || sram_alloc_size < sram_size)
    {
#ifdef RETRO_GO
      SRAM_DATA = rg_alloc(sram_size, MEM_SLOW);
#else
      SRAM_DATA = calloc(1, sram_size);
#endif
      sram_alloc_size = SRAM_DATA ? sram_size : 0;
    }
    if (SRAM_DATA)
    {
      memset(SRAM_DATA, 0xFF, sram_size);
      sram_enabled = 1;
      gwenesis_eeprom_set_storage(SRAM_DATA, sram_mask);
      printf("Cartridge Serial I2C EEPROM: %u bytes\n", sram_size);
    }
  }

  gwenesis_rom_fast_limit = gwenesis_rom_fast_limit_compute();
}

/******************************************************************************
 *
 *   Load a Sega Genesis Cartridge into CPU Memory
 *
 ******************************************************************************/


#if GNW_TARGET_MARIO != 0 | GNW_TARGET_ZELDA != 0

void load_cartridge()
{
    // Clear all volatile memory
    memset(M68K_RAM, 0, MAX_RAM_SIZE);
    memset(ZRAM, 0, MAX_Z80_RAM_SIZE);

    // Set Z80 Memory as Z80_RAM
    z80_set_memory(ZRAM);

    z80_pulse_reset();

    set_region();

}
#else

void load_cartridge(unsigned char *buffer, size_t size)
{
    // Clear all volatile memory
    memset(M68K_RAM, 0, MAX_RAM_SIZE);
    memset(ZRAM, 0, MAX_Z80_RAM_SIZE);

    // Set Z80 Memory as ZRAM
    z80_set_memory(ZRAM);
    z80_pulse_reset();

    // Copy file contents to CPU ROM memory
    #ifdef RETRO_GO
    ROM_DATA = buffer;
    #else
    ROM_DATA = realloc(ROM_DATA, (size & ~0xFFFF) + 0x10000); // 64KB align just in case
    memcpy(ROM_DATA, buffer, size);
    #endif

    // https://github.com/franckverrot/EmulationResources/blob/master/consoles/megadrive/genesis_rom.txt
    if (ROM_DATA[1] == 0x03 && ROM_DATA[8] == 0xAA && ROM_DATA[9] == 0xBB)
    {
      printf("--SMD de-interleave mode--\n");
      memmove(ROM_DATA, ROM_DATA + 512, size - 512);
      uint8 *temp = malloc(0x4000);
      for (size_t i = 0; i < size; i += 0x4000)
      {
        memcpy(temp, ROM_DATA + i, 0x4000);
        for (size_t j = 0; j < 0x2000; ++j)
        {
          ROM_DATA[i + (j * 2) + 0] = temp[0x2000 + j];
          ROM_DATA[i + (j * 2) + 1] = temp[0x0000 + j];
        }
      }
      free(temp);
    }

    #ifdef ROM_SWAP
    bus_log(__FUNCTION__,"--ROM swap mode--");
    for (int i=0; i < size;i+=2 )
    {   
        char z = ROM_DATA[i];
        ROM_DATA[i]=ROM_DATA[i+1];
        ROM_DATA[i+1]=z;
    }
    #endif


    set_region();
    gwenesis_sram_init(size);
}

#endif

/******************************************************************************
 *
 *   Power ON the CPU
 *   Initialize 68K, Z80 and YM2612 Cores
 *
 ******************************************************************************/
void power_on() {
  // Set M68K CPU as original MOTOROLA 68000
  //m68k_set_cpu_type(M68K_CPU_TYPE_68000);
  // Initialize M68K CPU
  m68k_init();
  // Initialize Z80 CPU
  z80_start();
  // Initialize YM2612 chip
  YM2612Init();
  YM2612Config(9);
  // Initialize PSG SN76489 chip
  //CLOCK_NTSC      = 3579545,
  //CLOCK_PAL       = 3546895,
 // CLOCK_NTSC_SMS1 = 3579527

//  if (mode_pal) {
//     gwenesis_SN76489_Init(3546895, GWENESIS_AUDIO_BUFFER_LENGTH_PAL*50,AUDIO_FREQ_DIVISOR);
//   } else{
//     gwenesis_SN76489_Init(3579545, GWENESIS_AUDIO_BUFFER_LENGTH_NTSC*60,AUDIO_FREQ_DIVISOR);
//   }
  
  gwenesis_SN76489_Init(3579545, 444*60, AUDIO_FREQ_DIVISOR * 2);

}

/******************************************************************************
 *
 *   Reset the CPU Emulation
 *   Send a pulse reset to 68K, Z80 and YM2612 Cores
 *
 ******************************************************************************/
void reset_emulation() {
  for (int i = 0; i < 8; i++)
    gwenesis_ssf2_banks[i] = (unsigned char)i;
  // Send a reset pulse to Z80 CPU
  z80_pulse_reset();
  // Send a reset pulse to Z80 M68K
  m68k_pulse_reset();
  // Send a reset pulse to YM2612 chip
  YM2612ResetChip();
  // Send a reset pulse to SEGA 315-5313 chip
  gwenesis_vdp_reset();
  gwenesis_SN76489_Reset();
}

/******************************************************************************
 *
 *   Set Region
 *   Look at ROM to set console compatible region
 *
 ******************************************************************************/
void set_region()
{    
    if (gwenesis_region_override == GWENESIS_REGION_US) {
      printf("Region override: Oversea-NTSC USA 60Hz\n");
      gwenesis_io_set_reg(0, 0x81);
      return;
    }
    if (gwenesis_region_override == GWENESIS_REGION_JAPAN) {
      printf("Region override: Domestic-NTSC Japan 60Hz\n");
      gwenesis_io_set_reg(0, 0x01);
      return;
    }
    if (gwenesis_region_override == GWENESIS_REGION_EUROPE) {
      printf("Region override: Oversea-PAL Europe 50Hz\n");
      gwenesis_io_set_reg(0, 0xC1);
      return;
    }

  /*
    old style : JUE characters
    J : Domestic 60Hz (Asia)
    U : Oversea  60Hz (USA) 
    E : Oversea  50Hz (Europe) 

    new style : 1st character
    bit 0 : +1 Domestic 60Hz (Asia)
    bit 1 : +2 Domestc  50Hz (Asia)
    bit 2:  +4 Oversea  60Hz (USA) 
    bit 3:  +4 Oversea  50Hz (Europe) 
  */

   // extern int mode_pal;

    int country = 0;

    char rom_str[3];

    printf("ROM game  : ");
    for (int j=0; j < 48;j++) printf("%c",(char)FETCH8ROM(0x150+j));
    printf("\n");

    rom_str[0]=FETCH8ROM(0x1F0);
    rom_str[1]=FETCH8ROM(0x1F1);
    rom_str[2]=FETCH8ROM(0x1F2);

    printf("ROM region:%c%c%c (0x%02x 0x%02x 0x%02x)\n", rom_str[0],rom_str[1],rom_str[2],rom_str[0],rom_str[1],rom_str[2]);

    /* from Gens */
    if (!memcmp(rom_str, "eur", 3)) country |= 8;
    else if (!memcmp(rom_str, "EUR", 3)) country |= 8;
    else if (!memcmp(rom_str, "Europe", 3)) country |= 8;
    else if (!memcmp(rom_str, "jap", 3)) country |= 1;
    else if (!memcmp(rom_str, "JAP", 3)) country |= 1;
    else if (!memcmp(rom_str, "usa", 3)) country |= 4;
    else if (!memcmp(rom_str, "USA", 3)) country |= 4;
    else
    {
      int i;
      unsigned char c;

      /* look for each characters */
      for(i = 0; i < 3; i++)
      {
        c = rom_str[i];

        if (c == 'U') country |= 4;
        else if (c == 'E' || c == 'e' ) country |= 8;
        else if (c == 'J' || c == 'j' ) country |= 1;
        else if (c == 'K' || c == 'k' ) country |= 1;
        else if (c < 16) country |= c;
        else if ((c >= '0') && (c <= '9')) country |= c - '0';
        else if ((c >= 'A') && (c <= 'F')) country |= c - 'A' + 10;
      }
    }
    printf("country code=%01x : ",country);
      /* set default console region (USA > EUROPE > JAPAN) */
      /*
      IO REG0	:	MODE 	VMOD 	DISK 	RSV 	VER3 	VER2 	VER1 	VER0
      MODE (R) 	0: Domestic Model
  	            1: Overseas Model
      VMOD (R) 	0: NTSC CPU clock 7.67 MHz
  	            1: PAL CPU clock 7.60 MHz
      */

    /* USA 60Hz*/
    if (country & 4){
      printf("Oversea-NTSC USA 60Hz\n");
      gwenesis_io_set_reg(0, 0x81);
   //   gwenesis_vdp_status &= 0xFFFE;
     // mode_pal = 0;
      return;
    }
    /* EUROPE 50Hz */
    if (country & 8){
      printf("Oversea-PAL Europe 50Hz\n");
      gwenesis_io_set_reg(0, 0xC1);
    //  gwenesis_vdp_status |= 0x1;
      //mode_pal = 1;
      return;
    }
    /* set Asia 60HZ */
    if (country & 1){
      printf("Domestic-NTSC Asia 60Hz\n");
      gwenesis_io_set_reg(0, 0x1);
    //  gwenesis_vdp_status &= 0xFFFE;
      //mode_pal = 0;
      return;
    }
      printf("Oversea-NTSC USA 60Hz no detection>> default mode\n");
      gwenesis_io_set_reg(0, 0x81);
     // gwenesis_vdp_status &= 0xFFFE;
     // mode_pal = 0;

}
/******************************************************************************
 *
 *   Main memory address mapper
 *   Map all main memory region address for CPU program
 *   68K Access to Z80 Memory
 *
 ******************************************************************************/
static inline unsigned int gwenesis_bus_map_z80_address(unsigned int address) {

  unsigned int range = (address & 0xF000);
  switch (range) {
  case 0:
  case 0x1000:
    return Z80_RAM_ADDR;
  case 0x2000:
  case 0x3000:
    return Z80_RAM_ADDR1K;
  case 0x4000:
    return Z80_YM2612_ADDR;
  case 0x6000:
    return Z80_BANK_ADDR;
  case 0x7000:
    return Z80_SN76489_ADDR;
  default:
    bus_log(__FUNCTION__,"no map Z80 %x",address);
    assert(0);
    return NONE;
  }
}

/******************************************************************************
 *
 *   IO memory address mapper
 *   Map all input/output region address for CPU program
 *
 ******************************************************************************/
static inline unsigned int gwenesis_bus_map_io_address(unsigned int address)
{
  if ((address & 0xFF00) == 0x3000)
  {
    if (gwenesis_ssf2_enabled && (address & 0xFF) >= 0xF2)
      return SSF2_BANK_CTRL;
    if (!gwenesis_eeprom_enabled)
      return SRAM_CTRL;
    return NONE;
  }
  unsigned int range = (address & 0x1000) ;
  switch (range) {
  case 0:      return IO_CTRL;
  case 0x1000: return Z80_CTRL;
  default:
      // if (address >= 0xa14000 && address < 0xa11404)
      // return (tmss_state == 0) ? TMSS_CTRL : NONE;
      bus_log(__FUNCTION__,"no map io %x",address);

    return NONE;
  }
}

/******************************************************************************
 *
 *   Main memory address mapper
 *   Map all main memory region address for CPU program
 *
 ******************************************************************************/

static inline 
unsigned int gwenesis_bus_map_address(unsigned int address) {
  // Mask address page
  unsigned int range = (address & 0xFF0000) >> 16;

  // Check mask and select memory type
  if (range < 0x80 || (gwenesis_ssf2_enabled && range < 0xA0 && address < gwenesis_rom_length))
  {
    if (__builtin_expect(gwenesis_sk_alone && address >= 0x200000 && address < 0x400000, 0))
      return NONE;
    if (__builtin_expect(sram_active && address >= sram_start && address <= sram_end, 0))
      return SRAM_ADDR;
    return ROM_ADDR;
  }

  else if (range == 0xA0) // Z80 ADDRESS 0xA00000 - 0xA0FFFF
    return gwenesis_bus_map_z80_address(address);


  else if (range == 0xA1) //                  IO ADDRESS  0xA10000 - 0xA1FFFF
    return gwenesis_bus_map_io_address(address);

  else if (range == 0xC0) // VDP ADDRESS 0xC00000 - 0xDFFFFFF
    return VDP_ADDR;
  else if (range == 0xFF) // RAM ADDRESS 0xE00000 - 0xFFFFFFF
    return RAM_ADDR;
  // If not a valid address return 0
  bus_log(__FUNCTION__,"M68K > ?? unnmap address %x", address);
  //assert(0);
  return NONE;
}
/******************************************************************************
 *
 *   Main read address routine
 *   Write an value to memory mapped on specified address
 *
 ******************************************************************************/
static inline unsigned int gwenesis_bus_read_memory_8(unsigned int address) {
 bus_log(__FUNCTION__,"read8  %x", address);

  switch (gwenesis_bus_map_address(address)) {
  
  case VDP_ADDR:
    return gwenesis_vdp_read_memory_8(address);

  case ROM_ADDR:
    if (__builtin_expect(gwenesis_eeprom_handles_read(address), 0))
      return gwenesis_eeprom_read8(address);
    if (__builtin_expect(gwenesis_ssf2_enabled, 0))
    {
      unsigned int phys = (address < 0x400000)
          ? (((unsigned int)gwenesis_ssf2_banks[(address >> 19) & 7] << 19) | (address & 0x7FFFF))
          : address;
      return (phys < gwenesis_rom_length) ? ROM_DATA[phys ^ 1] : 0xFF;
    }
    return FETCH8ROM(address);

  case SRAM_ADDR:
  {
    unsigned int off = address - sram_start;
    if (sram_odd_only)
      return (address & 1) ? SRAM_DATA[(off >> 1) & sram_mask] : 0xFF;
    if (sram_even_only)
      return !(address & 1) ? SRAM_DATA[(off >> 1) & sram_mask] : 0xFF;
    return SRAM_DATA[off & sram_mask];
  }

  case SRAM_CTRL:
    return 0xFF;

  case RAM_ADDR:
    return FETCH8RAM(address);

  case IO_CTRL:
    return gwenesis_io_read_ctrl(address & 0x1F);

  case Z80_CTRL:
    return z80_read_ctrl(address & 0xFFFF);

  case Z80_RAM_ADDR:
  case Z80_RAM_ADDR1K:
    return ZRAM[address & 0x1FFF];

  case Z80_YM2612_ADDR:
    return YM2612Read(m68k_cycles_master());

  case Z80_SN76489_ADDR:
  case Z80_BANK_ADDR:
    return 0xff;

  case TMSS_CTRL:
    bus_log(__FUNCTION__,"TMS");
    if (tmss_state == 0)
      return TMSS[address & 0x3];
    return 0xFF;

  default:
     bus_log(__FUNCTION__," default read 8 %x", address);
    return 0xFF;
  }
}

static inline unsigned int gwenesis_bus_read_memory_16(unsigned int address) {
   bus_log(__FUNCTION__,"read16 %x", address);
   unsigned int ret_value;

  switch (gwenesis_bus_map_address(address)) {

  case VDP_ADDR:
    return gwenesis_vdp_read_memory_16(address);

  case RAM_ADDR:
    return FETCH16RAM(address);

  case ROM_ADDR:
    if (__builtin_expect(gwenesis_eeprom_handles_read(address), 0))
      return gwenesis_eeprom_read16(address);
    if (__builtin_expect(gwenesis_ssf2_enabled, 0))
    {
      unsigned int phys = (address < 0x400000)
          ? (((unsigned int)gwenesis_ssf2_banks[(address >> 19) & 7] << 19) | (address & 0x7FFFF))
          : address;
      return (phys + 1 < gwenesis_rom_length) ? (*(unsigned short *)&ROM_DATA[phys]) : 0xFFFF;
    }
    return FETCH16ROM(address);

  case SRAM_ADDR:
  {
    unsigned int off = address - sram_start;
    if (sram_odd_only)
      return 0xFF00 | SRAM_DATA[(off >> 1) & sram_mask];
    if (sram_even_only)
      return ((unsigned int)SRAM_DATA[(off >> 1) & sram_mask] << 8) | 0xFF;
    return ((unsigned int)SRAM_DATA[off & sram_mask] << 8) | SRAM_DATA[(off + 1) & sram_mask];
  }

  case SRAM_CTRL:
    return 0xFFFF;

  case IO_CTRL:
    return gwenesis_io_read_ctrl(address & 0x1F);

  case Z80_CTRL:
    address &= 0xFFFF;
    if (address == 0x1100)
      return z80_read_busack_word();
    return (z80_read_ctrl(address) << 8) | z80_read_ctrl(address | 1);


  case Z80_RAM_ADDR:
  case Z80_RAM_ADDR1K:
    return ZRAM[address & 0X1FFF] | (ZRAM[address & 0X1FFF] << 8);

  case Z80_YM2612_ADDR:
    ret_value = YM2612Read(m68k_cycles_master());
    return ret_value | ret_value << 8;


  case Z80_SN76489_ADDR:
  case Z80_BANK_ADDR:
    return 0xffff;

  default:
    bus_log(__FUNCTION__,"read mem 16 default %x", address);
    return (gwenesis_bus_read_memory_8(address) << 8) |
           gwenesis_bus_read_memory_8(address + 1);
  }
  return 0x00;
}

/******************************************************************************
 *
 *   Main write address routine
 *   Write an value to memory mapped on specified address
 *
 ******************************************************************************/
static inline void gwenesis_bus_write_memory_8(unsigned int address,
                                              unsigned int value) {
  bus_log(__FUNCTION__,"write8  @%x:%x", address,value);

  switch (gwenesis_bus_map_address(address)) {

  case VDP_ADDR:
    gwenesis_vdp_write_memory_16(address & ~1, (value << 8) | value);
    return;

  case RAM_ADDR:
    WRITE8RAM(address, value);
    return;

  case ROM_ADDR:
    if (__builtin_expect(gwenesis_eeprom_handles_write(address), 0))
      gwenesis_eeprom_write8(address, value);
    return;

  case SRAM_ADDR:
    if (!sram_readonly)
    {
      unsigned int off = address - sram_start;
      if (sram_odd_only)
      {
        if (address & 1)
        {
          SRAM_DATA[(off >> 1) & sram_mask] = value & 0xFF;
          sram_dirty = 1;
        }
      }
      else if (sram_even_only)
      {
        if (!(address & 1))
        {
          SRAM_DATA[(off >> 1) & sram_mask] = value & 0xFF;
          sram_dirty = 1;
        }
      }
      else
      {
        SRAM_DATA[off & sram_mask] = value & 0xFF;
        sram_dirty = 1;
      }
    }
    return;

  case SRAM_CTRL:
    if ((address & 0xFF) == 0xF1 && sram_enabled && !gwenesis_eeprom_enabled)
    {
      sram_active = (value & 1);
      sram_readonly = (value & 2) != 0;
      gwenesis_rom_fast_limit = gwenesis_rom_fast_limit_compute();
    }
    return;

  case SSF2_BANK_CTRL:
    if (gwenesis_ssf2_enabled)
    {
      unsigned int slot = ((address & 0xFF) - 0xF0) >> 1;
      if (slot >= 1 && slot <= 7)
      {
        unsigned int max_bank = (gwenesis_rom_length > 0) ? ((gwenesis_rom_length - 1) >> 19) : 0;
        unsigned int bank = value & 0x3F;
        if (bank > max_bank)
          bank = max_bank;
        gwenesis_ssf2_banks[slot] = (unsigned char)bank;
      }
    }
    return;

  case IO_CTRL:
    gwenesis_io_write_ctrl(address & 0x1F, value);
    return;

  case Z80_CTRL:
    z80_write_ctrl(address & 0x1FFF, value);
    return;

  case Z80_RAM_ADDR:
  case Z80_RAM_ADDR1K:
    ZRAM[address & 0x1FFF] = value;
    return;

  case Z80_YM2612_ADDR:
    bus_log(__FUNCTION__,"CPUZ80PSG8 ,m68kclk= %d", m68k_cycles_master());
    YM2612Write(address & 0x3, value & 0Xff,m68k_cycles_master());
    return;

  case Z80_SN76489_ADDR:
    bus_log(__FUNCTION__,"CPUZ80FM8  ,m68kclk= %d", m68k_cycles_master());
    gwenesis_SN76489_Write( value & 0Xff, m68k_cycles_master());
    return;

  case Z80_BANK_ADDR:
  //TODO
    return;

  case TMSS_CTRL:

    if (tmss_state == 0) {
      TMSS[address & 0x3] = value;
      tmss_count++;
      if (tmss_count == 4)
        tmss_state = 1;
    }
    return;



  default:
    //printf("write(%x, %x)\n", address, value);
    return;
  }
  return;
}

static inline void gwenesis_bus_write_memory_16(unsigned int address,
                                               unsigned int value) {
  bus_log(__FUNCTION__,"write16  @%x:%x", address,value);

  switch (gwenesis_bus_map_address(address)) {

  case VDP_ADDR:
    gwenesis_vdp_write_memory_16(address, value);
    return;

  case RAM_ADDR:
    WRITE16RAM(address, value);
    return;

  case SRAM_ADDR:
    if (!sram_readonly)
    {
      unsigned int off = address - sram_start;
      if (sram_odd_only)
      {
        SRAM_DATA[(off >> 1) & sram_mask] = value & 0xFF;
      }
      else if (sram_even_only)
      {
        SRAM_DATA[(off >> 1) & sram_mask] = (value >> 8) & 0xFF;
      }
      else
      {
        SRAM_DATA[off & sram_mask] = (value >> 8) & 0xFF;
        SRAM_DATA[(off + 1) & sram_mask] = value & 0xFF;
      }
      sram_dirty = 1;
    }
    return;

  case ROM_ADDR:
    if (__builtin_expect(gwenesis_eeprom_handles_write(address), 0))
      gwenesis_eeprom_write16(address, value);
    return;

  case SRAM_CTRL:
    if ((address & 0xFE) == 0xF0 && sram_enabled && !gwenesis_eeprom_enabled)
    {
      sram_active = (value & 1);
      sram_readonly = (value & 2) != 0;
      gwenesis_rom_fast_limit = gwenesis_rom_fast_limit_compute();
    }
    return;

  case SSF2_BANK_CTRL:
    if (gwenesis_ssf2_enabled)
    {
      unsigned int slot = ((address & 0xFF) - 0xF0) >> 1;
      if (slot >= 1 && slot <= 7)
      {
        unsigned int max_bank = (gwenesis_rom_length > 0) ? ((gwenesis_rom_length - 1) >> 19) : 0;
        unsigned int bank = value & 0x3F;
        if (bank > max_bank)
          bank = max_bank;
        gwenesis_ssf2_banks[slot] = (unsigned char)bank;
      }
    }
    return;

  case Z80_RAM_ADDR:
  case Z80_RAM_ADDR1K:
    ZRAM[address & 0X1FFF]= value >> 8;
    return;

  case IO_CTRL:
    gwenesis_io_write_ctrl(address & 0x1F, value);
    return;

  case Z80_CTRL:
    z80_write_ctrl(address & 0xFFFF, value >> 8) ;
    return;

  case Z80_YM2612_ADDR:
    bus_log(__FUNCTION__,"CZYM16 ,mclk=%d",  m68k_cycles_master());
    YM2612Write(address & 0x3, value >> 8,m68k_cycles_master() );
    return;

  case Z80_SN76489_ADDR:
    bus_log(__FUNCTION__,"CZSN16 ,mclk=%d", m68k_cycles_master());
    gwenesis_SN76489_Write(value >> 8,m68k_cycles_master() );
    return;

  default:
    bus_log(__FUNCTION__,"write mem 16 default %x ", address);
    gwenesis_bus_write_memory_8(address, (value >> 8) & 0xff);
    gwenesis_bus_write_memory_8(address + 1, (value)&0xff);

    return;
  }
  return;
}

/******************************************************************************
 *
 *   68K CPU read address R8
 *   Read an address from memory mapped and return value as byte
 *
 ******************************************************************************/
unsigned int m68k_read_memory_8(unsigned int address)
{
      //  if ((address &  0xFF0000 ) == 0xFF0000) return FETCH8RAM(address);
    return gwenesis_bus_read_memory_8(address);
}

/******************************************************************************
 *
 *   68K CPU read address R16
 *   Read an address from memory mapped and return value as word
 *
 ******************************************************************************/
 unsigned int m68k_read_memory_16(unsigned int address)
{
     //   if ((address &  0xFF0000 ) == 0xFF0000) return FETCH16RAM(address);
    return gwenesis_bus_read_memory_16(address);
}

/******************************************************************************
 *
 *   68K CPU read address R32
 *   Read an address from memory mapped and return value as long
 *
 ******************************************************************************/
 unsigned int m68k_read_memory_32(unsigned int address)
{
  //  if ((address &  0xFF0000 ) == 0xFF0000) return FETCH32RAM(address);
    return (gwenesis_bus_read_memory_16(address) << 16) | gwenesis_bus_read_memory_16(address + 2);
}

/******************************************************************************
 *
 *   68K CPU write address W8
 *   Write an value as byte to memory mapped on specified address
 *
 ******************************************************************************/
void m68k_write_memory_8(unsigned int address, unsigned int value) {
  // if ((address & 0xFF0000) == 0xFF0000) {
  //   WRITE8RAM(address, value);
  //   return;
  // }
  gwenesis_bus_write_memory_8(address, value);
  return;
}

/******************************************************************************
 *
 *   68K CPU write address W16
 *   Write an value as word to memory mapped on specified address
 *
 ******************************************************************************/
void m68k_write_memory_16(unsigned int address, unsigned int value) {
  // if ((address & 0xFF0000) == 0xFF0000) {
  //   WRITE16RAM(address, value);
  //   return;
  // }
  gwenesis_bus_write_memory_16(address, value);
  return;
}
/******************************************************************************
 *
 *   68K CPU write address W32
 *   Write an value as word to memory mapped on specified address
 *
 ******************************************************************************/
void m68k_write_memory_32(unsigned int address, unsigned int value) {

  // if ((address & 0xFF0000) == 0xFF0000) {
  //   WRITE32RAM(address, value);
  //   return;
  // }
  gwenesis_bus_write_memory_16(address, (value >> 16) & 0xffff);
  gwenesis_bus_write_memory_16(address + 2, (value)&0xffff);

  return;
}

unsigned int m68k_read_disassembler_16(unsigned int address)
{
    return m68k_read_memory_16(address);
}
unsigned int m68k_read_disassembler_32(unsigned int address)
{
    return m68k_read_memory_32(address);
}

void gwenesis_bus_save_state() {
  SaveState* state;
  state = saveGwenesisStateOpenForWrite("bus");
  saveGwenesisStateSetBuffer(state, "M68K_RAM", M68K_RAM, MAX_RAM_SIZE);
  saveGwenesisStateSetBuffer(state, "ZRAM", ZRAM, MAX_Z80_RAM_SIZE);
  saveGwenesisStateSetBuffer(state, "TMSS", TMSS, sizeof(TMSS));
  saveGwenesisStateSet(state, "tmss_state", tmss_state);
  saveGwenesisStateSet(state, "tmss_count", tmss_count);
}

void gwenesis_bus_load_state() {
    SaveState* state = saveGwenesisStateOpenForRead("bus");
    saveGwenesisStateGetBuffer(state, "M68K_RAM", M68K_RAM, MAX_RAM_SIZE);
    saveGwenesisStateGetBuffer(state, "ZRAM", ZRAM, MAX_Z80_RAM_SIZE);
    saveGwenesisStateGetBuffer(state, "TMSS", TMSS, sizeof(TMSS));
    tmss_state = saveGwenesisStateGet(state, "tmss_state");
    tmss_count = saveGwenesisStateGet(state, "tmss_count");
}