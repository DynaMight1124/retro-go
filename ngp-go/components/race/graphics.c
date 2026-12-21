/*---------------------------------------------------------------------------
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version. See also the license.txt file for
 *  additional informations.
 *---------------------------------------------------------------------------
 */

/* graphics.cpp: implementation of the graphics class. */

#include <string.h>
#include <stdint.h>
#include <esp_attr.h>
#ifdef ESP_PLATFORM
#include <rg_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#endif

#include "types.h"
#include "graphics.h"
#include "race-memory.h"
#include "retro_compat.h"

#if defined(ABGR1555)
#define RMASK 0x001f
#define GMASK 0x03e0
#define BMASK 0x7c00
#else
#define RMASK 0xf800
#define GMASK 0x07e0
#define BMASK 0x001f
#endif

typedef struct {
    unsigned char flip;
    unsigned char x;
    unsigned char pal;
} MYSPRITE;

typedef struct {
    unsigned short tile;
    unsigned char  id;
} MYSPRITEREF;

typedef struct {
    unsigned char count;
    MYSPRITEREF   refs[64];
} MYSPRITELINE;

/* extern fournis ailleurs */
extern struct ngp_screen* screen;
extern int gfx_hacks;
extern int finscan;
extern volatile unsigned g_frame_ready;

/*
 * 16-bit graphics buffers
 */
#define TOTALPALETTE_SIZE  4096
uint16_t* totalpalette = NULL;
static unsigned short *myPalettes = NULL;
static uint32_t s_palette_ver = 1;
unsigned char ngp_palette_dirty = 1;

#ifdef ESP_PLATFORM
#define NGP_GFX_BATCH_LINES 8
#define NGP_GFX_MSG_SYNC_BIT 0x10000

typedef struct {
    uint8_t  oow_idx;
    uint8_t  bg_idx;
    uint8_t  y;
    uint8_t  x0;
    uint8_t  x1;
    uint8_t  win_empty;
    uint8_t  is_bw;
    uint8_t  frame1;
    uint8_t  sfX;
    uint8_t  sfY;
    uint8_t  sbX;
    uint8_t  sbY;
    uint8_t  sprX;
    uint8_t  sprY;
} ngp_scanline_snap_t;

static ngp_scanline_snap_t s_line_snaps[NGPC_SIZEY];
static rg_task_t *s_gfx_task = NULL;
static SemaphoreHandle_t s_gfx_done_sem = NULL;
static volatile bool s_gfx_task_running = false;
static bool s_gfx_frame_active = false;
static int s_gfx_batch_start = 0;
static int s_gfx_batch_count = 0;
#endif
static unsigned dark_filter_level = 0;
extern unsigned char *drawBuffer;
static MYSPRITELINE *mySprPri40 = NULL;
static MYSPRITELINE *mySprPri80 = NULL;
static MYSPRITELINE *mySprPriC0 = NULL;
static MYSPRITELINE *mySprPriBlock = NULL;
static MYSPRITE *mySprites = NULL;

