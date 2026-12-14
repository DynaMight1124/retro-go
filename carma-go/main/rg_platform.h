#pragma once

#include <stdbool.h>
#include "harness/hooks.h"

extern const tPlatform_bootstrap carma_retro_go_platform;
bool carma_screenshot(const char *filename, int width, int height);
void carma_display_event(int event, void *data);
