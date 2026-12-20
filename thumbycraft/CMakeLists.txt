cmake_minimum_required(VERSION 3.5)
set(COMPONENTS "main retro-go thumbycraft")
set(RG_ENABLE_NETWORKING 0)

# EASILY ADJUSTABLE RESOLUTION AND HUD SCALE
# Default is 128x128 (matches original device resolution).
# Scaling is handled by Retro-Go to fill the screen.
set(CRAFT_RESOLUTION_W 128)
set(CRAFT_RESOLUTION_H 128)
set(CRAFT_HUD_SCALE_VAL 1)

# World window size and draw distance are configured per chip family in
# components/thumbycraft/CMakeLists.txt (where IDF_TARGET is resolved):
#   - esp32:   24x64x24 window, 22-block draw distance (fits 60 KB SRAM block)
#   - esp32s3: 32x64x32 window, 30-block draw distance (fits 72 KB SRAM block)
#   - esp32p4: 64x64x64 window, 60-block draw distance (upstream defaults)
add_compile_definitions(
    CRAFT_FB_W=${CRAFT_RESOLUTION_W}
    CRAFT_FB_H=${CRAFT_RESOLUTION_H}
    CRAFT_HUD_SCALE=${CRAFT_HUD_SCALE_VAL}
    # Cache the screen-space ray length by symmetric pixel coordinate.
    # This removes one sqrtf helper call for almost every solid pixel.
    CRAFT_RAYLEN_LUT=1
)

# Force ignore warnings-as-errors and enable fast-math optimizations for thumbycraft compilation
add_compile_options(-ffast-math -Wno-error -Wno-misleading-indentation -Wno-comment)

include(../base.cmake)
project(thumbycraft)
