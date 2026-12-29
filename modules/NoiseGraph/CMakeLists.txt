# The noise graph: the cook of the Slang field library in assets/shaders/compute/Noise (hash, bases, fractal, octave
# rules, nodes), and noise_kinds, its nodes as kinds of the content compiler. The README in the shader folder explains the
# library and credits its sources.
set(NOISE_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/Noise"
    CACHE INTERNAL "The folder of the noise field library")

# The modules with entry points. The library modules (NoiseHash, NoiseLattice, NoiseField, NoiseBases, NoiseCellular,
# NoiseFractal, NoiseRules, NoiseNodes, NoiseGrids) have none: these modules import them, so the depfile re-cooks on any
# change
set(NOISE_SHADER_MODULES
    "${NOISE_SHADER_DIR}/NoiseKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseFractalFbmKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseFractalBillowKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseFractalRidgedMultiKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseFractalSwissKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseFractalJordanKernels.slang"
    "${NOISE_SHADER_DIR}/NoiseSampleGraph.slang"
    "${NOISE_SHADER_DIR}/NoiseCellularKernels.slang"
    CACHE INTERNAL "The noise Slang modules that declare entry points, for consumers to cook into their bundles")

# The kernels of the editor nodes, for the consumers of noise_kinds to cook into their bundles
set(NOISE_NODE_SHADER_MODULES
    "${NOISE_SHADER_DIR}/NoiseSourceNodes.slang"
    "${NOISE_SHADER_DIR}/NoiseValueNodes.slang"
    CACHE INTERNAL "The noise Slang modules that noise_kinds dispatches")

add_module(noise_kinds
    "${CMAKE_CURRENT_SOURCE_DIR}/include/NoiseKinds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/NoiseKinds.cpp"
)
target_include_directories(noise_kinds PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(noise_kinds PUBLIC content_compiler_gpu)

# SPIR-V only: DiamondDogs builds Lodestone without Tint, so a wgsl cook here has no validator.
# assets/scripts/cook_noise_wgsl.ps1 cooks wgsl with Lodestone's own build, which has Tint
lodestone_add_shader_cook(noise_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    OPTIONS --quiet
    MODULES ${NOISE_SHADER_MODULES})
set_target_properties(noise_shaders PROPERTIES FOLDER "Modules")

# A headless compute app: renders sample heightmaps of the fractal rules to PNG, and compares the autodiff gradient
# with central differences. Run it with an output folder: NoiseHeightmaps <folder>
add_executable(NoiseHeightmaps "NoiseHeightmaps/main.cpp")
add_dependencies(NoiseHeightmaps noise_shaders)
target_include_directories(NoiseHeightmaps PRIVATE
    "${PROJECT_SOURCE_DIR}/foundation/include"
    "${PROJECT_SOURCE_DIR}/modules/RhiSystem/include"
    "${PROJECT_SOURCE_DIR}/third_party/stb")
# the boot stages create the device from the bundle's needs, and ResourceContext
target_link_libraries(NoiseHeightmaps PRIVATE bootstrap_vulkan foundation)
target_compile_definitions(NoiseHeightmaps PRIVATE
    "NOMINMAX"
    "NOISE_HEIGHTMAPS_MANIFEST=\"$<TARGET_PROPERTY:noise_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(NoiseHeightmaps PROPERTIES FOLDER "Applications" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)

# the CPU side (downsample, shading, stb's PNG filter and deflate) touches 268M elements at 16384². cl and clang-cl
# both take /arch:AVX2
if(MSVC)
    target_compile_options(NoiseHeightmaps PRIVATE "/arch:AVX2")
endif()

diamond_dogs_add_pch(NoiseHeightmaps LIBRARY)
# cmake -E copy fails on an empty list, so the copy runs only when the app links a shared library
add_custom_command(TARGET NoiseHeightmaps POST_BUILD
    COMMAND "$<$<BOOL:$<TARGET_RUNTIME_DLLS:NoiseHeightmaps>>:${CMAKE_COMMAND};-E;copy;$<TARGET_RUNTIME_DLLS:NoiseHeightmaps>;$<TARGET_FILE_DIR:NoiseHeightmaps>>"
    COMMAND_EXPAND_LISTS)
