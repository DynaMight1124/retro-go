set(COMPONENT_SRCDIRS ".")
set(COMPONENT_ADD_INCLUDEDIRS ".")
register_component()
rg_setup_compile_options()
target_include_directories(${COMPONENT_LIB} PRIVATE
    ../components/dethrace/src/harness/include
    ../components/dethrace/src/DETHRACE)

if(CARMA_DIAGNOSTICS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CARMA_DIAGNOSTICS=1)
endif()
