# The OceanFft demo shell: cooks the combined app shader bundle (pulling in Ocean, Atmosphere, SceneDeferred,
# ColorPipe, and GpuPyramid via diamond_dogs_register_shader_modules) and wires the Loom demo executable.

diamond_dogs_add_shader_cook(ocean_fft_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME OceanFft
    HOST_TYPES "math/ShaderHostTypes.hpp"
    OPTIONS --O3 --g3
    MODULES "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/OceanEnvironment.slang"
            "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/OceanAtmosphere.slang")
set_target_properties(ocean_fft_shaders PROPERTIES FOLDER "Applications/OceanFft")

set(DIAMOND_DOGS_TEST_FIXTURES "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")

# OceanFftBenchmark: GPU time per compute pass, for every IFFT size, radix and wave-op setting.
add_executable(OceanFftBenchmark "benchmark/main.cpp")
target_link_libraries(OceanFftBenchmark PRIVATE ocean_simulation bootstrap_vulkan)
set_target_properties(OceanFftBenchmark PROPERTIES FOLDER "Applications/OceanFft" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(OceanFftBenchmark LIBRARY)

# SeaStateMaskDump: headless Loom compute runner that dumps SeaStateMaskCS output as raw interleaved RG16F for offline tuning.
add_executable(SeaStateMaskDump
    "tools/SeaStateMaskDump.cpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/HeadlessBoot.cpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/HeadlessBoot.hpp")
target_include_directories(SeaStateMaskDump PRIVATE
    "${DIAMOND_DOGS_TEST_FIXTURES}")
target_compile_definitions(SeaStateMaskDump PRIVATE
    "SEA_STATE_MASK_DUMP_MANIFEST=\"$<TARGET_PROPERTY:ocean_shaders,LODESTONE_MANIFEST>\"")
target_link_libraries(SeaStateMaskDump PRIVATE
    bootstrap_vulkan
    loom_vulkan
    ocean_loom
    ocean_loom_frame
    ${Vulkan_LIBRARY})
set_target_properties(SeaStateMaskDump PROPERTIES FOLDER "Applications/OceanFft" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_dependencies(SeaStateMaskDump ocean_shaders)

# Copy the cooked bundles, fonts, and packed foam/seabed textures next to the executable.
set(OCEAN_FFT_BUNDLE "$<TARGET_PROPERTY:ocean_fft_shaders,LODESTONE_MANIFEST>")
set(OCEAN_FFT_BUNDLE_COPY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/OceanFft.ldmanifest")
set(OCEAN_FFT_COLOR_PIPE_BUNDLE "$<TARGET_PROPERTY:color_pipe_shaders,LODESTONE_MANIFEST>")
set(OCEAN_FFT_COLOR_PIPE_BUNDLE_COPY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/ColorPipe.ldmanifest")
add_custom_command(
    OUTPUT "${OCEAN_FFT_BUNDLE_COPY}" "${OCEAN_FFT_COLOR_PIPE_BUNDLE_COPY}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OCEAN_FFT_BUNDLE}" "${OCEAN_FFT_BUNDLE_COPY}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OCEAN_FFT_COLOR_PIPE_BUNDLE}" "${OCEAN_FFT_COLOR_PIPE_BUNDLE_COPY}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/assets/fonts" "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OCEAN_FFT_FOAM_FILES} "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OCEAN_FFT_SEABED_FILES} "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
    DEPENDS "${OCEAN_FFT_BUNDLE}" "${OCEAN_FFT_COLOR_PIPE_BUNDLE}" ocean_fft_shaders color_pipe_shaders ${OCEAN_FFT_FOAM_FILES} ${OCEAN_FFT_SEABED_FILES}
    COMMENT "Copying the OceanFft shader bundle, ColorPipe bundle, fonts, foam and seabed textures next to the executable"
    VERBATIM)
add_custom_target(ocean_fft_bundle_copy DEPENDS "${OCEAN_FFT_BUNDLE_COPY}" "${OCEAN_FFT_COLOR_PIPE_BUNDLE_COPY}")
set_target_properties(ocean_fft_bundle_copy PROPERTIES FOLDER "Applications/OceanFft")

# OceanFft_package: app-local deployment folder in build/<preset>/package/OceanFft-<config>.
set(OCEAN_FFT_PACKAGE_DIR "${CMAKE_BINARY_DIR}/package/OceanFft-$<CONFIG>")
set(OCEAN_FFT_PACKAGE_RUNTIME_DLLS "")

if (MSVC AND (NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY OR CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL"))
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    set(OCEAN_FFT_PACKAGE_RUNTIME_DLLS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()

add_custom_target(OceanFft_package
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${OCEAN_FFT_PACKAGE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${OCEAN_FFT_PACKAGE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:OceanFft>" ${OCEAN_FFT_PACKAGE_RUNTIME_DLLS} "${OCEAN_FFT_PACKAGE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${OCEAN_FFT_BUNDLE}" "${OCEAN_FFT_PACKAGE_DIR}/OceanFft.ldmanifest"
    COMMAND "${CMAKE_COMMAND}" -E copy "${OCEAN_FFT_COLOR_PIPE_BUNDLE}" "${OCEAN_FFT_PACKAGE_DIR}/ColorPipe.ldmanifest"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/assets/fonts" "${OCEAN_FFT_PACKAGE_DIR}/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy ${OCEAN_FFT_FOAM_FILES} "${OCEAN_FFT_PACKAGE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy ${OCEAN_FFT_SEABED_FILES} "${OCEAN_FFT_PACKAGE_DIR}"
    COMMENT "Packaging OceanFft into ${OCEAN_FFT_PACKAGE_DIR}"
    VERBATIM)
add_dependencies(OceanFft_package OceanFft ocean_fft_foam_textures ocean_fft_seabed_textures color_pipe_shaders)
set_target_properties(OceanFft_package PROPERTIES FOLDER "Applications/OceanFft")

# OceanFft: the Loom-based ocean demo.
add_executable(OceanFft
    "main.cpp"
    "OceanGraph.cpp"
    "OceanGraph.hpp"
    "OceanLoomTools.cpp"
    "OceanLoomTools.hpp"
    "OceanLoomUi.cpp"
    "OceanLoomUi.hpp"
    "OceanUi.cpp"
    "OceanUi.hpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/FrameLimit.cpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/FrameLimit.hpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/WindowedBoot.cpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/WindowedBoot.hpp"
    "${CMAKE_BINARY_DIR}/include")
target_include_directories(OceanFft PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${DIAMOND_DOGS_TEST_FIXTURES}"
    "${PROJECT_SOURCE_DIR}/modules/PlatformSystem/include"
    "${OCEAN_FFT_GENERATED_DIR}")
target_compile_definitions(OceanFft PRIVATE
    "OCEAN_FFT_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\"")
target_link_libraries(OceanFft PRIVATE
    agent_tools
    atmosphere_loom
    bootstrap_vulkan
    color_pipe
    frame_capture
    gpu_pyramid_loom
    imgui_module
    loom_vulkan
    loom_vulkan_platform
    ocean_camera
    ocean_foam
    ocean_loom
    ocean_loom_frame
    ocean_simulation
    platform_system
    scene_deferred_loom
    ${Vulkan_LIBRARY})
set_target_properties(OceanFft PROPERTIES FOLDER "Applications/OceanFft" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
if (DIAMOND_DOGS_COMPILER_IS_CL)
    target_compile_options(OceanFft PRIVATE "/MP")
endif()
add_dependencies(OceanFft ocean_fft_bundle_copy)
