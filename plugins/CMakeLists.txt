# Plugin targets. Each one is a shared module the application loads at run time; none of them links
# the application itself, only the SDK headers (and, for the DSP-backed ones, nadir_dsp).

# nadir_add_plugin(<target> SOURCES... [WITH_DSP] [CAPABILITIES <a> <b>...])
#   MODULE on purpose: a plugin is loaded, never linked against.
#   Alongside the library goes <target>.json -- the sidecar the host reads *before* trusting the code
#   in it: level of the SDK, Qt it was built against, compiler, and the capabilities it says it uses.
#   Capabilities are disclosure, not enforcement; the ABI and Qt numbers are checks.
function(nadir_add_plugin target)
    cmake_parse_arguments(PARSE "WITH_DSP" "" "SOURCES;CAPABILITIES" ${ARGN})
    add_library(${target} MODULE ${PARSE_SOURCES})
    target_link_libraries(${target} PRIVATE nadir_sdk Qt6::Core Qt6::Gui Qt6::Widgets)
    if(PARSE_WITH_DSP)
        target_link_libraries(${target} PRIVATE nadir_dsp)
    endif()
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${NADIRSTATION_PLUGIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${NADIRSTATION_PLUGIN_DIR}")

    string(REPLACE ";" "\", \"" _capabilities "${PARSE_CAPABILITIES}")
    if(_capabilities STREQUAL "")
        set(_capabilities_json "")
    else()
        set(_capabilities_json "\"${_capabilities}\"")
    endif()
    set(PLUGIN_TARGET "${target}")
    set(PLUGIN_CAPABILITIES "${_capabilities_json}")
    file(MAKE_DIRECTORY "${NADIRSTATION_PLUGIN_DIR}")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/plugin.json.in"
                   "${NADIRSTATION_PLUGIN_DIR}/${target}.json" @ONLY)
endfunction()

add_subdirectory(sdr)
add_subdirectory(dsp)
add_subdirectory(pipelines)
add_subdirectory(outputs)
add_subdirectory(backends)
