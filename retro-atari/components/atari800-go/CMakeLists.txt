set(COMPONENT_SRCS
    "retrogo/platform_rg.c"
    "libretro/carts_hash.c"
    "atari800/src/afile.c"
    "atari800/src/antic.c"
    "atari800/src/artifact.c"
    "atari800/src/atari.c"
    "atari800/src/binload.c"
    "atari800/src/cartridge.c"
    "atari800/src/cartridge_info.c"
    "atari800/src/cassette.c"
    "atari800/src/cfg.c"
    "atari800/src/colours.c"
    "atari800/src/colours_external.c"
    "atari800/src/colours_ntsc.c"
    "atari800/src/colours_pal.c"
    "atari800/src/compfile.c"
    "atari800/src/cpu.c"
    "atari800/src/crc32.c"
    "atari800/src/devices.c"
    "atari800/src/esc.c"
    "atari800/src/gtia.c"
    "atari800/src/img_tape.c"
    "atari800/src/input.c"
    "atari800/src/memory.c"
    "atari800/src/pbi.c"
    "atari800/src/pia.c"
    "atari800/src/pokey.c"
    "atari800/src/pokeysnd.c"
    "atari800/src/rtime.c"
    "atari800/src/screen.c"
    "atari800/src/sio.c"
    "atari800/src/statesav.c"
    "atari800/src/sysrom.c"
    "atari800/src/util.c"
    "atari800/src/roms/altirraos_xl.c"
    "atari800/src/roms/altirraos_800.c"
    "atari800/src/roms/altirra_basic.c"
    "atari800/src/roms/altirra_5200_os.c"
    "atari800/src/roms/altirra_5200_charset.c"
)

# retrogo/ MUST come first so #include "config.h" resolves to retrogo/config.h
set(COMPONENT_PRIV_INCLUDEDIRS
    "retrogo"
    "atari800/src"
    "libretro"
)

set(COMPONENT_REQUIRES "retro-go")

register_component()

rg_setup_compile_options(
    -O3
    -Wno-error=format
    -Wno-sign-compare
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -Wno-implicit-fallthrough
    -Wno-format-truncation
    -Wno-stringop-truncation
    -Wno-maybe-uninitialized
)

# Keep cpu.c compact (-Os) on original ESP32 to reduce 32KB unified flash-cache thrashing
if(CONFIG_IDF_TARGET_ESP32)
    set_source_files_properties("atari800/src/cpu.c" PROPERTIES COMPILE_OPTIONS "-Os")
endif()
