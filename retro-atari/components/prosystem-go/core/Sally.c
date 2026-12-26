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
 * Sally.c
 * ----------------------------------------------------------------------------
 */
#include "Sally.h"
#include "Memory.h"
#include "Cartridge.h"
#include "Equates.h"
#include "Riot.h"
#include "Pair.h"

#define FLAG_C 0x01
#define FLAG_Z 0x02
#define FLAG_I 0x04
#define FLAG_D 0x08
#define FLAG_B 0x10
#define FLAG_R 0x20
#define FLAG_V 0x40
#define FLAG_N 0x80

#define SALLY_RES_L 65532
#define SALLY_RES_H 65533
#define SALLY_NMI_L 65530
#define SALLY_NMI_H 65531
#define SALLY_IRQ_L 65534
#define SALLY_IRQ_H 65535

uint8_t sally_a = 0;
uint8_t sally_x = 0;
uint8_t sally_y = 0;
uint8_t sally_p = 0;
uint8_t sally_s = 0;
pair sally_pc = {0};

/* Non-const so the 256-byte table stays in internal RAM rather than Flash */
static uint8_t SALLY_CYCLES[256] = {
   7,6,0,0,0,3,5,0,3,2,2,0,0,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
   6,6,0,0,3,3,5,0,4,2,2,0,4,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
   6,6,0,0,0,3,5,0,3,2,2,0,3,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
   6,6,0,0,0,3,5,0,4,2,2,0,5,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
   0,6,0,0,3,3,3,0,2,0,2,0,4,4,4,0,
   2,6,0,0,4,4,4,0,2,5,2,0,0,5,0,0,
   2,6,2,0,3,3,3,0,2,2,2,0,4,4,4,0,
   2,5,0,0,4,4,4,0,2,4,2,0,4,4,4,0,
   2,6,0,0,3,3,5,0,2,2,2,0,4,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
   2,6,0,0,3,3,5,0,2,2,2,0,4,4,6,0,
   2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
};

static void sally_Push(uint8_t data)
{
   memory_Write((uint16_t)(sally_s + 256), data);
   sally_s--;
}

static __attribute__((noinline)) uint8_t sally_adc_decimal(uint8_t a, uint8_t data, uint8_t *p_ptr)
{
   uint8_t p = *p_ptr;
   uint16_t al = (a & 15) + (data & 15) + (p & FLAG_C);
   uint16_t ah = (a >> 4) + (data >> 4);

   if(al > 9)
   {
      al += 6;
      ah++;
   }

   if(!((uint8_t)(a + data + (p & FLAG_C))))
      p |= FLAG_Z;
   else
      p &= ~FLAG_Z;

   if((ah & 8) != 0)
      p |= FLAG_N;
   else
      p &= ~FLAG_N;

   if(~(a ^ data) & ((ah << 4) ^ a) & 128)
      p |= FLAG_V;
   else
      p &= ~FLAG_V;

   if(ah > 9)
      ah += 6;

   if(ah > 15)
      p |= FLAG_C;
   else
      p &= ~FLAG_C;

   *p_ptr = p;
   return (uint8_t)((ah << 4) | (al & 15));
}

static __attribute__((noinline)) uint8_t sally_sbc_decimal(uint8_t a, uint8_t data, uint8_t *p_ptr)
{
   uint8_t p = *p_ptr;
   uint16_t al = (a & 15) - (data & 15) - !(p & FLAG_C);
   uint16_t ah = (a >> 4) - (data >> 4);
   uint16_t temp = (uint16_t)(a - data - !(p & FLAG_C));
   uint8_t res = (uint8_t)temp;

   if(al > 9)
   {
      al -= 6;
      ah--;
   }
   if(ah > 9)
      ah -= 6;

   if(!(temp & 0xFF00))
      p |= FLAG_C;
   else
      p &= ~FLAG_C;

   if((a ^ data) & (a ^ res) & 128)
      p |= FLAG_V;
   else
      p &= ~FLAG_V;

   p = (uint8_t)((p & ~0x82) | (res & 0x80) | (res == 0 ? FLAG_Z : 0));
   *p_ptr = p;
   return (uint8_t)((ah << 4) | (al & 15));
}

