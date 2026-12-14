cmake_minimum_required(VERSION 3.20)

if(ESP_PLATFORM OR CMAKE_SCRIPT_MODE_FILE)
    idf_component_register(REQUIRES retro-go lwip)

    set(brender_source "${CMAKE_CURRENT_SOURCE_DIR}/lib/BRender-v1.3.2")
    if(NOT EXISTS "${brender_source}/CMakeLists.txt")
        message(FATAL_ERROR "Initialize the Dethrace BRender submodule before building carma-go.")
    endif()

    # Build only the renderer libraries needed by a Retro-Go display backend.
    add_compile_definitions(BR_ENDIAN_BIG=0 BR_ENDIAN_LITTLE=1)
    # Match Retro-Go's PSRAM cache workaround for the original ESP32.
    if(IDF_TARGET STREQUAL "esp32")
        add_compile_options(-mfix-esp32-psram-cache-issue -mfix-esp32-psram-cache-strategy=memw)
    endif()
    # Vendored C89 implementation uses partial aggregate initializers, legacy
    # callback casts, and build-variant declarations. Scope diagnostics to this
    # component and retain the default warning policy for Retro-Go and the app.
    add_compile_options(-fno-strict-aliasing -Wno-missing-field-initializers -Wno-parentheses
                        -Wno-cast-function-type -Wno-unused-variable
                        -Wno-unused-function -Wno-unused-but-set-variable
                        -Wno-maybe-uninitialized -Wno-missing-braces
                        -Wno-strict-aliasing -Wno-comment -Wno-discarded-qualifiers
                        -Wno-unused-const-variable -Wno-unused-label
                        -Wno-misleading-indentation -Wno-empty-body -Wno-type-limits
                        -Wno-char-subscripts -Wno-enum-compare -Wno-pointer-sign
                        -Wno-switch -Wno-unknown-pragmas -Wno-unused-value
                        -Wno-absolute-value -Wno-implicit-fallthrough)
    add_subdirectory("${brender_source}/core")
    target_sources(host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/rg_brender_host.c")
    add_library(BRender::DDI ALIAS brender-ddi)
    add_subdirectory("${brender_source}/x86emu")
    add_subdirectory("${brender_source}/drivers/softrend")
    target_include_directories(softrend PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/DETHRACE")
    target_compile_options(softrend PRIVATE -Wno-error=unused-label)
    add_subdirectory("${brender_source}/drivers/pentprim")
    target_include_directories(pentprim PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/DETHRACE")
    target_compile_options(pentprim PRIVATE -Wno-error=comment -Wno-error=unused-label
                                            -Wno-error=unused-const-variable)
    add_subdirectory("${brender_source}/drivers/virtual_fb")
    target_compile_options(virtual_fb PRIVATE -Wno-error=unused-const-variable)
    # Give ESP-IDF's linker generator archive targets. Include BRender's
    # object libraries as sources so it doesn't try to open them as archives.
    get_directory_property(brender_objects DIRECTORY "${brender_source}/core"
                           DEFINITION BRENDER_OBJECTS)
    target_sources(brender PRIVATE ${brender_objects})
    set_property(TARGET brender PROPERTY LINK_LIBRARIES "")
    set_property(TARGET brender PROPERTY INTERFACE_LINK_LIBRARIES brender-inc)
    target_sources(softrend PRIVATE $<TARGET_OBJECTS:x86emu>)
    target_sources(pentprim PRIVATE $<TARGET_OBJECTS:x86emu>)
    target_include_directories(softrend PRIVATE "${brender_source}/x86emu/include")
    target_include_directories(pentprim PRIVATE "${brender_source}/x86emu/include")
    set_property(TARGET softrend pentprim PROPERTY LINK_LIBRARIES brender-ddi)
    target_link_libraries(softrend PRIVATE idf::esp_hw_support)
    target_link_libraries(pentprim PRIVATE idf::esp_hw_support)
    set_property(TARGET softrend pentprim PROPERTY INTERFACE_LINK_LIBRARIES brender-ddi)
    target_link_libraries(${COMPONENT_LIB} INTERFACE brender softrend pentprim virtual_fb)
    if(CONFIG_IDF_TARGET_ARCH_XTENSA)
        # Pull in ESP-IDF's FreeRTOS-safe longjmp before the renderer archives.
        target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,__wrap_longjmp")
    endif()
    include(rg_dethrace.cmake)
    return()
endif()

if(NOT DEFINED CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose the type of build, options are: Debug Release RelWithDebInfo" FORCE)
endif()

project(dethrace C)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake/")

if(MSVC)
    set(CMAKE_INSTALL_BINDIR "." CACHE PATH "User executables")
    set(CMAKE_INSTALL_DOCDIR "." CACHE PATH "Documentation root")
endif()

include(GNUInstallDirs)
include(CheckCCompilerFlag)
include(CMakeDependentOption)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" DETHRACE_VERSION)
    string(STRIP "${DETHRACE_VERSION}" DETHRACE_VERSION)
else()
    include(GetGitRevisionDescription)
    git_describe(DETHRACE_VERSION)

    if(NOT DETHRACE_VERSION)
        set(DETHRACE_VERSION "unknown")
    endif()
endif()

message(STATUS "dethrace version ${DETHRACE_VERSION}")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

set(DETHRACE_IDE_ARGUMENTS "" CACHE STRING "DethRace arguments (only used by MSVC when debugging")
set(DETHRACE_IDE_ROOT_DIR "" CACHE PATH "DethRace rootdir (only used by MSVC when debugging)")
option(DETHRACE_INSTALL "Add install target" OFF)
option(DETHRACE_WERROR "Treat warnings as errors")
option(DETHRACE_FIX_BUGS "Fix Dethrace bugs" ON)
option(DETHRACE_3DFX_PATCH "Include changes from VOODOO2C.EXE" ON)
option(DETHRACE_SOUND_ENABLED "Include audio support" ON)
option(DETHRACE_NET_ENABLED "Include net support" ON)
option(DETHRACE_PLATFORM_SDL1 "Support SDL 1.2 platform driver" OFF)
option(DETHRACE_PLATFORM_SDL2 "Support SDL 2 platform driver" ON)
option(DETHRACE_PLATFORM_SDL3 "Support SDL 3 platform driver" OFF)

option(MSVC_42_FOR_RECCMP "Build with MSVC 4.2 to match assembly" OFF)

if(MSVC_42_FOR_RECCMP)
    set(DETHRACE_FIX_BUGS OFF)
    set(DETHRACE_3DFX_PATCH OFF)
    set(DETHRACE_SOUND_ENABLED OFF)
    set(DETHRACE_NET_ENABLED OFF)
    set(DETHRACE_PLATFORM_SDL1 OFF)
    set(DETHRACE_PLATFORM_SDL2 OFF)
    set(DETHRACE_PLATFORM_SDL3 OFF)
    set(BRENDER_BUILD_DRIVERS OFF)

    # Allow us to explicitly set "/MLd"
    set(CMAKE_MSVC_RUNTIME_LIBRARY "" CACHE STRING "" FORCE)

    set(CMAKE_C_FLAGS_DEBUG "/Od /Oi /Zi /MLd")

    include("reccmp")
endif()

function(add_compile_flag_if_supported TARGET FLAG)
    cmake_parse_arguments(ARGS "" "" "LANGUAGES" ${ARGN})

    if(NOT ARGS_LANGUAGES)
        set(ARGS_LANGUAGES C CXX)
    endif()

    string(MAKE_C_IDENTIFIER "${FLAG}" FLAG_TO_IDENTIFIER)
    set(HAVE_FLAG_VARIABLE_NAME "HAVE_${FLAG_TO_IDENTIFIER}")
    check_c_compiler_flag("${FLAG}" "${HAVE_FLAG_VARIABLE_NAME}")

    if(${HAVE_FLAG_VARIABLE_NAME})
        string(REPLACE ";" "," ARGS_LANGUAGES "${ARGS_LANGUAGES}")
        target_compile_options("${TARGET}" PRIVATE "$<$<COMPILE_LANGUAGE:${ARGS_LANGUAGES}>:${FLAG}>")
    endif()
endfunction()

function(add_compile_flags_if_supported TARGET)
    foreach(FLAG ${ARGN})
        add_compile_flag_if_supported("${TARGET}" "${FLAG}")
    endforeach()
endfunction()

if(CMAKE_C_BYTE_ORDER STREQUAL "BIG_ENDIAN")
    set(WORDS_BIGENDIAN TRUE)
    add_definitions(-DBR_ENDIAN_BIG=1 -DBR_ENDIAN_LITTLE=0)
elseif(CMAKE_C_BYTE_ORDER STREQUAL "LITTLE_ENDIAN")
    set(WORDS_BIGENDIAN FALSE)
    add_definitions(-DBR_ENDIAN_BIG=0 -DBR_ENDIAN_LITTLE=1)
else()
    set(WORDS_BIGENDIAN FALSE)
    message(WARNING "Endianness could not be determined.")
endif()

set(count_sdl_platforms 0)

set(DETHRACE_PLATFORMS)

if(DETHRACE_PLATFORM_SDL1)
    find_package(SDL REQUIRED)
    list(APPEND DETHRACE_PLATFORMS SDL1)
    math(EXPR count_sdl_platforms "${count_sdl_platforms} + 1")
endif()

if(DETHRACE_PLATFORM_SDL2)
    find_package(SDL2 CONFIG)

    if(NOT SDL2_FOUND)
        find_package(SDL2 MODULE REQUIRED)
    endif()

    list(APPEND DETHRACE_PLATFORMS SDL2)
    math(EXPR count_sdl_platforms "${count_sdl_platforms} + 1")
endif()

if(DETHRACE_PLATFORM_SDL3)
    find_package(SDL3 CONFIG REQUIRED)
    list(APPEND DETHRACE_PLATFORMS SDL3)
    math(EXPR count_sdl_platforms "${count_sdl_platforms} + 1")
endif()

if(count_sdl_platforms GREATER 1)
    # Force dynamic SDL when enabling 2 (or more) SDL platform backends
    set(dynamic_sdl_force TRUE)
else()
    # When no SDL backend is selected, disable dynamic SDL backend
    # Enabling one SDL backend is a don-t-care
    set(dynamic_sdl_force FALSE)
endif()

cmake_dependent_option(DETHRACE_PLATFORM_SDL_DYNAMIC "Load SDL dynamically" FALSE "count_sdl_platforms EQUAL 1" "${dynamic_sdl_force}")

if(NOT DETHRACE_PLATFORMS AND NOT MSVC_42_FOR_RECCMP)
    message(FATAL_ERROR "No platform drivers enabled")
endif()

add_subdirectory(lib/BRender-v1.3.2)
add_subdirectory(lib/libsmacker)
add_subdirectory(lib/inih)

if(DETHRACE_SOUND_ENABLED)
    add_subdirectory(lib/miniaudio)
    add_subdirectory(lib/stb)
endif()

add_library(compile_with_werror INTERFACE)
add_subdirectory(src/harness)
add_subdirectory(src/S3)
add_subdirectory(src/smackw32)
add_subdirectory(src/DETHRACE)

if(DETHRACE_WERROR)
    if(MSVC)
        target_compile_options(compile_with_werror INTERFACE /WX)
    else()
        target_compile_options(compile_with_werror INTERFACE -Werror)
    endif()
endif()

if(DETHRACE_INSTALL)
    include(InstallConfig)
endif()
