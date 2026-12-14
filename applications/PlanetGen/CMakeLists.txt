# PlanetGen: spherical nested-HEALPix thin-viscous-sheet continuum L0 (PlanetContinuumSphere).
# continuum/README.md explains the model laws, solver, and captures.
set(PLANET_CONTINUUM_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetContinuum")

lodestone_add_shader_cook(planet_continuum_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    OPTIONS --O3 --g3
    MODULES "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang")
set_target_properties(planet_continuum_shaders PROPERTIES FOLDER "Applications/PlanetGen")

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
    "gpu/Healpix.cpp"
    "gpu/Healpix.hpp"
    "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(PlanetContinuumSphere planet_continuum_shaders)
target_include_directories(PlanetContinuumSphere PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    "${CMAKE_CURRENT_SOURCE_DIR}/gpu"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")
target_link_libraries(PlanetContinuumSphere PRIVATE bootstrap_vulkan loom_vulkan frame_capture)
target_compile_definitions(PlanetContinuumSphere PRIVATE
    "NOMINMAX"
    "PLANET_CONTINUUM_MANIFEST=\"$<TARGET_PROPERTY:planet_continuum_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(PlanetContinuumSphere PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetContinuumSphere LIBRARY)