void sally_Reset(void)
{
   sally_a = 0;
   sally_x = 0;
   sally_y = 0;
   sally_p = FLAG_R;
   sally_s = 0;
   sally_pc.w = 0;
}

static inline uint8_t sally_fetch(const uint8_t * const *pages, uint16_t *pc_ptr)
{
   uint16_t p = (*pc_ptr)++;
   return pages[p >> 12][p];
}

static inline uint8_t sally_read(const uint8_t * const *pages, uint16_t ad)
{
   if(__builtin_expect(((ad) & 0xFFFC) != 0x0284, 1))
      return pages[ad >> 12][ad];
   return memory_Read(ad);
}

#define SET_ZN(v)   do { uint8_t _v = (v); p = (uint8_t)((p & ~0x82) | (_v & 0x80) | (_v == 0 ? FLAG_Z : 0)); } while(0)
#define FETCH()     sally_fetch(pages, &pc)
#define READ(ad)    sally_read(pages, (ad))
#define READ_ZP()   (ram[FETCH()])
#define READ_ZPX()  (ram[(uint8_t)(FETCH() + x)])
#define READ_ZPY()  (ram[(uint8_t)(FETCH() + y)])
#define WRITE_ZP(ad, val) do { \
   uint8_t _a = (uint8_t)(ad), _v = (val); \
   if(__builtin_expect(_a >= 64, 1)) { ram[_a] = _v; ram[_a + 8192] = _v; } \
   else memory_Write(_a, _v); \
} while(0)
#define WRITE_MEM(ad, val) do { \
   uint16_t _a = (ad); uint8_t _v = (val); \
   if(__builtin_expect((_a >= 0x1800 && _a < 0x2040) || (_a >= 0x2200 && _a < 0x2800), 1)) ram[_a] = _v; \
   else memory_Write(_a, _v); \
} while(0)
#define PUSH(v)     do { uint8_t _v = (v); ram[0x100 | s] = _v; if(s >= 64) ram[0x2100 | s] = _v; s--; } while(0)
#define POP()       (ram[0x100 | (uint8_t)(++s)])

#define ADDR_IMM()    do { addr = pc++; } while(0)
#define ADDR_ZP()     do { addr = FETCH(); } while(0)
#define ADDR_ZPX()    do { addr = (uint8_t)(FETCH() + x); } while(0)
#define ADDR_ZPY()    do { addr = (uint8_t)(FETCH() + y); } while(0)
#define ADDR_ABS()    do { uint8_t _lo = FETCH(); uint8_t _hi = FETCH(); addr = (uint16_t)(_lo | (_hi << 8)); } while(0)
#define ADDR_ABX()    do { ADDR_ABS(); addr = (uint16_t)(addr + x); } while(0)
#define ADDR_ABX_D()  do { ADDR_ABS(); uint16_t _b = addr; addr = (uint16_t)(_b + x); if((_b ^ addr) & 0xFF00) cyc++; } while(0)
#define ADDR_ABY()    do { ADDR_ABS(); addr = (uint16_t)(addr + y); } while(0)
#define ADDR_ABY_D()  do { ADDR_ABS(); uint16_t _b = addr; addr = (uint16_t)(_b + y); if((_b ^ addr) & 0xFF00) cyc++; } while(0)
#define ADDR_IND()    do { ADDR_ABS(); uint8_t _lo = READ(addr); uint8_t _hi = READ((uint16_t)(addr + 1)); addr = (uint16_t)(_lo | (_hi << 8)); } while(0)
#define ADDR_INDX()   do { uint8_t _z = (uint8_t)(FETCH() + x); uint8_t _lo = ram[_z]; uint8_t _hi = ram[(uint8_t)(_z + 1)]; addr = (uint16_t)(_lo | (_hi << 8)); } while(0)
#define ADDR_INDY()   do { uint8_t _z = FETCH(); uint8_t _lo = ram[_z]; uint8_t _hi = ram[(uint8_t)(_z + 1)]; addr = (uint16_t)((_lo | (_hi << 8)) + y); } while(0)
#define ADDR_INDY_D() do { uint8_t _z = FETCH(); uint8_t _lo = ram[_z]; uint8_t _hi = ram[(uint8_t)(_z + 1)]; uint16_t _b = (uint16_t)(_lo | (_hi << 8)); addr = (uint16_t)(_b + y); if((_b ^ addr) & 0xFF00) cyc++; } while(0)

