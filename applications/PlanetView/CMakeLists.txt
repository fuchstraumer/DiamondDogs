# PlanetView: the planet viewer. Planet data goes in (PlanetGen captures today), render output comes out. README.md
# explains the parts; docs/planetgen-terrain-plan.md has the plan.
add_library(planet_view_core STATIC
    "src/PlanetCamera.cpp"
    "src/PlanetCamera.hpp"
    "src/CaptureImport.cpp"
    "src/CaptureImport.hpp"
    "src/Drainage.cpp"
    "src/Drainage.hpp"
    "src/TerrainLod.cpp"
    "src/TerrainLod.hpp"
    "src/ViewOptions.cpp"
    "src/ViewOptions.hpp")
target_include_directories(planet_view_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(planet_view_core PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(planet_view_core PUBLIC planet_geo)
target_compile_definitions(planet_view_core PRIVATE "NOMINMAX")
set_target_properties(planet_view_core PROPERTIES FOLDER "Applications/PlanetView" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)

# The app bundle: the terrain shader, cooked with every registered module (SceneDeferred, Atmosphere, ColorPipe, ...)
diamond_dogs_add_shader_cook(planet_view_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME PlanetView
    HOST_TYPES "math/ShaderHostTypes.hpp"
    OPTIONS --O3 --g3
    INCLUDE_DIRS "${PLANET_GEO_SHADER_DIR}" "${PROJECT_SOURCE_DIR}/assets/shaders/shading/scene"
    MODULES "${PROJECT_SOURCE_DIR}/assets/shaders/shading/planet/PlanetTerrain.slang"
            "${PROJECT_SOURCE_DIR}/assets/shaders/shading/planet/PlanetStars.slang")
set_target_properties(planet_view_shaders PROPERTIES FOLDER "Applications/PlanetView")

set(PLANET_VIEW_BUNDLE "$<TARGET_PROPERTY:planet_view_shaders,LODESTONE_MANIFEST>")
set(PLANET_VIEW_BUNDLE_COPY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/PlanetView.ldmanifest")
add_custom_command(
    OUTPUT "${PLANET_VIEW_BUNDLE_COPY}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PLANET_VIEW_BUNDLE}" "${PLANET_VIEW_BUNDLE_COPY}"
    DEPENDS "${PLANET_VIEW_BUNDLE}" planet_view_shaders
    COMMENT "Copying the PlanetView shader bundle next to the executable"
    VERBATIM)
add_custom_target(planet_view_bundle_copy DEPENDS "${PLANET_VIEW_BUNDLE_COPY}")
set_target_properties(planet_view_bundle_copy PROPERTIES FOLDER "Applications/PlanetView")

set(DIAMOND_DOGS_TEST_FIXTURES "${PROJECT_SOURCE_DIR}/tests/integration_tests/fixtures")

add_executable(PlanetView
    "src/main.cpp"
    "src/PlanetGraph.cpp"
    "src/PlanetGraph.hpp"
    "src/PlanetSky.cpp"
    "src/PlanetSky.hpp"
    "src/TerrainLoom.cpp"
    "src/TerrainLoom.hpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/WindowedBoot.cpp"
    "${DIAMOND_DOGS_TEST_FIXTURES}/WindowedBoot.hpp")
target_include_directories(PlanetView PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${DIAMOND_DOGS_TEST_FIXTURES}"
    "${PROJECT_SOURCE_DIR}/modules/PlatformSystem/include")
target_compile_definitions(PlanetView PRIVATE
    "NOMINMAX"
    "PLANET_VIEW_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\""
    "PLANET_VIEW_MANIFEST=\"${PLANET_VIEW_BUNDLE}\"")
target_link_libraries(PlanetView PRIVATE
    planet_view_core
    atmosphere_loom
    bootstrap_vulkan
    color_pipe
    frame_capture
    gli
    imgui_module
    loom_vulkan
    loom_vulkan_platform
    platform_system
    scene_deferred_loom
    ${Vulkan_LIBRARY})
set_target_properties(PlanetView PROPERTIES FOLDER "Applications/PlanetView" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_dependencies(PlanetView planet_view_shaders planet_view_bundle_copy)
