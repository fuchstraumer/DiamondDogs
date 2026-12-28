# Shared GPU BiCGStab + Multigrid Loom solver library (PlanetContinuumSphere and planet_climate_gpu).
set(PLANET_SOLVER_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetSolver" PARENT_SCOPE)

add_library(planet_gpu_solver STATIC
    "GpuBicgStabBuilder.cpp"
    "GpuBicgStabBuilder.hpp"
    "GpuBicgStabRunner.cpp"
    "GpuBicgStabRunner.hpp"
    "GpuMgCycleBuilder.cpp"
    "GpuMgCycleBuilder.hpp"
    "GpuSolverTypes.hpp")

target_include_directories(planet_gpu_solver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(planet_gpu_solver PUBLIC foundation loom_vulkan planet_geo)
target_compile_definitions(planet_gpu_solver PRIVATE "NOMINMAX")
set_target_properties(planet_gpu_solver PROPERTIES
    FOLDER "Applications/PlanetGen"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_gpu_solver LIBRARY)