/* NGP specific: precalculated pattern structures (nibbles) */
static const unsigned char mypatterns[256*4] =
{
    0,0,0,0, 0,0,0,1, 0,0,0,2, 0,0,0,3, 0,0,1,0, 0,0,1,1, 0,0,1,2, 0,0,1,3,
    0,0,2,0, 0,0,2,1, 0,0,2,2, 0,0,2,3, 0,0,3,0, 0,0,3,1, 0,0,3,2, 0,0,3,3,
    0,1,0,0, 0,1,0,1, 0,1,0,2, 0,1,0,3, 0,1,1,0, 0,1,1,1, 0,1,1,2, 0,1,1,3,
    0,1,2,0, 0,1,2,1, 0,1,2,2, 0,1,2,3, 0,1,3,0, 0,1,3,1, 0,1,3,2, 0,1,3,3,
    0,2,0,0, 0,2,0,1, 0,2,0,2, 0,2,0,3, 0,2,1,0, 0,2,1,1, 0,2,1,2, 0,2,1,3,
    0,2,2,0, 0,2,2,1, 0,2,2,2, 0,2,2,3, 0,2,3,0, 0,2,3,1, 0,2,3,2, 0,2,3,3,
    0,3,0,0, 0,3,0,1, 0,3,0,2, 0,3,0,3, 0,3,1,0, 0,3,1,1, 0,3,1,2, 0,3,1,3,
    0,3,2,0, 0,3,2,1, 0,3,2,2, 0,3,2,3, 0,3,3,0, 0,3,3,1, 0,3,3,2, 0,3,3,3,
    1,0,0,0, 1,0,0,1, 1,0,0,2, 1,0,0,3, 1,0,1,0, 1,0,1,1, 1,0,1,2, 1,0,1,3,
    1,0,2,0, 1,0,2,1, 1,0,2,2, 1,0,2,3, 1,0,3,0, 1,0,3,1, 1,0,3,2, 1,0,3,3,
    1,1,0,0, 1,1,0,1, 1,1,0,2, 1,1,0,3, 1,1,1,0, 1,1,1,1, 1,1,1,2, 1,1,1,3,
    1,1,2,0, 1,1,2,1, 1,1,2,2, 1,1,2,3, 1,1,3,0, 1,1,3,1, 1,1,3,2, 1,1,3,3,
    1,2,0,0, 1,2,0,1, 1,2,0,2, 1,2,0,3, 1,2,1,0, 1,2,1,1, 1,2,1,2, 1,2,1,3,
    1,2,2,0, 1,2,2,1, 1,2,2,2, 1,2,2,3, 1,2,3,0, 1,2,3,1, 1,2,3,2, 1,2,3,3,
    1,3,0,0, 1,3,0,1, 1,3,0,2, 1,3,0,3, 1,3,1,0, 1,3,1,1, 1,3,1,2, 1,3,1,3,
    1,3,2,0, 1,3,2,1, 1,3,2,2, 1,3,2,3, 1,3,3,0, 1,3,3,1, 1,3,3,2, 1,3,3,3,
    2,0,0,0, 2,0,0,1, 2,0,0,2, 2,0,0,3, 2,0,1,0, 2,0,1,1, 2,0,1,2, 2,0,1,3,
    2,0,2,0, 2,0,2,1, 2,0,2,2, 2,0,2,3, 2,0,3,0, 2,0,3,1, 2,0,3,2, 2,0,3,3,
    2,1,0,0, 2,1,0,1, 2,1,0,2, 2,1,0,3, 2,1,1,0, 2,1,1,1, 2,1,1,2, 2,1,1,3,
    2,1,2,0, 2,1,2,1, 2,1,2,2, 2,1,2,3, 2,1,3,0, 2,1,3,1, 2,1,3,2, 2,1,3,3,
    2,2,0,0, 2,2,0,1, 2,2,0,2, 2,2,0,3, 2,2,1,0, 2,2,1,1, 2,2,1,2, 2,2,1,3,
    2,2,2,0, 2,2,2,1, 2,2,2,2, 2,2,2,3, 2,2,3,0, 2,2,3,1, 2,2,3,2, 2,2,3,3,
    2,3,0,0, 2,3,0,1, 2,3,0,2, 2,3,0,3, 2,3,1,0, 2,3,1,1, 2,3,1,2, 2,3,1,3,
    2,3,2,0, 2,3,2,1, 2,3,2,2, 2,3,2,3, 2,3,3,0, 2,3,3,1, 2,3,3,2, 2,3,3,3,
    3,0,0,0, 3,0,0,1, 3,0,0,2, 3,0,0,3, 3,0,1,0, 3,0,1,1, 3,0,1,2, 3,0,1,3,
    3,0,2,0, 3,0,2,1, 3,0,2,2, 3,0,2,3, 3,0,3,0, 3,0,3,1, 3,0,3,2, 3,0,3,3,
    3,1,0,0, 3,1,0,1, 3,1,0,2, 3,1,0,3, 3,1,1,0, 3,1,1,1, 3,1,1,2, 3,1,1,3,
    3,1,2,0, 3,1,2,1, 3,1,2,2, 3,1,2,3, 3,1,3,0, 3,1,3,1, 3,1,3,2, 3,1,3,3,
    3,2,0,0, 3,2,0,1, 3,2,0,2, 3,2,0,3, 3,2,1,0, 3,2,1,1, 3,2,1,2, 3,2,1,3,
    3,2,2,0, 3,2,2,1, 3,2,2,2, 3,2,2,3, 3,2,3,0, 3,2,3,1, 3,2,3,2, 3,2,3,3,
    3,3,0,0, 3,3,0,1, 3,3,0,2, 3,3,0,3, 3,3,1,0, 3,3,1,1, 3,3,1,2, 3,3,1,3,
    3,3,2,0, 3,3,2,1, 3,3,2,2, 3,3,2,3, 3,3,3,0, 3,3,3,1, 3,3,3,2, 3,3,3,3,
};

/* target window / offsets */
#define BLIT_X_OFFSET 0
#define BLIT_Y_OFFSET 0
#define BLIT_OFFSET   (BLIT_X_OFFSET + (BLIT_Y_OFFSET*SIZEX))
#define BLIT_WIDTH    (160)
#define BLIT_HEIGHT   (152)

#define PSP_FUDGE 0

/* Palette init selector */
void (*palette_init)(DWORD dwRBitMask, DWORD dwGBitMask, DWORD dwBBitMask);

/* ---------------------- Palette ---------------------- */

static void darken_rgb(float *r, float *g, float *b)
{
    static const float luma_r = 0.299f;
    static const float luma_g = 0.587f;
    static const float luma_b = 0.114f;
    float luma = luma_r * (*r) + luma_g * (*g) + luma_b * (*b);
    float dark_factor = 1.0f - ((float)dark_filter_level * 0.01f) * luma;
    if (dark_factor < 0.0f) dark_factor = 0.0f;
    *r *= dark_factor; *g *= dark_factor; *b *= dark_factor;
}

