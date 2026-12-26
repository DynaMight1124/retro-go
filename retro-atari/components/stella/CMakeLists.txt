file(GLOB CORE_SRCS "emucore/*.cpp")

set(COMPONENT_SRCS
    "StellaDS.cpp"
    "savestate.cpp"
    ${CORE_SRCS}
)

set(COMPONENT_PRIV_INCLUDEDIRS ". emucore")
set(COMPONENT_REQUIRES "retro-go")

register_component()

rg_setup_compile_options()

# Keep M6502Low.cpp compact (-Os) to save flash and keep execute_* + TIA
# fitting inside original ESP32's 32KB unified flash cache.
set_source_files_properties("emucore/M6502Low.cpp" PROPERTIES COMPILE_OPTIONS "-Os")
