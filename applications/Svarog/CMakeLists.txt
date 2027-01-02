lodestone_add_shader_cook(svarog_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME Svarog
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    POLICY_FILE "${COLOR_PIPE_COMPOSITE_POLICY_FILE}"
    INCLUDE_DIRS ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS}
    MODULES "${CMAKE_CURRENT_SOURCE_DIR}/SvarogScene.slang"
            "${IMGUI_LOOM_SHADER_MODULE}"
            "${COLOR_PIPE_COMPOSITE_SHADER_MODULE}"
            "${COLOR_PIPE_BLOOM_SHADER_MODULE}")
add_dependencies(svarog_shaders color_pipe_shader_data)
set_target_properties(svarog_shaders PROPERTIES FOLDER "Applications/Svarog")

add_executable(Svarog
    "main.cpp"
    "SvarogApp.cpp"
    "SvarogApp.hpp"
    "SvarogCamera.cpp"
    "SvarogCamera.hpp"
    "SvarogGizmo.cpp"
    "SvarogGizmo.hpp"
    "SvarogGraph.cpp"
    "SvarogGraph.hpp"
    "SvarogMeshes.cpp"
    "SvarogMeshes.hpp"
    "SvarogScene.slang"
    "SvarogViewport.cpp"
    "SvarogViewport.hpp"
)

target_include_directories(Svarog PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${PROJECT_SOURCE_DIR}/modules/PlatformSystem/include"
)

target_compile_definitions(Svarog PRIVATE
    "NOMINMAX"
    "SVAROG_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\""
    "SVAROG_MANIFEST=\"$<TARGET_PROPERTY:svarog_shaders,LODESTONE_MANIFEST>\""
)

target_link_libraries(Svarog PRIVATE
    agent_tools
    bootstrap_vulkan
    color_pipe
    editor_ui
    imgui_loom
    imgui_module
    input_system
    loom_vulkan
    loom_vulkan_platform
    ocean_camera
    platform_system
    verity
    verity_assets
    verity_tools
    verity_ui
    world_runtime
    world_types
)

set_target_properties(Svarog PROPERTIES
    FOLDER "Applications/Svarog"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
)
add_dependencies(Svarog svarog_shaders)
