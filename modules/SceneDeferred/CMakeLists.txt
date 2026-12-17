# The shared opaque deferred scene (README.md): the GBuffer and its clear, tile classification, the lighting classes,
# and the temporal passes (TAA, auto exposure).
set(SCENE_DEFERRED_SHADER_MODULES
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/scene/SceneDeferred.slang"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/scene/SceneTemporal.slang"
    CACHE INTERNAL "The SceneDeferred Slang modules")

set(SCENE_DEFERRED_INCLUDE_DIRS
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/scene"
    "${PROJECT_SOURCE_DIR}/assets/shaders/common/Lighting"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean"
    "${PROJECT_SOURCE_DIR}/assets/shaders/common"
    ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS}
    CACHE INTERNAL "Include directories needed to cook the SceneDeferred modules")

lodestone_add_shader_cook(scene_deferred_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME SceneDeferred
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    INCLUDE_DIRS ${SCENE_DEFERRED_INCLUDE_DIRS}
    MODULES ${SCENE_DEFERRED_SHADER_MODULES})
add_dependencies(scene_deferred_shaders color_pipe_shader_data)
set_target_properties(scene_deferred_shaders PROPERTIES FOLDER "Modules")

diamond_dogs_register_shader_modules(
    MODULES ${SCENE_DEFERRED_SHADER_MODULES}
    INCLUDE_DIRS ${SCENE_DEFERRED_INCLUDE_DIRS}
    DEPENDS color_pipe_shader_data)

ADD_MODULE(scene_deferred_loom
    "include/SceneDeferredLoom.hpp"
    "include/SceneGBufferLayout.hpp"
    "include/TemporalLoom.hpp"
    "src/SceneDeferredLoom.cpp"
    "src/TemporalLoom.cpp")

target_include_directories(scene_deferred_loom PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked")
target_link_libraries(scene_deferred_loom PUBLIC loom_vulkan lodestone::client_library)
add_dependencies(scene_deferred_loom scene_deferred_shaders)
