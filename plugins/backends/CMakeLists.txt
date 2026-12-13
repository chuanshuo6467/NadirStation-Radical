# Compute backends. Optional by construction: a machine without the Vulkan SDK builds and runs the
# application exactly as before, and the About box says the backend is not installed rather than the
# front end silently refusing to start.
#
# Both halves are looked for rather than assumed. glslc compiles the shader; the headers come from the
# SDK. If either is missing the backend is skipped with the reason in the configure log, which is what
# a packager reads when they wonder why the release has no GPU path.

find_path(NADIR_VULKAN_INCLUDE_DIR
    NAMES vulkan/vulkan.h
    HINTS "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include")

find_program(NADIR_GLSLANG
    NAMES glslc glslangValidator
    HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")

if(NADIR_VULKAN_INCLUDE_DIR AND NADIR_GLSLANG)
    message(STATUS "Vulkan backend: enabled (headers ${NADIR_VULKAN_INCLUDE_DIR}, shader ${NADIR_GLSLANG})")
    add_subdirectory(vulkan)
else()
    if(NOT NADIR_VULKAN_INCLUDE_DIR)
        message(STATUS "Vulkan backend: skipped, no vulkan/vulkan.h (set VULKAN_SDK or install the SDK)")
    endif()
    if(NOT NADIR_GLSLANG)
        message(STATUS "Vulkan backend: skipped, no glslc to compile the compute shader")
    endif()
endif()