#define BRANCH(cond)  do { int8_t _off = (int8_t)FETCH(); if(cond) { uint16_t _old = pc; pc = (uint16_t)(pc + _off); cyc += ((_old ^ pc) & 0xFF00) ? 2 : 1; } } while(0)

#define OP_ORA_V(v) do { a |= (v); SET_ZN(a); } while(0)
#define OP_AND_V(v) do { a &= (v); SET_ZN(a); } while(0)
#define OP_EOR_V(v) do { a ^= (v); SET_ZN(a); } while(0)
#define OP_LDA_V(v) do { a = (v); SET_ZN(a); } while(0)
#define OP_LDX_V(v) do { x = (v); SET_ZN(x); } while(0)
#define OP_LDY_V(v) do { y = (v); SET_ZN(y); } while(0)
#define OP_CMP_V(reg, v) do { uint8_t _d = (v); if((reg) >= _d) p |= FLAG_C; else p &= ~FLAG_C; SET_ZN((uint8_t)((reg) - _d)); } while(0)
#define OP_BIT_V(v) do { uint8_t _d = (v); p = (uint8_t)((p & ~(FLAG_Z | FLAG_V | FLAG_N)) | ((_d & a) ? 0 : FLAG_Z) | (_d & 0xC0)); } while(0)

#define OP_ADC_V(v) do { \
   uint8_t _d = (v); \
   if(__builtin_expect(p & FLAG_D, 0)) { a = sally_adc_decimal(a, _d, &p); } \
   else { \
      uint16_t _t = (uint16_t)a + _d + (p & FLAG_C); \
      uint8_t _r = (uint8_t)_t; \
      p = (uint8_t)((p & ~(FLAG_C | FLAG_V | FLAG_Z | FLAG_N)) | (_t >> 8) | \
          ((~(a ^ _d) & (a ^ _r) & 0x80) ? FLAG_V : 0) | (_r & 0x80) | (_r == 0 ? FLAG_Z : 0)); \
      a = _r; \
   } \
} while(0)

#define OP_SBC_V(v) do { \
   uint8_t _d = (v); \
   if(__builtin_expect(p & FLAG_D, 0)) { a = sally_sbc_decimal(a, _d, &p); } \
   else { \
      uint16_t _t = (uint16_t)a - _d - !(p & FLAG_C); \
      uint8_t _r = (uint8_t)_t; \
      p = (uint8_t)((p & ~(FLAG_C | FLAG_V | FLAG_Z | FLAG_N)) | (!(_t & 0xFF00) ? FLAG_C : 0) | \
          (((a ^ _d) & (a ^ _r) & 0x80) ? FLAG_V : 0) | (_r & 0x80) | (_r == 0 ? FLAG_Z : 0)); \
      a = _r; \
   } \
} while(0)

#define OP_ORA()    OP_ORA_V(READ(addr))
#define OP_AND()    OP_AND_V(READ(addr))
#define OP_EOR()    OP_EOR_V(READ(addr))
#define OP_LDA()    OP_LDA_V(READ(addr))
#define OP_LDX()    OP_LDX_V(READ(addr))
#define OP_LDY()    OP_LDY_V(READ(addr))
#define OP_CMP(reg) OP_CMP_V(reg, READ(addr))
#define OP_ADC()    OP_ADC_V(READ(addr))
#define OP_SBC()    OP_SBC_V(READ(addr))
#define OP_BIT()    OP_BIT_V(READ(addr))