void palette_init16(DWORD dwRBitMask, DWORD dwGBitMask, DWORD dwBBitMask)
{
    char RShiftCount = 0, GShiftCount = 0, BShiftCount = 0;
    char RBitCount = 0, GBitCount = 0, BBitCount = 0;
    int  r,g,b;
    DWORD i;

    i = dwRBitMask; while (!(i&1)) { i >>= 1; RShiftCount++; } while (i&1) { i >>= 1; RBitCount++; }
    i = dwGBitMask; while (!(i&1)) { i >>= 1; GShiftCount++; } while (i&1) { i >>= 1; GBitCount++; }
    i = dwBBitMask; while (!(i&1)) { i >>= 1; BShiftCount++; } while (i&1) { i >>= 1; BBitCount++; }

    switch(m_emuInfo.machine)
    {
        case NGP:
        case NGPC:
            if (dark_filter_level > 0)
            {
                static const float rgb_max     = 15.0f;
                static const float rgb_max_inv = 1.0f / 15.0f;
                float r_float, g_float, b_float;
                int r_final, g_final, b_final;

                for (b=0; b<16; b++)
                for (g=0; g<16; g++)
                for (r=0; r<16; r++)
                {
                    r_float = r * rgb_max_inv;
                    g_float = g * rgb_max_inv;
                    b_float = b * rgb_max_inv;
                    darken_rgb(&r_float, &g_float, &b_float);
                    r_final = ((int)(r_float * rgb_max + 0.5f)) & 0xF;
                    g_final = ((int)(g_float * rgb_max + 0.5f)) & 0xF;
                    b_final = ((int)(b_float * rgb_max + 0.5f)) & 0xF;

                    totalpalette[b*256+g*16+r] =
                        (((b_final<<(BBitCount-4))+(b_final>>(4-(BBitCount-4))))<<BShiftCount) +
                        (((g_final<<(GBitCount-4))+(g_final>>(4-(GBitCount-4))))<<GShiftCount) +
                        (((r_final<<(RBitCount-4))+(r_final>>(4-(RBitCount-4))))<<RShiftCount);
                }
            }
            else
            {
                for (b=0; b<16; b++)
                for (g=0; g<16; g++)
                for (r=0; r<16; r++)
                {
                    totalpalette[b*256+g*16+r] =
                        (((b<<(BBitCount-4))+(b>>(4-(BBitCount-4))))<<BShiftCount) +
                        (((g<<(GBitCount-4))+(g>>(4-(GBitCount-4))))<<GShiftCount) +
                        (((r<<(RBitCount-4))+(r>>(4-(RBitCount-4))))<<RShiftCount);
                }
            }
            break;
    }

    /* Retro-Go's ESP32 display path is native RGB565 big-endian. Convert
     * once here so scaled display output does not byte-swap every pixel. */
    for (i = 0; i < TOTALPALETTE_SIZE; ++i)
        totalpalette[i] = (uint16_t)((totalpalette[i] << 8) | (totalpalette[i] >> 8));
}

void graphicsSetDarkFilterLevel(unsigned filterLevel)
{
    unsigned prev = dark_filter_level;
    dark_filter_level = (filterLevel > 100) ? 100 : filterLevel;
    if (dark_filter_level != prev) {
        palette_init16(RMASK, GMASK, BMASK);
        ngp_palette_dirty = 1;
    }
}

void palette_init8(DWORD dwRBitMask, DWORD dwGBitMask, DWORD dwBBitMask) { (void)dwRBitMask; (void)dwGBitMask; (void)dwBBitMask; }
void pngpalette_init(void) {}

/* ---------------------- Rendu NGP/NGPC ---------------------- */

static const unsigned short bwTable[8] = {
    0x0FFF, 0x0DDD, 0x0BBB, 0x0999, 0x0777, 0x0555, 0x0333, 0x0000
};

/* Sprite compact */
typedef struct {
    unsigned short offset;     /* x offset */
    unsigned short pattern;    /* flags & code*/
    unsigned short tile_index;
    unsigned short pal_index;  /* offset dans palette */
    unsigned char  line;       /* ligne 0..7  */
} SPRITE;

/* Cache tuiles */
typedef struct {
    unsigned short *gbp;
    unsigned char oldScrollX;
    unsigned char *newScrollX;
    unsigned char oldScrollY;
    unsigned char *newScrollY;
    unsigned short *tileBase;
    short   tile[21];
    unsigned short *palettes[21];
    unsigned short *tilept[21];
    unsigned short *palette;
} TILECACHE;

uint16_t *palettes;
static TILECACHE  tCBack, tCFront;

static INLINE void lineClear(TILECACHE *tC, unsigned short col)
{
    for (int i = 0; i < 21 * 8; i++) tC->gbp[i] = col;
}

static INLINE void lineFront(TILECACHE *tC)
{
    unsigned short *gb = tC->gbp;
    for (int i=0;i<21;i++)
    {
        unsigned char a = *(((unsigned char *)tC->tilept[i])+1);
        unsigned char b = *((unsigned char *)tC->tilept[i]);
        const unsigned char *p2;

        if (tC->tile[i]&0x8000)
        {
            p2 = &mypatterns[b*4];
            if (p2[3]) gb[0] = tC->palettes[i][p2[3]];
            if (p2[2]) gb[1] = tC->palettes[i][p2[2]];
            if (p2[1]) gb[2] = tC->palettes[i][p2[1]];
            if (p2[0]) gb[3] = tC->palettes[i][p2[0]];
            p2 = &mypatterns[a*4];
            if (p2[3]) gb[4] = tC->palettes[i][p2[3]];
            if (p2[2]) gb[5] = tC->palettes[i][p2[2]];
            if (p2[1]) gb[6] = tC->palettes[i][p2[1]];
            if (p2[0]) gb[7] = tC->palettes[i][p2[0]];
        }
        else
        {
            p2 = &mypatterns[a*4];
            if (p2[0]) gb[0] = tC->palettes[i][p2[0]];
            if (p2[1]) gb[1] = tC->palettes[i][p2[1]];
            if (p2[2]) gb[2] = tC->palettes[i][p2[2]];
            if (p2[3]) gb[3] = tC->palettes[i][p2[3]];
            p2 = &mypatterns[b*4];
            if (p2[0]) gb[4] = tC->palettes[i][p2[0]];
            if (p2[1]) gb[5] = tC->palettes[i][p2[1]];
            if (p2[2]) gb[6] = tC->palettes[i][p2[2]];
            if (p2[3]) gb[7] = tC->palettes[i][p2[3]];
        }
        if (tC->tile[i]&0x4000) tC->tilept[i]-= 1;
        else                    tC->tilept[i]+= 1;
        gb+= 8;
    }
}

