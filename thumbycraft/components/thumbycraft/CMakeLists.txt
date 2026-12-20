set(COMPONENT_SRCDIRS "src" "rg")
set(COMPONENT_ADD_INCLUDEDIRS "src" "rg" "device")
set(COMPONENT_REQUIRES "retro-go")

register_component()

# Optimization flags for standard Retro-Go components
rg_setup_compile_options()

target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -ffast-math -Wno-error -Wno-format-truncation -Wno-switch -Wno-error=switch)
target_compile_definitions(${COMPONENT_LIB} PRIVATE -DCRAFT_TEXTURES_BAKED=1)

# World window size and raycaster reach per chip family.
# - esp32:   ~60 KB largest contiguous internal SRAM block -> 24x64x24 (36 KB blocks + 9 KB lightmap)
# - esp32s3: ~72 KB largest contiguous internal SRAM block -> 32x64x32 (64 KB blocks + 16 KB lightmap)
# - esp32p4: 768 KB internal SRAM -> 64x64x64 (256 KB blocks + 64 KB lightmap, upstream defaults)
if(IDF_TARGET STREQUAL "esp32")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        CRAFT_WORLD_X=24
        CRAFT_WORLD_Y=64
        CRAFT_WORLD_Z=24
        CRAFT_MAX_STEPS=40
        CRAFT_MAX_DIST=22.0f
        CRAFT_MAX_DIST_FOR_ZBUF=22.0f
    )
elseif(IDF_TARGET STREQUAL "esp32s3")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        CRAFT_WORLD_X=32
        CRAFT_WORLD_Y=64
        CRAFT_WORLD_Z=32
        CRAFT_MAX_STEPS=48
        CRAFT_MAX_DIST=30.0f
        CRAFT_MAX_DIST_FOR_ZBUF=30.0f
    )
else()
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        CRAFT_WORLD_X=64
        CRAFT_WORLD_Y=64
        CRAFT_WORLD_Z=64
        CRAFT_MAX_STEPS=64
        CRAFT_MAX_DIST=60.0f
        CRAFT_MAX_DIST_FOR_ZBUF=60.0f
    )
endif()