#define OP_ASL() do { uint8_t _d = READ(addr); p = (uint8_t)((p & ~FLAG_C) | (_d >> 7)); _d <<= 1; WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_LSR() do { uint8_t _d = READ(addr); p = (uint8_t)((p & ~FLAG_C) | (_d & 1)); _d >>= 1; WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_ROL() do { uint8_t _d = READ(addr); uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (_d >> 7)); _d = (uint8_t)((_d << 1) | _c); WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_ROR() do { uint8_t _d = READ(addr); uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (_d & 1)); _d = (uint8_t)((_d >> 1) | (_c << 7)); WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_INC() do { uint8_t _d = (uint8_t)(READ(addr) + 1); WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_DEC() do { uint8_t _d = (uint8_t)(READ(addr) - 1); WRITE_MEM(addr, _d); SET_ZN(_d); } while(0)
#define OP_ASL_ZP() do { uint8_t _d = ram[addr]; p = (uint8_t)((p & ~FLAG_C) | (_d >> 7)); _d <<= 1; WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)
#define OP_LSR_ZP() do { uint8_t _d = ram[addr]; p = (uint8_t)((p & ~FLAG_C) | (_d & 1)); _d >>= 1; WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)
#define OP_ROL_ZP() do { uint8_t _d = ram[addr]; uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (_d >> 7)); _d = (uint8_t)((_d << 1) | _c); WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)
#define OP_ROR_ZP() do { uint8_t _d = ram[addr]; uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (_d & 1)); _d = (uint8_t)((_d >> 1) | (_c << 7)); WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)
#define OP_INC_ZP() do { uint8_t _d = (uint8_t)(ram[addr] + 1); WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)
#define OP_DEC_ZP() do { uint8_t _d = (uint8_t)(ram[addr] - 1); WRITE_ZP(addr, _d); SET_ZN(_d); } while(0)