static INLINE void RenderTileCache(TILECACHE *tC, unsigned int bw)
{
    if ((tC->oldScrollX != *tC->newScrollX) ||
        (tC->oldScrollY != *tC->newScrollY) ||
        (((*tC->newScrollY + *scanlineY)&7) == 0))
    {
        tC->gbp = tC->gbp + (tC->oldScrollX&7) - (*tC->newScrollX&7);
        tC->oldScrollX = *tC->newScrollX;
        tC->oldScrollY = *tC->newScrollY;

        unsigned short *temp = tC->tileBase + (((tC->oldScrollY + *scanlineY)&0xf8)<<2);
        for (int i=0;i<21;i++)
        {
            tC->tile[i] = *(temp + (((tC->oldScrollX>>3) + i)&31));
            unsigned char line = (*tC->newScrollY + *scanlineY)&7;
            tC->palettes[i] = (bw)
                ? tC->palette + ((tC->tile[i] & 0x2000) ? 4 : 0)
                : tC->palette + ((tC->tile[i]>>7) & 0x3C);
            tC->tilept[i] = patterns
              + (((tC->tile[i] & 0x01ff) << 3)  // 8 words (16B)
              + (((tC->tile[i] & 0x4000) ? 7 - line : line)));
        }
    }
}

typedef struct {
    uint8_t  x;
    uint8_t  y;
    uint8_t  pal;
    uint8_t  flip;
    uint8_t  pri;
    uint16_t baseTile;
} NGP_ACTIVE_SPRITE;

static NGP_ACTIVE_SPRITE s_active_sprites[64];
static uint8_t s_line_has_sprites[NGPC_SIZEY];
static int s_active_sprite_count = 0;
static uint8_t s_spr_cache_valid = 0;
static uint8_t s_spr_cache_bw = 0;
static uint8_t s_spr_cache_x = 0;
static uint8_t s_spr_cache_y = 0;

static void IRAM_ATTR buildActiveSprites(unsigned int bw, uint8_t sprX, uint8_t sprY)
{
    memset(s_line_has_sprites, 0, sizeof(s_line_has_sprites));
    int count = 0;
    unsigned char prevx = 0, prevy = 0;

    for (unsigned i = 0; i < 64; ++i)
    {
        unsigned short spriteCode = *((unsigned short *)(sprite_table + 4*i));
        if ((spriteCode <= 0x00FF) || ((spriteCode & 0x1800) == 0))
            continue;

        prevx = (spriteCode & 0x0400 ? prevx : 0) + *(sprite_table + 4*i + 2);
        prevy = (spriteCode & 0x0200 ? prevy : 0) + *(sprite_table + 4*i + 3);

        unsigned char x = (unsigned char)(prevx + sprX);
        unsigned char y = (unsigned char)(prevy + sprY);
        if ((x > 167 && x < 249) || (y > 151 && y < 249))
            continue;
        if (y >= 152)
            continue;

        NGP_ACTIVE_SPRITE *dst = &s_active_sprites[count++];
        dst->x        = x;
        dst->y        = y;
        dst->pal      = bw ? (unsigned char)((spriteCode >> 11) & 0x04)
                           : (unsigned char)((sprite_palette_numbers[i] & 0x0F) << 2);
        dst->flip     = (unsigned char)(spriteCode >> 8);
        dst->pri      = (unsigned char)((spriteCode >> 11) & 0x03);
        dst->baseTile = (unsigned short)((spriteCode & 0x01FF) << 3);

        int yEnd = (int)y + 8;
        if (yEnd > 152) yEnd = 152;
        for (int ly = y; ly < yEnd; ++ly)
            s_line_has_sprites[ly] = 1;
    }

    s_active_sprite_count = count;
    s_spr_cache_valid = 1;
    s_spr_cache_bw = (uint8_t)bw;
    s_spr_cache_x = sprX;
    s_spr_cache_y = sprY;
}

void IRAM_ATTR sortSprites(unsigned int bw, uint8_t lineY, uint8_t sprX, uint8_t sprY)
{
    if (lineY == 0 || !s_spr_cache_valid ||
        s_spr_cache_bw != (uint8_t)bw ||
        s_spr_cache_x != sprX || s_spr_cache_y != sprY)
    {
        buildActiveSprites(bw, sprX, sprY);
    }

    mySprPri40->count = 0;
    mySprPri80->count = 0;
    mySprPriC0->count = 0;

    if (!s_line_has_sprites[lineY])
        return;

    const int n = s_active_sprite_count;
    for (int i = 0; i < n; ++i)
    {
        const NGP_ACTIVE_SPRITE *sp = &s_active_sprites[i];
        int dy = (int)lineY - (int)sp->y;
        if ((unsigned int)dy > 7u)
            continue;

        mySprites[i].x    = sp->x;
        mySprites[i].pal  = sp->pal;
        mySprites[i].flip = sp->flip;

        const unsigned short tileLine = (unsigned short)(sp->baseTile + ((sp->flip & 0x40) ? (7 - dy) : dy));

        MYSPRITELINE *dstList;
        if (sp->pri == 3)      dstList = mySprPriC0;
        else if (sp->pri == 2) dstList = mySprPri80;
        else                   dstList = mySprPri40;

        MYSPRITEREF *dst = &dstList->refs[dstList->count++];
        dst->id   = (unsigned char)i;
        dst->tile = tileLine;
    }
}

