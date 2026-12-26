set(COMPONENT_SRCDIRS ".")
set(COMPONENT_ADD_INCLUDEDIRS ".")
set(COMPONENT_PRIV_REQUIRES "atari800-go" "prosystem-go" "stella")
register_component()
rg_setup_compile_options()

# Isolate each core's internal headers to its own adapter translation unit
# (avoids case-insensitive header collisions on Windows, e.g. memory.h vs Memory.h)
set_source_files_properties(main_atari800.c PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}/../components/atari800-go/retrogo;${CMAKE_CURRENT_LIST_DIR}/../components/atari800-go/atari800/src;${CMAKE_CURRENT_LIST_DIR}/../components/atari800-go/libretro")
set_source_files_properties(main_prosystem.c PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}/../components/prosystem-go;${CMAKE_CURRENT_LIST_DIR}/../components/prosystem-go/core;${CMAKE_CURRENT_LIST_DIR}/../components/prosystem-go/bupboop/coretone")
set_source_files_properties(main_stella.cpp PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}/../components/stella;${CMAKE_CURRENT_LIST_DIR}/../components/stella/emucore")