void sally_ExecuteCycles(uint32_t *cycles_ptr, uint32_t target, bool wsync_enabled)
{
   uint8_t * const ram = memory_ram;
   const uint8_t * const * const pages = memory_page_base;
   uint8_t a = sally_a;
   uint8_t x = sally_x;
   uint8_t y = sally_y;
   uint8_t p = sally_p;
   uint8_t s = sally_s;
   uint16_t pc = sally_pc.w;
   uint32_t total = *cycles_ptr;

   while(total < target)
   {
      uint8_t opcode = FETCH();
      uint32_t cyc = SALLY_CYCLES[opcode];
      uint16_t addr;

      switch(opcode)
      {
         case 0x00: /* BRK */
            pc++;
            p |= FLAG_B;
            PUSH((uint8_t)(pc >> 8));
            PUSH((uint8_t)(pc & 0xFF));
            PUSH(p);
            p |= FLAG_I;
            pc = (uint16_t)(ram[SALLY_IRQ_L] | (ram[SALLY_IRQ_H] << 8));
            break;
         case 0x01: ADDR_INDX(); OP_ORA(); break;
         case 0x05: OP_ORA_V(READ_ZP()); break;
         case 0x06: ADDR_ZP();   OP_ASL_ZP(); break;
         case 0x08: PUSH(p); break;
         case 0x09: OP_ORA_V(FETCH()); break;
         case 0x0a: p = (uint8_t)((p & ~FLAG_C) | (a >> 7)); a <<= 1; SET_ZN(a); break;
         case 0x0d: ADDR_ABS();  OP_ORA(); break;
         case 0x0e: ADDR_ABS();  OP_ASL(); break;

         case 0x10: BRANCH(!(p & FLAG_N)); break;
         case 0x11: ADDR_INDY_D(); OP_ORA(); break;
         case 0x15: OP_ORA_V(READ_ZPX()); break;
         case 0x16: ADDR_ZPX();  OP_ASL_ZP(); break;
         case 0x18: p &= ~FLAG_C; break;
         case 0x19: ADDR_ABY_D(); OP_ORA(); break;
         case 0x1d: ADDR_ABX_D(); OP_ORA(); break;
         case 0x1e: ADDR_ABX();  OP_ASL(); break;

         case 0x20: /* JSR */
            ADDR_ABS();
            pc--;
            PUSH((uint8_t)(pc >> 8));
            PUSH((uint8_t)(pc & 0xFF));
            pc = addr;
            break;
         case 0x21: ADDR_INDX(); OP_AND(); break;
         case 0x24: OP_BIT_V(READ_ZP()); break;
         case 0x25: OP_AND_V(READ_ZP()); break;
         case 0x26: ADDR_ZP();   OP_ROL_ZP(); break;
         case 0x28: p = POP(); break;
         case 0x29: OP_AND_V(FETCH()); break;
         case 0x2a: { uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (a >> 7)); a = (uint8_t)((a << 1) | _c); SET_ZN(a); } break;
         case 0x2c: ADDR_ABS();  OP_BIT(); break;
         case 0x2d: ADDR_ABS();  OP_AND(); break;
         case 0x2e: ADDR_ABS();  OP_ROL(); break;

         case 0x30: BRANCH(p & FLAG_N); break;
         case 0x31: ADDR_INDY_D(); OP_AND(); break;
         case 0x35: OP_AND_V(READ_ZPX()); break;
         case 0x36: ADDR_ZPX();  OP_ROL_ZP(); break;
         case 0x38: p |= FLAG_C; break;
         case 0x39: ADDR_ABY_D(); OP_AND(); break;
         case 0x3d: ADDR_ABX_D(); OP_AND(); break;
         case 0x3e: ADDR_ABX();  OP_ROL(); break;

         case 0x40: /* RTI */
            p = POP();
            { uint8_t _lo = POP(); uint8_t _hi = POP(); pc = (uint16_t)(_lo | (_hi << 8)); }
            break;
         case 0x41: ADDR_INDX(); OP_EOR(); break;
         case 0x45: OP_EOR_V(READ_ZP()); break;
         case 0x46: ADDR_ZP();   OP_LSR_ZP(); break;
         case 0x48: PUSH(a); break;
         case 0x49: OP_EOR_V(FETCH()); break;
         case 0x4a: p = (uint8_t)((p & ~FLAG_C) | (a & 1)); a >>= 1; SET_ZN(a); break;
         case 0x4c: ADDR_ABS();  pc = addr; break;
         case 0x4d: ADDR_ABS();  OP_EOR(); break;
         case 0x4e: ADDR_ABS();  OP_LSR(); break;

         case 0x50: BRANCH(!(p & FLAG_V)); break;
         case 0x51: ADDR_INDY_D(); OP_EOR(); break;
         case 0x55: OP_EOR_V(READ_ZPX()); break;
         case 0x56: ADDR_ZPX();  OP_LSR_ZP(); break;
         case 0x58: p &= ~FLAG_I; break;
         case 0x59: ADDR_ABY_D(); OP_EOR(); break;
         case 0x5d: ADDR_ABX_D(); OP_EOR(); break;
         case 0x5e: ADDR_ABX();  OP_LSR(); break;

         case 0x60: /* RTS */
            { uint8_t _lo = POP(); uint8_t _hi = POP(); pc = (uint16_t)((_lo | (_hi << 8)) + 1); }
            break;
         case 0x61: ADDR_INDX(); OP_ADC(); break;
         case 0x65: OP_ADC_V(READ_ZP()); break;
         case 0x66: ADDR_ZP();   OP_ROR_ZP(); break;
         case 0x68: a = POP(); SET_ZN(a); break;
         case 0x69: OP_ADC_V(FETCH()); break;
         case 0x6a: { uint8_t _c = p & FLAG_C; p = (uint8_t)((p & ~FLAG_C) | (a & 1)); a = (uint8_t)((a >> 1) | (_c << 7)); SET_ZN(a); } break;
         case 0x6c: ADDR_IND();  pc = addr; break;
         case 0x6d: ADDR_ABS();  OP_ADC(); break;
         case 0x6e: ADDR_ABS();  OP_ROR(); break;

         case 0x70: BRANCH(p & FLAG_V); break;
         case 0x71: ADDR_INDY_D(); OP_ADC(); break;
         case 0x75: OP_ADC_V(READ_ZPX()); break;
         case 0x76: ADDR_ZPX();  OP_ROR_ZP(); break;
         case 0x78: p |= FLAG_I; break;
         case 0x79: ADDR_ABY_D(); OP_ADC(); break;
         case 0x7d: ADDR_ABX_D(); OP_ADC(); break;
         case 0x7e: ADDR_ABX();  OP_ROR(); break;

         case 0x81: ADDR_INDX(); WRITE_MEM(addr, a); break;
         case 0x84: ADDR_ZP();   WRITE_ZP(addr, y); break;
         case 0x85: ADDR_ZP();   WRITE_ZP(addr, a); break;
         case 0x86: ADDR_ZP();   WRITE_ZP(addr, x); break;
         case 0x88: y--; SET_ZN(y); break;
         case 0x8a: a = x; SET_ZN(a); break;
         case 0x8c: ADDR_ABS();  WRITE_MEM(addr, y); break;
         case 0x8d: ADDR_ABS();  WRITE_MEM(addr, a); break;
         case 0x8e: ADDR_ABS();  WRITE_MEM(addr, x); break;

         case 0x90: BRANCH(!(p & FLAG_C)); break;
         case 0x91: ADDR_INDY(); WRITE_MEM(addr, a); break;
         case 0x94: ADDR_ZPX();  WRITE_ZP(addr, y); break;
         case 0x95: ADDR_ZPX();  WRITE_ZP(addr, a); break;
         case 0x96: ADDR_ZPY();  WRITE_ZP(addr, x); break;
         case 0x98: a = y; SET_ZN(a); break;
         case 0x99: ADDR_ABY();  WRITE_MEM(addr, a); break;
         case 0x9a: s = x; break;
         case 0x9d: ADDR_ABX();  WRITE_MEM(addr, a); break;

         case 0xa0: OP_LDY_V(FETCH()); break;
         case 0xa1: ADDR_INDX(); OP_LDA(); break;
         case 0xa2: OP_LDX_V(FETCH()); break;
         case 0xa4: OP_LDY_V(READ_ZP()); break;
         case 0xa5: OP_LDA_V(READ_ZP()); break;
         case 0xa6: OP_LDX_V(READ_ZP()); break;
         case 0xa8: y = a; SET_ZN(y); break;
         case 0xa9: OP_LDA_V(FETCH()); break;
         case 0xaa: x = a; SET_ZN(x); break;
         case 0xac: ADDR_ABS();  OP_LDY(); break;
         case 0xad: ADDR_ABS();  OP_LDA(); break;
         case 0xae: ADDR_ABS();  OP_LDX(); break;

         case 0xb0: BRANCH(p & FLAG_C); break;
         case 0xb1: ADDR_INDY_D(); OP_LDA(); break;
         case 0xb4: OP_LDY_V(READ_ZPX()); break;
         case 0xb5: OP_LDA_V(READ_ZPX()); break;
         case 0xb6: OP_LDX_V(READ_ZPY()); break;
         case 0xb8: p &= ~FLAG_V; break;
         case 0xb9: ADDR_ABY_D(); OP_LDA(); break;
         case 0xba: x = s; SET_ZN(x); break;
         case 0xbc: ADDR_ABX_D(); OP_LDY(); break;
         case 0xbd: ADDR_ABX_D(); OP_LDA(); break;
         case 0xbe: ADDR_ABY_D(); OP_LDX(); break;

         case 0xc0: OP_CMP_V(y, FETCH()); break;
         case 0xc1: ADDR_INDX(); OP_CMP(a); break;
         case 0xc4: OP_CMP_V(y, READ_ZP()); break;
         case 0xc5: OP_CMP_V(a, READ_ZP()); break;
         case 0xc6: ADDR_ZP();   OP_DEC_ZP(); break;
         case 0xc8: y++; SET_ZN(y); break;
         case 0xc9: OP_CMP_V(a, FETCH()); break;
         case 0xca: x--; SET_ZN(x); break;
         case 0xcc: ADDR_ABS();  OP_CMP(y); break;
         case 0xcd: ADDR_ABS();  OP_CMP(a); break;
         case 0xce: ADDR_ABS();  OP_DEC(); break;

         case 0xd0: BRANCH(!(p & FLAG_Z)); break;
         case 0xd1: ADDR_INDY_D(); OP_CMP(a); break;
         case 0xd5: OP_CMP_V(a, READ_ZPX()); break;
         case 0xd6: ADDR_ZPX();  OP_DEC_ZP(); break;
         case 0xd8: p &= ~FLAG_D; break;
         case 0xd9: ADDR_ABY_D(); OP_CMP(a); break;
         case 0xdd: ADDR_ABX_D(); OP_CMP(a); break;
         case 0xde: ADDR_ABX();  OP_DEC(); break;

         case 0xe0: OP_CMP_V(x, FETCH()); break;
         case 0xe1: ADDR_INDX(); OP_SBC(); break;
         case 0xe4: OP_CMP_V(x, READ_ZP()); break;
         case 0xe5: OP_SBC_V(READ_ZP()); break;
         case 0xe6: ADDR_ZP();   OP_INC_ZP(); break;
         case 0xe8: x++; SET_ZN(x); break;
         case 0xe9: OP_SBC_V(FETCH()); break;
         case 0xea: break; /* NOP */
         case 0xec: ADDR_ABS();  OP_CMP(x); break;
         case 0xed: ADDR_ABS();  OP_SBC(); break;
         case 0xee: ADDR_ABS();  OP_INC(); break;

         case 0xf0: BRANCH(p & FLAG_Z); break;
         case 0xf1: ADDR_INDY_D(); OP_SBC(); break;
         case 0xf5: OP_SBC_V(READ_ZPX()); break;
         case 0xf6: ADDR_ZPX();  OP_INC_ZP(); break;
         case 0xf8: p |= FLAG_D; break;
         case 0xf9: ADDR_ABY_D(); OP_SBC(); break;
         case 0xfd: ADDR_ABX_D(); OP_SBC(); break;
         case 0xfe: ADDR_ABX();  OP_INC(); break;

         default:
            break;
      }

      total += (cyc << 2);

      if(__builtin_expect(riot_timing, 0))
         riot_UpdateTimer((uint8_t)cyc);

      if(__builtin_expect(ram[WSYNC], 0) && wsync_enabled)
      {
         total = 456;
         ram[WSYNC] = false;
         break;
      }
   }

   sally_a = a;
   sally_x = x;
   sally_y = y;
   sally_p = p;
   sally_s = s;
   sally_pc.w = pc;
   *cycles_ptr = total;
}