void IRAM_ATTR drawSprites(uint8_t* draw, MYSPRITEREF *sprites, int count, int x0, int x1)
{
    unsigned int pattern,pix,cnt;
    for (int i=count-1;i>=0;--i)
    {
        pattern = patterns[sprites[i].tile];
        if (pattern==0) continue;

        MYSPRITE *spr = &mySprites[sprites[i].id];
        int cx = (spr->x>248) ? (spr->x-256) : spr->x;
        if (cx+8<=x0 || cx>=x1) continue;

        const uint8_t pal = spr->pal;

        if (cx<x0)
        {
            cnt = 8-(x0-cx);
            if (spr->flip&0x80) {
                pattern>>=((8-cnt)<<1);
                for (cx=x0; pattern; ++cx) {
                    pix = pattern & 0x3;
                    if (pix) draw[cx] = (uint8_t)(pal + pix);
                    pattern>>=2;
                }
            } else {
                pattern &= (0xffff>>((8-cnt)<<1));
                for (cx = x0+cnt-1; pattern; --cx) {
                    pix = pattern & 0x3;
                    if (pix) draw[cx] = (uint8_t)(pal + pix);
                    pattern>>=2;
                }
            }
        }
        else if (cx+7<x1)
        {
            if (spr->flip&0x80) {
                if ((pix = (pattern      ) & 0x3)) draw[cx + 0] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  2) & 0x3)) draw[cx + 1] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  4) & 0x3)) draw[cx + 2] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  6) & 0x3)) draw[cx + 3] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  8) & 0x3)) draw[cx + 4] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 10) & 0x3)) draw[cx + 5] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 12) & 0x3)) draw[cx + 6] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 14) & 0x3)) draw[cx + 7] = (uint8_t)(pal + pix);
            } else {
                if ((pix = (pattern >> 14) & 0x3)) draw[cx + 0] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 12) & 0x3)) draw[cx + 1] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 10) & 0x3)) draw[cx + 2] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  8) & 0x3)) draw[cx + 3] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  6) & 0x3)) draw[cx + 4] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  4) & 0x3)) draw[cx + 5] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  2) & 0x3)) draw[cx + 6] = (uint8_t)(pal + pix);
                if ((pix = (pattern      ) & 0x3)) draw[cx + 7] = (uint8_t)(pal + pix);
            }
        }
        else
        {
            cnt = x1-cx;
            if (spr->flip&0x80) {
                pattern &= (0xffff>>((8-cnt)<<1));
                for (; pattern; ++cx) {
                    pix = pattern & 0x3;
                    if (pix) draw[cx] = (uint8_t)(pal + pix);
                    pattern>>=2;
                }
            } else {
                pattern>>=((8-cnt)<<1);
                for (cx+=cnt-1; pattern; --cx) {
                    pix = pattern & 0x3;
                    if (pix) draw[cx] = (uint8_t)(pal + pix);
                    pattern>>=2;
                }
            }
        }
    }
}

void IRAM_ATTR drawScrollPlane(uint8_t* draw,
                     unsigned short* tile_table,int scrpal,
                     unsigned char dx,unsigned char dy,
                     int x0,int x1,unsigned int bw)
{
    unsigned short*tiles;
    uint8_t pal;
    unsigned int pattern;
    unsigned int j,count,pix,idy,tile;
    int i,x2;

    dx+=x0;
    tiles = tile_table+((dy>>3)<<5)+(dx>>3);

    count = 8-(dx&0x7);
    dx &= 0xf8;
    dy &= 0x7;
    idy = 7-dy;

    i = x0;

    if (count<8)
    {
        tile = *(tiles++);
        pattern = patterns[(((tile&0x1ff))<<3) + (tile&0x4000 ? idy:dy)];
        if (pattern)
        {
            pal = (uint8_t)(scrpal + (bw ? (tile&0x2000 ? 4 : 0) : ((tile>>7)&0x3c)));
            if (tile&0x8000)
            {
                pattern>>=((8-count)<<1);
                for (j=i;pattern;++j) { pix = pattern & 0x3; if (pix) draw[j] = (uint8_t)(pal + pix); pattern>>=2; }
            }
            else
            {
                pattern &= (0xffff>>((8-count)<<1));
                for (j=i+count-1;pattern;--j) { pix = pattern & 0x3; if (pix) draw[j] = (uint8_t)(pal + pix); pattern>>=2; }
            }
        }
        i+=count;
        dx+=8;
        if (dx==0) tiles-=32;
    }

    x2 = i+((x1-i)&0xf8);

    for (;i<x2;i+=8)
    {
        tile = *(tiles++);
        pattern = patterns[(((tile&0x1ff))<<3) + (tile&0x4000 ? idy:dy)];
        if (pattern)
        {
            pal = (uint8_t)(scrpal + (bw ? (tile&0x2000 ? 4 : 0) : ((tile>>7)&0x3c)));
            if (tile&0x8000)
            {
                if ((pix = (pattern      ) & 0x3)) draw[i + 0] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  2) & 0x3)) draw[i + 1] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  4) & 0x3)) draw[i + 2] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  6) & 0x3)) draw[i + 3] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  8) & 0x3)) draw[i + 4] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 10) & 0x3)) draw[i + 5] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 12) & 0x3)) draw[i + 6] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 14) & 0x3)) draw[i + 7] = (uint8_t)(pal + pix);
            }
            else
            {
                if ((pix = (pattern >> 14) & 0x3)) draw[i + 0] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 12) & 0x3)) draw[i + 1] = (uint8_t)(pal + pix);
                if ((pix = (pattern >> 10) & 0x3)) draw[i + 2] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  8) & 0x3)) draw[i + 3] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  6) & 0x3)) draw[i + 4] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  4) & 0x3)) draw[i + 5] = (uint8_t)(pal + pix);
                if ((pix = (pattern >>  2) & 0x3)) draw[i + 6] = (uint8_t)(pal + pix);
                if ((pix = (pattern      ) & 0x3)) draw[i + 7] = (uint8_t)(pal + pix);
            }
        }
        dx+=8;
        if (dx==0) tiles-=32;
    }

    if (x2!=x1)
    {
        count = x1-x2;
        tile = *(tiles++);
        pattern = patterns[(((tile&0x1ff))<<3) + (tile&0x4000 ? idy:dy)];
        if (pattern)
        {
            pal = (uint8_t)(scrpal + (bw ? (tile&0x2000 ? 4 : 0) : ((tile>>7)&0x3c)));
            if (tile&0x8000)
            {
                pattern &= (0xffff>>((8-count)<<1));
                for (j=i;pattern;++j) { pix = pattern & 0x3; if (pix) draw[j] = (uint8_t)(pal + pix); pattern>>=2; }
            }
            else
            {
                pattern>>=((8-count)<<1);
                for (j=i+count-1;pattern;--j) { pix = pattern & 0x3; if (pix) draw[j] = (uint8_t)(pal + pix); pattern>>=2; }
            }
        }
    }
}

