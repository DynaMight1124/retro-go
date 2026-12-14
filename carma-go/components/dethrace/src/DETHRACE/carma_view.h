#pragma once

#include <stdint.h>
#include <string.h>

// Expand the centred 256x160 indexed scene into its own 320x200 back buffer.
// Work towards the centre so no unread row is overwritten. Stage a single
// source row because the middle rows overlap their destinations.
static inline void CarmaExpandRaceView(uint8_t *pixels, int stride)
{
    uint8_t row[256];
    for (int i = 0; i < 200; ++i) {
        int y = i < 100 ? i : 299 - i;
        int source_y = 20 + (4 * y + 2) / 5;
        uint8_t *dst = pixels + y * stride;
        const uint8_t *src = pixels + source_y * stride + 32;
        if (source_y == y) {
            memcpy(row, src, sizeof(row));
            src = row;
        }
        for (int x = 0; x < 256; x += 4, dst += 5) {
            dst[0] = src[x];
            dst[1] = src[x + 1];
            dst[2] = dst[3] = src[x + 2];
            dst[4] = src[x + 3];
        }
    }
}
