# The Vulkan backend: one plugin, one shader.
#
# The shader is compiled by the build rather than checked in as a binary, because a .spv in the
# repository is a file nobody can review. The compiler is whatever the SDK ships (glslc, or
# glslangValidator when that is what is on the machine), and the output lands beside the plugin so a
# build tree and an installed tree are the same shape.

set(NADIR_FIR_SPV "${NADIRSTATION_PLUGIN_DIR}/fir.spv")

get_filename_component(_glslang_name "${NADIR_GLSLANG}" NAME)

if(_glslang_name MATCHES "glslangValidator")
    # glslangValidator names its output with -o, and infers the stage from the extension.
    add_custom_command(
        OUTPUT "${NADIR_FIR_SPV}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NADIRSTATION_PLUGIN_DIR}"
        COMMAND "${NADIR_GLSLANG}" -V "${CMAKE_CURRENT_SOURCE_DIR}/fir.comp" -o "${NADIR_FIR_SPV}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fir.comp"
        COMMENT "Compiling fir.comp -> fir.spv (glslangValidator)"
        VERBATIM)
else()
    add_custom_command(
        OUTPUT "${NADIR_FIR_SPV}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NADIRSTATION_PLUGIN_DIR}"
        COMMAND "${NADIR_GLSLANG}" --target-env=vulkan1.1 -O "${CMAKE_CURRENT_SOURCE_DIR}/fir.comp"
                -o "${NADIR_FIR_SPV}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fir.comp"
        COMMENT "Compiling fir.comp -> fir.spv (glslc)"
        VERBATIM)
endif()

add_custom_target(backend_vulkan_shader DEPENDS "${NADIR_FIR_SPV}")

nadir_add_plugin(backend_vulkan SOURCES VulkanBackend.cpp CAPABILITIES devices)
target_include_directories(backend_vulkan PRIVATE "${NADIR_VULKAN_INCLUDE_DIR}")
add_dependencies(backend_vulkan backend_vulkan_shader)

# vulkan-1.dll is resolved at run time, not linked: linking it would make the module depend on a
# loader being present before the plugin can even be inspected, which is the opposite of what an
# optional backend needs.