/* ---------------------- Blit / Frame ---------------------- */

static void graphicsBlitInit(void)
{
    /* back */
    tCBack.gbp   = NULL;
    tCBack.newScrollX = scrollBackX;
    tCBack.newScrollY = scrollBackY;
    tCBack.tileBase   = tile_table_back;
    tCBack.palette    = &palettes[16*4+16*4];

    /* front */
    tCFront.gbp   = NULL;
    tCFront.newScrollX = scrollFrontX;
    tCFront.newScrollY = scrollFrontY;
    tCFront.tileBase   = tile_table_front;
    tCFront.palette    = &palettes[16*4];

    /* force recalculations for first line */
    tCBack.oldScrollX  = *tCBack.newScrollX;
    tCBack.oldScrollY  = *tCBack.newScrollY+1;
    tCFront.oldScrollX = *tCFront.newScrollX;
    tCFront.oldScrollY = *tCFront.newScrollY+1;
}

static inline uint16_t bg_color()
{
  if (m_emuInfo.machine == NGP) return 0xFFFF;       // blanc
  if (palette_table) return palette_table[0];        // NGPC couleur 0
  return 0x0000;                                     // fallback noir
}

static inline uint8_t ngpc_ifr(void) {
    return tlcsMemReadB(0x00008010);
}

static inline void fill8_fast(uint8_t* __restrict dst, uint8_t v, int count)
{
    if (count <= 0) return;
    while (count > 0 && ((uintptr_t)dst & 3)) {
        *dst++ = v;
        count--;
    }
    uint32_t vvvv = (uint32_t)v * 0x01010101u;
    uint32_t* __restrict d32 = (uint32_t*)dst;
    while (count >= 4) { *d32++ = vvvv; count -= 4; }
    dst = (uint8_t*)d32;
    while (count-- > 0) { *dst++ = v; }
}

static inline void refresh_my_palettes(int is_bw)
{
    const uint16_t neg_mask = (oowSelect && (*oowSelect & 0x80)) ? 0x0FFFu : 0u;
    if (is_bw) {
        for (int i = 0; i < 4; ++i) {
            myPalettes[i]       = NGPC_TO_SDL16(bwTable[bw_palette_table[i]      & 0x07] ^ neg_mask);
            myPalettes[4 + i]   = NGPC_TO_SDL16(bwTable[bw_palette_table[4  + i] & 0x07] ^ neg_mask);
            myPalettes[64 + i]  = NGPC_TO_SDL16(bwTable[bw_palette_table[8  + i] & 0x07] ^ neg_mask);
            myPalettes[68 + i]  = NGPC_TO_SDL16(bwTable[bw_palette_table[12 + i] & 0x07] ^ neg_mask);
            myPalettes[128 + i] = NGPC_TO_SDL16(bwTable[bw_palette_table[16 + i] & 0x07] ^ neg_mask);
            myPalettes[132 + i] = NGPC_TO_SDL16(bwTable[bw_palette_table[20 + i] & 0x07] ^ neg_mask);
        }
    } else if (palette_table) {
        for (int i = 0; i < 192; ++i)
            myPalettes[i] = NGPC_TO_SDL16(palette_table[i] ^ neg_mask);
    }
    for (int i = 0; i < 8; ++i) {
        myPalettes[192 + i] = bgTable ? NGPC_TO_SDL16(bgTable[i] ^ neg_mask) : 0;
        myPalettes[200 + i] = oowTable ? NGPC_TO_SDL16(oowTable[i] ^ neg_mask) : 0;
    }
    myPalettes[208] = NGPC_TO_SDL16(bwTable[0] ^ neg_mask);
    myPalettes[209] = 0;
    s_palette_ver++;
    ngp_palette_dirty = 0;
}

void graphics_sync_surface_palette(uint16_t *dst_palette, uint32_t *dst_ver)
{
    if (!dst_palette || !myPalettes)
        return;
    if (ngp_palette_dirty)
        refresh_my_palettes(m_emuInfo.machine == NGP);
    if (!dst_ver || *dst_ver != s_palette_ver) {
        memcpy(dst_palette, myPalettes, 210 * sizeof(uint16_t));
        if (dst_ver)
            *dst_ver = s_palette_ver;
    }
}

#ifdef ESP_PLATFORM
static void IRAM_ATTR render_scanline_snap(const ngp_scanline_snap_t *s)
{
    if (s->y == 0)
        s_spr_cache_valid = 0;

    uint8_t * __restrict draw = &drawBuffer[(size_t)s->y * 160];
    if (s->win_empty) {
        fill8_fast(draw, s->oow_idx, 160);
        return;
    }

    const int x0 = s->x0;
    const int x1 = s->x1;
    if (x0 > 0) fill8_fast(draw, s->oow_idx, x0);
    const int mid = x1 - x0;
    if (mid > 0) fill8_fast(draw + x0, s->bg_idx, mid);
    const int right = 160 - x1;
    if (right > 0) fill8_fast(draw + x1, s->oow_idx, right);

    sortSprites(s->is_bw, s->y, s->sprX, s->sprY);
    if (mySprPri40->count)
        drawSprites(draw, mySprPri40->refs, mySprPri40->count, x0, x1);

    if (s->frame1 & 0x80) {
        drawScrollPlane(draw, tile_table_front, 64,  s->sfX, s->sfY, x0, x1, s->is_bw);
        if (mySprPri80->count)
            drawSprites(draw, mySprPri80->refs, mySprPri80->count, x0, x1);
        drawScrollPlane(draw, tile_table_back,  128, s->sbX, s->sbY, x0, x1, s->is_bw);
    } else {
        drawScrollPlane(draw, tile_table_back,  128, s->sbX, s->sbY, x0, x1, s->is_bw);
        if (mySprPri80->count)
            drawSprites(draw, mySprPri80->refs, mySprPri80->count, x0, x1);
        drawScrollPlane(draw, tile_table_front, 64,  s->sfX, s->sfY, x0, x1, s->is_bw);
    }

    if (mySprPriC0->count)
        drawSprites(draw, mySprPriC0->refs, mySprPriC0->count, x0, x1);
}

