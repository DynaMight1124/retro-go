add_subdirectory(lib/inih)
add_subdirectory(lib/libsmacker)

set(DETHRACE_VERSION "Retro-Go")
configure_file(src/harness/version.h.in version.h @ONLY)
file(GLOB game_sources CONFIGURE_DEPENDS src/DETHRACE/common/*.c src/S3/*.c)
add_library(carma_engine STATIC
    ${game_sources}
    src/DETHRACE/pc-all/allsys.c
    src/DETHRACE/pc-all/allnet.c
    src/harness/harness.c
    src/harness/harness_trace.c
    rg_dethrace_audio.c
    src/smackw32/smackw32.c
    rg_dethrace_os.c)
target_include_directories(carma_engine PRIVATE
    src/DETHRACE src/DETHRACE/common src/DETHRACE/pd
    src/harness/include src/S3/include src/smackw32/include
    ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(carma_engine PRIVATE INSIDE_DETHRACE DETHRACE_FIX_BUGS
    ${RG_BUILD_TARGET}=1 RETRO_GO=1)
target_compile_options(carma_engine PRIVATE -fno-strict-aliasing
    -Wno-error=comment -Wno-error=format -Wno-error=format-overflow
    -Wno-error=unused-label -Wno-error=unused-const-variable)
target_link_libraries(carma_engine PRIVATE brender-ddi libsmacker inih
    idf::retro-go idf::lwip)
target_link_libraries(${COMPONENT_LIB} INTERFACE carma_engine)
