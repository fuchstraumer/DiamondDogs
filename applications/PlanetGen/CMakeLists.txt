# Shared GPU multigrid + BiCGStab solver library and Slang primitives.
add_subdirectory(solver)

# PlanetGen: spherical nested-HEALPix thin-viscous-sheet continuum L0 (PlanetContinuumSphere).
# continuum/README.md explains the model laws, solver, and captures.
set(PLANET_CONTINUUM_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetContinuum")

lodestone_add_shader_cook(planet_continuum_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    INCLUDE_DIRS "${PLANET_SOLVER_SHADER_DIR}"
    OPTIONS --O3 --g3
    MODULES "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang")
set_target_properties(planet_continuum_shaders PROPERTIES FOLDER "Applications/PlanetGen")

add_library(planet_continuum_start STATIC
    "continuum/sphere/CellSplit.cpp"
    "continuum/sphere/CellSplit.hpp"
    "continuum/sphere/Checkpoint.cpp"
    "continuum/sphere/Checkpoint.hpp"
    "continuum/sphere/MantleSchedule.cpp"
    "continuum/sphere/MantleSchedule.hpp"
    "continuum/sphere/MantleSources.cpp"
    "continuum/sphere/MantleSources.hpp"
    "continuum/sphere/MarkerSplit.cpp"
    "continuum/sphere/MarkerSplit.hpp"
    "continuum/sphere/SphereConstants.hpp"
    "continuum/sphere/SphereContinents.cpp"
    "continuum/sphere/SphereContinents.hpp"
    "continuum/sphere/SphereControls.cpp"
    "continuum/sphere/SphereControls.hpp"
    "continuum/sphere/SphereFlood.cpp"
    "continuum/sphere/SphereFlood.hpp"
    "continuum/sphere/SphereLava.cpp"
    "continuum/sphere/SphereLava.hpp"
    "continuum/sphere/SphereMesh.cpp"
    "continuum/sphere/SphereMud.cpp"
    "continuum/sphere/SphereMud.hpp"
    "continuum/sphere/SphereSeaMud.cpp"
    "continuum/sphere/SphereSeaMud.hpp"
    "continuum/sphere/SphereRivers.cpp"
    "continuum/sphere/SphereRivers.hpp"
    "continuum/sphere/SphereArcPauses.cpp"
    "continuum/sphere/SphereVolcanoes.cpp"
    "continuum/sphere/SphereVolcanoes.hpp"
    "continuum/sphere/SphereRain.cpp"
    "continuum/sphere/SphereRain.hpp"
    "continuum/sphere/SphereWaves.cpp"
    "continuum/sphere/SphereWaves.hpp"
    "continuum/sphere/SphereMesh.hpp"
    "continuum/sphere/SphereNoise.cpp"
    "continuum/sphere/SphereNoise.hpp"
    "continuum/sphere/SphereOptions.cpp"
    "continuum/sphere/SphereOptions.hpp"
    "continuum/sphere/SpherePlateDrift.cpp"
    "continuum/sphere/SpherePlateDrift.hpp"
    "continuum/sphere/SphereRifts.cpp"
    "continuum/sphere/SphereRifts.hpp"
    "continuum/sphere/SphereSurface.cpp"
    "continuum/sphere/SphereSurface.hpp"
    "continuum/sphere/SphereTypes.hpp"
    "continuum/sphere/Timeline.cpp"
    "continuum/sphere/Timeline.hpp")
add_dependencies(planet_continuum_start planet_continuum_shaders)
target_include_directories(planet_continuum_start PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/continuum/sphere"
    "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked")
target_link_libraries(planet_continuum_start PUBLIC foundation loom_vulkan planet_descriptor planet_geo)
target_compile_definitions(planet_continuum_start PRIVATE "NOMINMAX")
if(MSVC)
    target_compile_options(planet_continuum_start PRIVATE "/arch:AVX2")
endif()
set_target_properties(planet_continuum_start PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_continuum_start LIBRARY)

add_executable(PlanetContinuumSphere
    "continuum/sphere_main.cpp"
    "continuum/sphere/SphereCheckpoint.cpp"
    "continuum/sphere/SphereCheckpoint.hpp"
    "continuum/sphere/SphereGpu.cpp"
    "continuum/sphere/SphereGpu.hpp"
    "continuum/sphere/SphereGraph.cpp"
    "continuum/sphere/SphereGraph.hpp"
    "continuum/sphere/SphereGraphCommon.hpp"
    "continuum/sphere/SphereMgGmres.cpp"
    "continuum/sphere/SphereMgGmres.hpp"
    "continuum/sphere/SphereMgCycle.cpp"
    "continuum/sphere/SphereMgSetup.cpp"
    "continuum/sphere/SphereSimPasses.cpp"
    "continuum/sphere/SphereTransportPasses.cpp"
    "continuum/sphere/SphereRefine.cpp"
    "continuum/sphere/SphereRefine.hpp"
    "continuum/sphere/SphereRunner.cpp"
    "continuum/sphere/SphereRunner.hpp"
    "continuum/sphere/SphereScene.cpp"
    "continuum/sphere/SphereScene.hpp"
    "continuum/sphere/SphereSurfaceReadback.cpp"
    "continuum/sphere/SphereSurfaceReadback.hpp"
    "continuum/sphere/SphereSurfaceUpdate.cpp"
    "continuum/sphere/SphereSurfaceUpdate.hpp"
    "${PLANET_CONTINUUM_SHADER_DIR}/ContinuumSphere.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(PlanetContinuumSphere planet_continuum_shaders)
target_include_directories(PlanetContinuumSphere PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/continuum_cooked"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")
target_link_libraries(PlanetContinuumSphere PRIVATE planet_continuum_start bootstrap_vulkan loom_vulkan frame_capture planet_descriptor planet_geo planet_patch planet_gpu_solver)
target_compile_definitions(PlanetContinuumSphere PRIVATE
    "NOMINMAX"
    "PLANET_CONTINUUM_MANIFEST=\"$<TARGET_PROPERTY:planet_continuum_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(PlanetContinuumSphere PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetContinuumSphere LIBRARY)

# L1 GPU erosion on a gnomonic patch (PlanetErosionPatch).
set(PLANET_EROSION_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetErosion")

lodestone_add_shader_cook(planet_erosion_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/erosion_cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    INCLUDE_DIRS "${PLANET_GEO_SHADER_DIR}"
    OPTIONS --O3 --g3
    MODULES "${PLANET_EROSION_SHADER_DIR}/ErosionPatch.slang")
set_target_properties(planet_erosion_shaders PROPERTIES FOLDER "Applications/PlanetGen")

# The host math of the erosion program that needs no GPU, so that planet_erosion_tests can link it.
add_library(planet_erosion_host STATIC
    "erosion/ErosionAnchor.cpp"
    "erosion/ErosionAnchor.hpp"
    "erosion/ErosionFlood.cpp"
    "erosion/ErosionFlood.hpp"
    "erosion/ErosionInheritedLakes.cpp"
    "erosion/ErosionInheritedLakes.hpp"
    "erosion/ErosionLakes.cpp"
    "erosion/ErosionLakes.hpp"
    "erosion/ErosionPlanet.cpp"
    "erosion/ErosionPlanet.hpp"
    "erosion/ErosionRebound.cpp"
    "erosion/ErosionRebound.hpp"
    "erosion/ErosionTimers.cpp"
    "erosion/ErosionTimers.hpp"
    "erosion/ErosionTileTree.cpp"
    "erosion/ErosionTileTree.hpp"
    "erosion/ErosionRocks.cpp"
    "erosion/ErosionRocks.hpp"
    "erosion/ErosionVolcanoes.cpp"
    "erosion/ErosionVolcanoes.hpp")
target_include_directories(planet_erosion_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/erosion")
target_include_directories(planet_erosion_host PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(planet_erosion_host PUBLIC foundation planet_descriptor planet_geo)
target_compile_definitions(planet_erosion_host PRIVATE "NOMINMAX")
set_target_properties(planet_erosion_host PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_erosion_host LIBRARY)

add_executable(PlanetErosionPatch
    "erosion/erosion_main.cpp"
    "erosion/ErosionAmplifyPrep.cpp"
    "erosion/ErosionAmplifyPrep.hpp"
    "erosion/ErosionCascade.cpp"
    "erosion/ErosionCascade.hpp"
    "erosion/ErosionCascadeGpu.cpp"
    "erosion/ErosionCascadeGpu.hpp"
    "erosion/ErosionFft.cpp"
    "erosion/ErosionFft.hpp"
    "erosion/ErosionGpu.cpp"
    "erosion/ErosionGpu.hpp"
    "erosion/ErosionGraph.cpp"
    "erosion/ErosionGraph.hpp"
    "erosion/ErosionIo.cpp"
    "erosion/ErosionIo.hpp"
    "erosion/ErosionLedger.cpp"
    "erosion/ErosionLedger.hpp"
    "erosion/ErosionLevel.cpp"
    "erosion/ErosionLevel.hpp"
    "erosion/ErosionOptions.cpp"
    "erosion/ErosionOptions.hpp"
    "erosion/ErosionTypes.hpp"
    "${PLANET_EROSION_SHADER_DIR}/ErosionPatch.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(PlanetErosionPatch planet_erosion_shaders)
target_include_directories(PlanetErosionPatch PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/erosion_cooked"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures"
    "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(PlanetErosionPatch PRIVATE planet_erosion_host bootstrap_vulkan loom_vulkan planet_geo)
target_compile_definitions(PlanetErosionPatch PRIVATE
    "NOMINMAX"
    "PLANET_EROSION_MANIFEST=\"$<TARGET_PROPERTY:planet_erosion_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(PlanetErosionPatch PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetErosionPatch LIBRARY)

# The description of one world: the JSON file, its units and limits, and the constants that follow from it.
add_library(planet_descriptor STATIC
    "descriptor/DescriptorFile.cpp"
    "descriptor/DescriptorFile.hpp"
    "descriptor/PlanetConstants.cpp"
    "descriptor/PlanetConstants.hpp"
    "descriptor/PlanetDescriptor.hpp"
    "descriptor/PlanetDescriptor.reflect.hpp"
    "descriptor/Units.hpp"
    "descriptor/Units.reflect.hpp")
target_include_directories(planet_descriptor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/descriptor"
    "${PROJECT_SOURCE_DIR}/foundation/include")
target_include_directories(planet_descriptor PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(planet_descriptor PUBLIC foundation)
target_compile_definitions(planet_descriptor PRIVATE "NOMINMAX")
set_target_properties(planet_descriptor PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_descriptor LIBRARY)

# Pure-CPU L0 -> L1 patch extraction transforms and ContentCompiler kinds (no RHI, no Vulkan).
add_library(planet_patch STATIC
    "patch/BasinRim.cpp"
    "patch/BasinRim.hpp"
    "patch/ContinuumArchive.cpp"
    "patch/ContinuumArchive.hpp"
    "patch/FoldFields.cpp"
    "patch/FoldFields.hpp"
    "patch/PatchIo.cpp"
    "patch/PatchIo.hpp"
    "patch/PatchKinds.cpp"
    "patch/PatchKinds.hpp"
    "patch/PatchTransforms.cpp"
    "patch/PatchTransforms.hpp"
    "patch/PatchTypes.cpp"
    "patch/PatchTypes.hpp"
    "patch/RockCracks.cpp"
    "patch/RockCracks.hpp"
    "patch/TerraneStrata.cpp"
    "patch/TerraneStrata.hpp"
    "patch/TerraneWeld.cpp"
    "patch/TerraneWeld.hpp"
    "patch/VolcanoSites.cpp"
    "patch/VolcanoSites.hpp")
target_include_directories(planet_patch PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/patch")
target_include_directories(planet_patch PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(planet_patch PUBLIC foundation planet_descriptor planet_geo content_compiler)
target_compile_definitions(planet_patch PRIVATE "NOMINMAX")
set_target_properties(planet_patch PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_patch LIBRARY)

add_executable(PlanetPatchExtract
    "patch/patch_main.cpp")
target_link_libraries(PlanetPatchExtract PRIVATE planet_patch)
target_compile_definitions(PlanetPatchExtract PRIVATE "NOMINMAX")
set_target_properties(PlanetPatchExtract PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetPatchExtract LIBRARY)

# Host plumbing, I/O, archive, and M4 downscaling library for spherical climate (no RHI, no Vulkan).
add_library(planet_climate STATIC
    "climate/BiomeCohesion.cpp"
    "climate/BiomeCohesion.hpp"
    "climate/ClimateArchive.cpp"
    "climate/ClimateArchive.hpp"
    "climate/ClimateConstants.cpp"
    "climate/ClimateConstants.hpp"
    "climate/ClimateIo.cpp"
    "climate/ClimateIo.hpp"
    "climate/ClimateMath.cpp"
    "climate/ClimateMath.hpp"
    "climate/ClimateTypes.cpp"
    "climate/ClimateTypes.hpp"
    "climate/Insolation.cpp"
    "climate/Insolation.hpp"
    "climate/SphereMeshFV.cpp"
    "climate/SphereMeshFV.hpp"
    "climate/TileDownscale.cpp"
    "climate/TileDownscale.hpp")
target_include_directories(planet_climate PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/climate")
target_link_libraries(planet_climate PUBLIC foundation planet_descriptor planet_geo planet_patch)
target_compile_definitions(planet_climate PRIVATE "NOMINMAX")
if(MSVC)
    target_compile_options(planet_climate PRIVATE "/arch:AVX2")
endif()
set_target_properties(planet_climate PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_climate LIBRARY)

# GPU spherical climate solver library (PlanetClimate).
set(PLANET_CLIMATE_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/PlanetClimate")

lodestone_add_shader_cook(planet_climate_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/climate_cooked"
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv spirv-modern-mutable
    INCLUDE_DIRS "${PLANET_SOLVER_SHADER_DIR}"
    OPTIONS --O3 --g3
    MODULES "${PLANET_CLIMATE_SHADER_DIR}/ClimateSphere.slang")
set_target_properties(planet_climate_shaders PROPERTIES FOLDER "Applications/PlanetGen")

add_library(planet_climate_gpu STATIC
    "climate/ClimateKinds.cpp"
    "climate/ClimateKinds.hpp"
    "climate_gpu/ClimateGpuContext.cpp"
    "climate_gpu/ClimateGpuContext.hpp"
    "climate_gpu/ClimateGpuEnergyWinds.cpp"
    "climate_gpu/ClimateGpuEnergyWinds.hpp"
    "climate_gpu/ClimateGpuGraph.cpp"
    "climate_gpu/ClimateGpuGraph.hpp"
    "climate_gpu/ClimateGpuMoisture.cpp"
    "climate_gpu/ClimateGpuMoisture.hpp"
    "climate_gpu/ClimateGpuOps.cpp"
    "climate_gpu/ClimateGpuOps.hpp"
    "climate_gpu/ClimateGpuPacking.cpp"
    "climate_gpu/ClimateGpuRunner.cpp"
    "climate_gpu/ClimateGpuRunner.hpp"
    "climate_gpu/ClimateGpuTypes.hpp"
    "${PLANET_CLIMATE_SHADER_DIR}/ClimateSphere.slang"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/HeadlessBoot.hpp")
add_dependencies(planet_climate_gpu planet_climate_shaders)
target_include_directories(planet_climate_gpu PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/climate_gpu")
target_include_directories(planet_climate_gpu PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/climate_cooked"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")
target_link_libraries(planet_climate_gpu PUBLIC planet_climate planet_gpu_solver bootstrap_vulkan loom_vulkan content_compiler)
target_compile_definitions(planet_climate_gpu PRIVATE
    "NOMINMAX"
    "PLANET_CLIMATE_MANIFEST=\"$<TARGET_PROPERTY:planet_climate_shaders,LODESTONE_MANIFEST>\"")
set_target_properties(planet_climate_gpu PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(planet_climate_gpu LIBRARY)

add_executable(PlanetClimate
    "climate/climate_main.cpp")
target_link_libraries(PlanetClimate PRIVATE planet_climate planet_climate_gpu)
target_compile_definitions(PlanetClimate PRIVATE "NOMINMAX")
set_target_properties(PlanetClimate PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetClimate LIBRARY)

# Interactive starting-state planet editor (EditorUi + imgui_loom + shared planet_continuum_start).
lodestone_add_shader_cook(planet_start_editor_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/start_editor_cooked"
    TARGETS spirv
    MODULES "${IMGUI_LOOM_SHADER_MODULE}")
set_target_properties(planet_start_editor_shaders PROPERTIES FOLDER "Applications/PlanetGen")

add_executable(PlanetStartEditor
    "start_editor/start_editor_main.cpp"
    "start_editor/SimRunRunner.cpp"
    "start_editor/SimRunRunner.hpp"
    "start_editor/StartEditorUi.cpp"
    "start_editor/StartEditorUi.hpp"
    "start_editor/StartPreviewMap.cpp"
    "start_editor/StartPreviewMap.hpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/WindowedBoot.cpp"
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures/WindowedBoot.hpp")
add_dependencies(PlanetStartEditor planet_start_editor_shaders PlanetContinuumSphere)
target_include_directories(PlanetStartEditor PRIVATE
    "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures"
    "${PROJECT_SOURCE_DIR}/third_party/stb")
target_link_libraries(PlanetStartEditor PRIVATE
    planet_continuum_start
    editor_ui
    frame_capture
    imgui_module
    imgui_loom
    bootstrap_vulkan
    loom_vulkan
    loom_vulkan_platform
    platform_system)
target_compile_definitions(PlanetStartEditor PRIVATE
    "NOMINMAX"
    "PLANET_START_EDITOR_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\""
    "PLANET_START_EDITOR_MANIFEST=\"$<TARGET_PROPERTY:planet_start_editor_shaders,LODESTONE_MANIFEST>\"")
if(MSVC)
    target_compile_options(PlanetStartEditor PRIVATE "/arch:AVX2")
endif()
set_target_properties(PlanetStartEditor PROPERTIES FOLDER "Applications/PlanetGen" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
diamond_dogs_add_pch(PlanetStartEditor LIBRARY)
