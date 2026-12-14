#pragma once

#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#endif

/* Keep the P4's internal heap available for task stacks and DMA. Only
 * use this for ordinary byte buffers that can be released with free(). */
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(CONFIG_SPIRAM)
#define PCSX_COLD_BSS EXT_RAM_BSS_ATTR
#else
#define PCSX_COLD_BSS
#endif

static inline void *pcsx_cold_alloc(size_t bytes)
{
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(CONFIG_SPIRAM)
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
        return p;
#endif
    return malloc(bytes);
}
