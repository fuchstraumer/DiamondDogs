# PlanetGen: the C++ and Lodestone port of the PlanetLab plate model. The Python prototype and its reference files
# live in applications/PlanetLab, which git ignores. README.md explains the parts.
set(PLANET_GEN_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/Planet")

lodestone_add_shader_cook(planet_gen_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/assets/shaders/compute/Noise" ${VIDEO_ENCODE_SHADER_INCLUDE_DIRS}
    OPTIONS --O3 --g3
    MODULES "${PLANET_GEN_SHADER_DIR}/PlanetLab.slang"
            "${PLANET_GEN_SHADER_DIR}/PlanetPresent.slang"
            "${VIDEO_ENCODE_SHADER_MODULE}")
add_dependencies(planet_gen_shaders color_pipe_shader_data)
set_target_properties(planet_gen_shaders PROPERTIES FOLDER "Applications/PlanetGen")

# planet_gpu: the programs of the PlanetLab module with their reflected bindings, and named buffers
add_library(planet_gpu STATIC
    "gpu/GpuBuffers.cpp"
    "gpu/GpuBuffers.hpp"
    "gpu/Healpix.cpp"
    "gpu/Healpix.hpp"
    "gpu/PlanetBufferSizes.hpp"
    "gpu/PlanetGpuErrors.cpp"
    "gpu/PlanetGpuErrors.hpp"
    "gpu/PlanetSession.cpp"
    "gpu/PlanetSession.hpp"
    "gpu/PlanetShaders.cpp"
    "gpu/PlanetShaders.hpp")
target_include_directories(planet_gpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
target_link_libraries(planet_gpu PUBLIC bootstrap_vulkan rhi_resources rhi_system foundation lodestone::client_library)
target_compile_definitions(planet_gpu PUBLIC
    "NOMINMAX"
    "PLANET_GEN_MANIFEST=\"$<TARGET_PROPERTY:planet_gen_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(planet_gpu PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_dependencies(planet_gpu planet_gen_shaders)
diamond_dogs_add_pch(planet_gpu LIBRARY)

# planet_reference: shared HEALPix initial-state types, cap math, and check buffer helpers
add_library(planet_reference STATIC
    "check/StepState.cpp"
    "check/StepState.hpp")
target_include_directories(planet_reference PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/check")
target_include_directories(planet_reference PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked")
target_link_libraries(planet_reference PUBLIC planet_gpu)
add_dependencies(planet_reference planet_gen_shaders)
set_target_properties(planet_reference PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_reference LIBRARY)

# PlanetGenCheck: targeted HEALPix GPU unit checks (healpix, collide, plumes, front-jfa) with Full validation
add_executable(PlanetGenCheck
    "check/CheckHarness.cpp"
    "check/CheckHarness.hpp"
    "check/StepChecks.hpp"
    "check/StepChecks.cpp"
    "check/SurfaceChecks.cpp"
    "check/main.cpp")
target_link_libraries(PlanetGenCheck PRIVATE planet_reference planet_gpu bootstrap_vulkan)
target_include_directories(PlanetGenCheck PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cooked")
set_target_properties(PlanetGenCheck PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetGenCheck LIBRARY)

# PlanetGenLoom: Loom RenderGraph simulation, live interactive renderer, video recording, and AgentTools/MCP server.
add_executable(PlanetGenLoom
    "loom/main.cpp"
    "loom/MantlePlumes.cpp"
    "loom/MantlePlumes.hpp"
    "loom/PlanetGraph.cpp"
    "loom/PlanetGraph.hpp"
    "loom/PlanetLiveApp.cpp"
    "loom/PlanetLiveApp.hpp"
    "loom/PlanetLoomTools.cpp"
    "loom/PlanetLoomTools.hpp"
    "loom/PlanetProjections.hpp"
    "loom/PlanetPresets.cpp"
    "loom/PlanetPresets.hpp"
    "loom/PlanetRecord.cpp"
    "loom/PlanetRecord.hpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/FrameLimit.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/FrameLimit.hpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/WindowedBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/WindowedBoot.hpp")
target_include_directories(PlanetGenLoom PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${CMAKE_CURRENT_SOURCE_DIR}/loom"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures"
    "${PROJECT_SOURCE_DIR}/modules/PlatformSystem/include"
    "${CMAKE_BINARY_DIR}/include")
target_compile_definitions(PlanetGenLoom PRIVATE
    "PLANET_GEN_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\"")
target_link_libraries(PlanetGenLoom PRIVATE
    planet_reference
    planet_gpu
    loom_vulkan
    loom_vulkan_platform
    imgui_module
    platform_system
    agent_tools
    bootstrap_vulkan
    frame_capture
    video_encode
    video_encode_loom
    ${Vulkan_LIBRARY})
add_dependencies(PlanetGenLoom planet_gen_shaders)
set_target_properties(PlanetGenLoom PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetGenLoom LIBRARY)

# PlanetContinuumFlat: flat-grid thin-viscous-sheet continuum L0 (G0i GPU port)
set(PLANET_CONTINUUM_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetContinuum")

lodestone_add_shader_cook(planet_continuum_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    OPTIONS --O3 --g3
    MODULES "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumFlat.slang"
            "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang")
set_target_properties(planet_continuum_shaders PROPERTIES FOLDER "Applications/PlanetGen")

add_executable(PlanetContinuumFlat
    "continuum/main.cpp"
    "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumFlat.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(PlanetContinuumFlat planet_continuum_shaders)
target_include_directories(PlanetContinuumFlat PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")
target_link_libraries(PlanetContinuumFlat PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(PlanetContinuumFlat PRIVATE
    "NOMINMAX"
    "PLANET_CONTINUUM_MANIFEST=\"$<TARGET_PROPERTY:planet_continuum_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(PlanetContinuumFlat PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetContinuumFlat LIBRARY)

# PlanetContinuumSphere: spherical nested-HEALPix thin-viscous-sheet continuum L0 (Gate G2)
add_executable(PlanetContinuumSphere
    "continuum/sphere_main.cpp"
    "continuum/sphere/SphereConstants.hpp"
    "continuum/sphere/SphereGpu.cpp"
    "continuum/sphere/SphereGpu.hpp"
    "continuum/sphere/SphereGraph.cpp"
    "continuum/sphere/SphereGraph.hpp"
    "continuum/sphere/SphereMesh.cpp"
    "continuum/sphere/SphereMesh.hpp"
    "continuum/sphere/SphereOptions.cpp"
    "continuum/sphere/SphereOptions.hpp"
    "continuum/sphere/SphereRunner.cpp"
    "continuum/sphere/SphereRunner.hpp"
    "continuum/sphere/SphereScene.cpp"
    "continuum/sphere/SphereScene.hpp"
    "continuum/sphere/SphereTypes.hpp"
    "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(PlanetContinuumSphere planet_continuum_shaders)
target_include_directories(PlanetContinuumSphere PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")
target_link_libraries(PlanetContinuumSphere PRIVATE planet_gpu bootstrap_vulkan loom_vulkan frame_capture)
target_compile_definitions(PlanetContinuumSphere PRIVATE
    "NOMINMAX"
    "PLANET_CONTINUUM_MANIFEST=\"$<TARGET_PROPERTY:planet_continuum_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(PlanetContinuumSphere PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetContinuumSphere LIBRARY)
