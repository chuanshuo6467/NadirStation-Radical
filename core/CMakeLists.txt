# The two libraries every other target builds on.
#
# nadir_dsp is deliberately Qt-free: the DSP primitives are plain C++ over std::vector, and the
# command-line tools link it without pulling in a GUI toolkit. nadir_core is the application's own
# library: the plugin registry and the interface-text lookup.

# Only the kernels for the target architecture are compiled: the x86 files include <immintrin.h>
# and the ARM64 one <arm_neon.h>, and neither header exists on the other side.
set(_nadir_simd_sources
    "${PROJECT_SOURCE_DIR}/dsp/simd/Dispatch.cpp"
    "${PROJECT_SOURCE_DIR}/dsp/simd/Scalar.cpp"
    "${PROJECT_SOURCE_DIR}/dsp/simd/KernelImpl.h")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|X86|x86|i[3-6]86|IA32)$")
    set(NADIR_SIMD_ARCH "x86")
    list(APPEND _nadir_simd_sources
        "${PROJECT_SOURCE_DIR}/dsp/simd/Sse2.cpp"
        "${PROJECT_SOURCE_DIR}/dsp/simd/Avx2.cpp"
        "${PROJECT_SOURCE_DIR}/dsp/simd/Avx512.cpp")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64|arm64-v8a)$")
    set(NADIR_SIMD_ARCH "arm64")
    list(APPEND _nadir_simd_sources "${PROJECT_SOURCE_DIR}/dsp/simd/Neon.cpp")
else()
    set(NADIR_SIMD_ARCH "other")
endif()
message(STATUS "SIMD kernels: ${NADIR_SIMD_ARCH}")

add_library(nadir_dsp SHARED
    "${PROJECT_SOURCE_DIR}/dsp/Dsp.cpp"
    ${_nadir_simd_sources}
    "${PROJECT_SOURCE_DIR}/sdk/include/nadir/dsp/Dsp.h"
    "${PROJECT_SOURCE_DIR}/sdk/include/nadir/dsp/SpectrumTap.h"
    "${PROJECT_SOURCE_DIR}/sdk/include/nadir/simd/Kernels.h")
target_link_libraries(nadir_dsp PUBLIC nadir_sdk)
set_target_properties(nadir_dsp PROPERTIES OUTPUT_NAME nadir_dsp)

# Per file, never per target. A library compiled with -mavx2 everywhere refuses to start on a machine
# without it, which is the exact bug "selectable" exists to avoid; here each level lives in its own
# translation unit and the dispatcher decides at run time.
if(NADIR_SIMD_ARCH STREQUAL "x86")
    if(MSVC)
        set_source_files_properties("${PROJECT_SOURCE_DIR}/dsp/simd/Avx2.cpp"
            PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/dsp/simd/Avx512.cpp"
            PROPERTIES COMPILE_OPTIONS "/arch:AVX512")
    else()
        set_source_files_properties("${PROJECT_SOURCE_DIR}/dsp/simd/Sse2.cpp"
            PROPERTIES COMPILE_OPTIONS "-msse2")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/dsp/simd/Avx2.cpp"
            PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/dsp/simd/Avx512.cpp"
            PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512bw")
    endif()
endif()
# Neon.cpp needs no flag: NEON and FMA are part of the AArch64 baseline the compiler already targets.

add_library(nadir_core SHARED
    src/I18n.cpp
    src/PluginRegistry.cpp
    src/Settings.cpp
    src/ReceiverBridge.cpp
    src/IqFile.cpp
    src/Graph.cpp
    src/JsonPipeline.cpp
    "${PROJECT_SOURCE_DIR}/app/support/runtime_logger.cpp"
    include/nadir/core/I18n.h
    include/nadir/core/PluginRegistry.h
    include/nadir/core/ReceiverBridge.h
    include/nadir/core/Graph.h
    include/nadir/core/IqFile.h)
target_include_directories(nadir_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE ${NADIR_APP_INCLUDE_DIRS})
# Builds the classes marked NADIR_CORE_API as exports; consumers see them as imports. Without the
# pair, a signal connection across the module boundary fails on Windows (see Export.h).
target_compile_definitions(nadir_core PRIVATE NADIR_CORE_BUILD)
target_link_libraries(nadir_core PUBLIC nadir_sdk nadir_dsp Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(nadir_core PROPERTIES OUTPUT_NAME nadir_core)

# Keep the libraries beside the executable so the program starts from the build tree without an
# install step (and Windows finds them without a PATH change).
set_target_properties(nadir_core nadir_dsp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${NADIR_RUNTIME_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${NADIR_RUNTIME_DIR}")

# The run log is a core service: plugins write to it through IHost, and a receiver plugin writes to
# it directly. Its crash handler needs dbghelp on Windows.
if(WIN32)
    target_link_libraries(nadir_core PRIVATE dbghelp)
    # Naming an export (Export.h) turns MinGW's implicit "export every symbol" off, so the rest of
    # the library -- the log, the IQ file helpers, everything the plugins call -- would disappear
    # from the import library. Keep the previous behaviour alongside the explicit ones.
    if(MSVC)
        set_target_properties(nadir_core PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS TRUE)
    else()
        target_link_options(nadir_core PRIVATE "-Wl,--export-all-symbols")
    endif()
endif()
