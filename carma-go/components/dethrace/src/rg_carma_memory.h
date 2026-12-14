#pragma once

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include <stdbool.h>

extern bool carma_compact_assets;
#define CARMA_COLD_BSS EXT_RAM_BSS_ATTR
// Dethrace runs its model loaders and race simulation on one task.
#define CARMA_SCRATCH static EXT_RAM_BSS_ATTR
#else
#define CARMA_COLD_BSS
#define CARMA_SCRATCH
#endif

#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32 && CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
#define CARMA_ESP32_PSRAM_BSS EXT_RAM_BSS_ATTR
#else
#define CARMA_ESP32_PSRAM_BSS
#endif
