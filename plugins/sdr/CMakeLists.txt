# One DLL per input. Each compiles the driver it wraps; none of them links the application.
#
# The driver sources stay in src/ because the command-line tools compile them too (pluto_capture,
# the live probe, the recording probes): a plugin recompiles the same file into its own module,
# which is what makes a driver a plugin without moving it or touching its callers.

set(NADIR_SDR_PLUGIN_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/plugins")

function(nadir_add_sdr_plugin target)
    cmake_parse_arguments(PARSE "" "" "DRIVERS" ${ARGN})
    # The spectrum the drivers report is computed by dsp.cpp, which every target that owns a driver
    # compiles. A plugin owns one, so it carries its copy.
    add_library(${target} MODULE ${target}.cpp ${PARSE_DRIVERS} "${PROJECT_SOURCE_DIR}/src/dsp.cpp")
    target_link_libraries(${target} PRIVATE nadir_sdk Qt6::Core Qt6::Gui)
    target_include_directories(${target} PRIVATE
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/plugins/sdr")
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${NADIR_SDR_PLUGIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${NADIR_SDR_PLUGIN_DIR}")
    # Every driver carries the default Pluto address, as it did when it was compiled into the
    # executable; only the one that opens the network backend reads it.
    target_compile_definitions(${target} PRIVATE
        NADIRSTATION_DEFAULT_PLUTO_IP="${NADIRSTATION_DEFAULT_PLUTO_IP}")
endfunction()

nadir_add_sdr_plugin(sdr_pluto   DRIVERS "${PROJECT_SOURCE_DIR}/src/plutoreceiver.cpp")
nadir_add_sdr_plugin(sdr_rtlsdr  DRIVERS "${PROJECT_SOURCE_DIR}/src/rtlsdrreceiver.cpp")
nadir_add_sdr_plugin(sdr_hackrf  DRIVERS "${PROJECT_SOURCE_DIR}/src/hackrfreceiver.cpp")
nadir_add_sdr_plugin(sdr_satdump DRIVERS "${PROJECT_SOURCE_DIR}/src/satdumpreceiver.cpp")
nadir_add_sdr_plugin(sdr_file    DRIVERS "${PROJECT_SOURCE_DIR}/src/wavreceiver.cpp")
nadir_add_sdr_plugin(sdr_uhd     DRIVERS "${PROJECT_SOURCE_DIR}/src/uhdreceiver.cpp")

# The SatDump server is a TCP stream.
target_link_libraries(sdr_satdump PRIVATE Qt6::Network)

# PlutoSDR links libiio when the build found it; the detection runs in the top-level file before
# this directory is added, and the driver compiles its network backend only when the define is set.
if(TARGET PkgConfig::PLUTO_IIO)
    target_link_libraries(sdr_pluto PRIVATE PkgConfig::PLUTO_IIO)
    target_compile_definitions(sdr_pluto PRIVATE NADIRSTATION_HAS_LIBIIO=1)
elseif(LIBIIO_INCLUDE_DIR AND LIBIIO_LIBRARY)
    target_include_directories(sdr_pluto PRIVATE ${LIBIIO_INCLUDE_DIR})
    target_link_libraries(sdr_pluto PRIVATE ${LIBIIO_LIBRARY})
    target_compile_definitions(sdr_pluto PRIVATE NADIRSTATION_HAS_LIBIIO=1)
endif()