static void IRAM_ATTR gfx_render_task(void *arg)
{
    (void)arg;
    rg_task_msg_t msg;
    s_gfx_task_running = true;

    while (rg_task_receive(&msg, -1)) {
        if (msg.type == RG_TASK_MSG_STOP)
            break;

        const int packed = msg.dataInt;
        const int start_y = (packed >> 8) & 0xFF;
        const int count = packed & 0xFF;
        const bool notify_sync = (packed & NGP_GFX_MSG_SYNC_BIT) != 0;

        for (int i = 0; i < count; ++i)
            render_scanline_snap(&s_line_snaps[start_y + i]);

        if (notify_sync && s_gfx_done_sem)
            xSemaphoreGive(s_gfx_done_sem);
    }

    s_gfx_task_running = false;
}

static inline void gfx_flush_batch(bool wait_sync)
{
    if (!s_gfx_task)
        return;

    if (s_gfx_batch_count > 0) {
        rg_task_msg_t msg = {};
        msg.dataInt = (s_gfx_batch_start << 8) | s_gfx_batch_count | (wait_sync ? NGP_GFX_MSG_SYNC_BIT : 0);
        rg_task_send(s_gfx_task, &msg, -1);
        s_gfx_batch_start += s_gfx_batch_count;
        s_gfx_batch_count = 0;
        s_gfx_frame_active = true;
    } else if (wait_sync && s_gfx_frame_active) {
        rg_task_msg_t msg = {};
        msg.dataInt = NGP_GFX_MSG_SYNC_BIT;
        rg_task_send(s_gfx_task, &msg, -1);
    }

    if (wait_sync && s_gfx_frame_active) {
        xSemaphoreTake(s_gfx_done_sem, portMAX_DELAY);
        s_gfx_frame_active = false;
    }
}

void graphics_start_task(void)
{
    if (s_gfx_task)
        return;
    if (!s_gfx_done_sem)
        s_gfx_done_sem = xSemaphoreCreateBinary();
    if (!s_gfx_done_sem)
        return;
    s_gfx_task = rg_task_create("ngp_gfx", gfx_render_task, NULL, 2048, 24, RG_TASK_PRIORITY_3, 1);
    if (s_gfx_task) {
        while (!s_gfx_task_running)
            rg_task_delay(1);
    }
}

void graphics_sync_frame(void)
{
    if (!s_gfx_task)
        return;
    if (s_gfx_frame_active || s_gfx_batch_count > 0) {
        gfx_flush_batch(true);
    }
    s_gfx_batch_start = 0;
    s_gfx_batch_count = 0;
}

void graphics_stop_task(void)
{
    if (!s_gfx_task)
        return;
    graphics_sync_frame();
    rg_task_msg_t stop_msg = {};
    stop_msg.type = RG_TASK_MSG_STOP;
    rg_task_send(s_gfx_task, &stop_msg, -1);
    while (s_gfx_task_running)
        rg_task_delay(1);
    s_gfx_task = NULL;
    if (s_gfx_done_sem) {
        vSemaphoreDelete(s_gfx_done_sem);
        s_gfx_done_sem = NULL;
    }
}
#else
void graphics_start_task(void) {}
void graphics_stop_task(void) {}
void graphics_sync_frame(void) {}
#endif

