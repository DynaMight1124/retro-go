cmake_minimum_required(VERSION 3.5)
set(COMPONENTS "main retro-go pcsx_rearmed")
set(RG_ENABLE_NETWORKING 0)
include(../base.cmake)

# Keep the cache experiment local to this app. Use a separate generated
# config so an existing sdkconfig cannot mask the cache choice, and the
# original config remains available for an A/B build.
option(PCSX_P4_L2_256 "Use 256 KiB L2 for PCSX on P4" ON)
if(IDF_TARGET STREQUAL "esp32p4" AND PCSX_P4_L2_256 AND NOT SDKCONFIG)
    if(EXISTS "${sdkconfig}")
        set(SDKCONFIG_DEFAULTS "${sdkconfig}")
    elseif(NOT SDKCONFIG_DEFAULTS)
        set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS}")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.p4-cache")
    # A changed overlay needs a fresh generated config on incremental builds.
    file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.p4-cache" cache_hash)
    string(SUBSTRING "${cache_hash}" 0 8 cache_id)
    set(sdkconfig "${CMAKE_BINARY_DIR}/sdkconfig.pcsx-p4-${cache_id}")
endif()
project(pcsx_rearmed)
