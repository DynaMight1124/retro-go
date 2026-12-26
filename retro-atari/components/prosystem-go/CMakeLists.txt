set(COMPONENT_SRCS
    "core/Bios.c"
    "core/BupChip.c"
    "core/Cartridge.c"
    "core/Database.c"
    "core/Hash.c"
    "core/Maria.c"
    "core/Memory.c"
    "core/Palette.c"
    "core/Pokey.c"
    "core/ProSystem.c"
    "core/Region.c"
    "core/Riot.c"
    "core/Sally.c"
    "core/Tia.c"
    "bupboop/coretone/channel.c"
    "bupboop/coretone/coretone.c"
    "bupboop/coretone/music.c"
    "bupboop/coretone/sample.c"
)

set(COMPONENT_PRIV_INCLUDEDIRS
    "."
    "core"
    "bupboop/coretone"
)

set(COMPONENT_REQUIRES "retro-go")

register_component()

rg_setup_compile_options(
    -O2
    -Wno-error=format
    -Wno-sign-compare
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-unused-parameter
    -Wno-missing-field-initializers
)