void IRAM_ATTR myGraphicsBlitLine(unsigned char render)
{
    if (!scanlineY) {
        static unsigned char dummy = 0;
        scanlineY = &dummy;
    }

    const uint8_t y = *scanlineY;

    // zone visible
    if (y < 152) {
        if (render) {
            // cache registres
            const int is_bw   = (m_emuInfo.machine == NGP);

            const int wnd_tlx = *wndTopLeftX;
            const int wnd_w   = *wndSizeX;
            const int wnd_tly = *wndTopLeftY;
            const int wnd_h   = *wndSizeY;

            // clip horizontal
            int x0 = wnd_tlx;
            int x1 = wnd_tlx + wnd_w;
            if (x0 < 0)    x0 = 0;
            if (x1 > 160)  x1 = 160;

            // window vide ?
            const int win_empty =
                (wnd_w == 0) | (wnd_h == 0) |
                (y < (uint8_t)wnd_tly) |
                (y > (uint8_t)(wnd_tly + wnd_h));

            // couleurs OOW + fond (palette indices)
            const uint8_t oow_idx = oowTable ? (uint8_t)(200 + (*oowSelect & 0x07)) : 209;

            uint8_t bg_idx;
            const uint8_t bgsel = *bgSelect;
            if ((bgsel & 0xC0) == 0x80) {
                bg_idx = bgTable ? (uint8_t)(192 + (bgsel & 0x07)) : 209;
            } else if (is_bw) {
                bg_idx = 208;
            } else {
                bg_idx = palette_table ? 0 : 209;
            }

            if (ngp_palette_dirty)
                refresh_my_palettes(is_bw);

#ifdef ESP_PLATFORM
            if (s_gfx_task) {
                if (y == 0) {
                    s_gfx_batch_start = 0;
                    s_gfx_batch_count = 0;
                    s_gfx_frame_active = false;
                }

                ngp_scanline_snap_t *s = &s_line_snaps[y];
                s->oow_idx   = oow_idx;
                s->bg_idx    = bg_idx;
                s->y         = y;
                s->x0        = (uint8_t)x0;
                s->x1        = (uint8_t)x1;
                s->win_empty = (uint8_t)win_empty;
                s->is_bw     = (uint8_t)is_bw;
                if (!win_empty) {
                    s->frame1 = *frame1Pri;
                    s->sfX    = *scrollFrontX;
                    s->sfY    = (uint8_t)(*scrollFrontY + y);
                    s->sbX    = *scrollBackX;
                    s->sbY    = (uint8_t)(*scrollBackY + y);
                    s->sprX   = *scrollSpriteX;
                    s->sprY   = *scrollSpriteY;
                }

                if (s_gfx_batch_count == 0)
                    s_gfx_batch_start = y;
                s_gfx_batch_count++;

                if (s_gfx_batch_count >= NGP_GFX_BATCH_LINES || y == 151u) {
                    gfx_flush_batch(false);
                }
            } else
#endif
            {
                // Synchronous Core 0 fallback
                uint8_t* __restrict draw = &drawBuffer[(size_t)y * 160];

                if (win_empty) {
                    fill8_fast(draw, oow_idx, 160);
                } else {
                    if (x0 > 0) fill8_fast(draw, oow_idx, x0);
                    const int mid = x1 - x0;
                    if (mid > 0) fill8_fast(draw + x0, bg_idx, mid);
                    const int right = 160 - x1;
                    if (right > 0) fill8_fast(draw + x1, oow_idx, right);
                }

                if (!win_empty) {
                    sortSprites(is_bw, y, *scrollSpriteX, *scrollSpriteY);
                    drawSprites(draw, mySprPri40->refs, mySprPri40->count, x0, x1);

                    const uint8_t frame1 = *frame1Pri;
                    const uint8_t sfX = *scrollFrontX, sfY = (uint8_t)(*scrollFrontY + y);
                    const uint8_t sbX = *scrollBackX,  sbY = (uint8_t)(*scrollBackY  + y);

                    if (frame1 & 0x80) {
                        drawScrollPlane(draw, tile_table_front,  64,  sfX, sfY, x0, x1, is_bw);
                        drawSprites(draw, mySprPri80->refs, mySprPri80->count, x0, x1);
                        drawScrollPlane(draw, tile_table_back,   128, sbX, sbY, x0, x1, is_bw);
                    } else {
                        drawScrollPlane(draw, tile_table_back,   128, sbX, sbY, x0, x1, is_bw);
                        drawSprites(draw, mySprPri80->refs, mySprPri80->count, x0, x1);
                        drawScrollPlane(draw, tile_table_front,  64,  sfX, sfY, x0, x1, is_bw);
                    }

                    drawSprites(draw, mySprPriC0->refs, mySprPriC0->count, x0, x1);
                }
            }
        }

        // fin zone visible
        if (y == 151u) {
            const uint8_t ifr = tlcsMemReadB(0x00008010);
            tlcsMemWriteB(0x00008010, (uint8_t)(ifr | 0x40));
            // graphics_paint(render);
            g_frame_ready = 1;
        }

        *scanlineY = (uint8_t)(y + 1);
        return;
    }

    if (y >= (uint8_t)finscan) {
        const uint8_t ifr = tlcsMemReadB(0x00008010);
        tlcsMemWriteB(0x00008010, (uint8_t)(ifr & (uint8_t)~0x40));
        *scanlineY = 0;
    } else {
        *scanlineY = (uint8_t)(y + 1);
    }
}

BOOL graphics_init(void)
{
    if (!mySprPriBlock) {
        mySprPriBlock = calloc(3, sizeof(MYSPRITELINE));
        if (!mySprPriBlock) return FALSE;

        mySprPri40 = &mySprPriBlock[0];
        mySprPri80 = &mySprPriBlock[1];
        mySprPriC0 = &mySprPriBlock[2];
    }

    if (!totalpalette) {
        totalpalette = calloc(TOTALPALETTE_SIZE, sizeof(uint16_t));
    }

    if (!myPalettes) {
        myPalettes = calloc(256, sizeof(uint16_t));
    }

    if (palettes == NULL) {
        palettes = calloc(192, sizeof(uint16_t));
    }

    if (!mySprites) {
        mySprites = calloc(64, sizeof(MYSPRITE));
    }

#ifdef __LIBRETRO__
    palette_init = palette_init16;
    palette_init(RMASK, GMASK, BMASK);
    drawBuffer = (unsigned char*)screen->pixels;
#else
    dbg_print("in graphics_init\n");

    palette_init = palette_init16;
    palette_init(0xF800, 0x07E0, 0x001F);
#endif
    if (!scanlineY) {
        scanlineY = (unsigned char*) get_address(0x00008009);
        if (!scanlineY) {
            static unsigned char dummy = 0;
            scanlineY = &dummy;
            printf("[SAFE INIT] scanlineY not mapped yet -> using dummy\n");
        }
    }


    switch(m_emuInfo.machine)
    {
        case NGP:
            bgTable  = (unsigned short *)bwTable;
            oowTable = (unsigned short *)bwTable;
            graphicsBlitInit();
            *scanlineY = 0;
            break;
        case NGPC:
            bgTable  = (unsigned short *)get_address(0x000083E0);
            oowTable = (unsigned short *)get_address(0x000083F0);
            graphicsBlitInit();
            *scanlineY = 0;
            break;
    }

    ngp_palette_dirty = 1;
    s_spr_cache_valid = 0;
    return TRUE;
}