uint32_t sally_ExecuteInstruction(void)
{
   uint32_t cycles = 0;
   sally_ExecuteCycles(&cycles, 1, false);
   return cycles >> 2;
}

uint32_t sally_ExecuteRES(void)
{
   sally_p      = FLAG_I | FLAG_R | FLAG_Z;
   sally_pc.b.l = memory_ram[SALLY_RES_L];
   sally_pc.b.h = memory_ram[SALLY_RES_H];
   return 6;
}

uint32_t sally_ExecuteNMI(void)
{
   sally_Push(sally_pc.b.h);
   sally_Push(sally_pc.b.l);
   sally_p &= ~FLAG_B;
   sally_Push(sally_p);
   sally_p |= FLAG_I;
   sally_pc.b.l = memory_ram[SALLY_NMI_L];
   sally_pc.b.h = memory_ram[SALLY_NMI_H];
   return 7;
}

uint32_t sally_ExecuteIRQ(void)
{
   if(!(sally_p & FLAG_I))
   {
      sally_Push(sally_pc.b.h);
      sally_Push(sally_pc.b.l);
      sally_p &= ~FLAG_B;
      sally_Push(sally_p);
      sally_p |= FLAG_I;
      sally_pc.b.l = memory_ram[SALLY_IRQ_L];
      sally_pc.b.h = memory_ram[SALLY_IRQ_H];
   }
   return 7;
}
