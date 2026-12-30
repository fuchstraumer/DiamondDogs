# NoiseLab: the noise graph editor, the first user of GraphDocument and of the node canvas in EditorUi. README.md
# explains the parts.
lodestone_add_shader_cook(noise_lab_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME NoiseLab
    HOST_TYPES "math/ShaderHostTypes.hpp"
    TARGETS spirv
    POLICY_FILE "${COLOR_PIPE_COMPOSITE_POLICY_FILE}"
    INCLUDE_DIRS ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS}
    # the composite's policy file has keys of the bloom module, so both are in the cook
    MODULES "${PROJECT_SOURCE_DIR}/assets/shaders/compute/NoiseLab/FieldPreview.slang"
            "${IMGUI_LOOM_SHADER_MODULE}"
            "${COLOR_PIPE_COMPOSITE_SHADER_MODULE}"
            "${COLOR_PIPE_BLOOM_SHADER_MODULE}"
            ${NOISE_NODE_SHADER_MODULES})
add_dependencies(noise_lab_shaders color_pipe_shader_data)
set_target_properties(noise_lab_shaders PROPERTIES FOLDER "Applications/NoiseLab")

add_executable(NoiseLab
    "src/main.cpp"
    "src/DocumentCanvas.cpp"
    "src/DocumentCanvas.hpp"
    "src/FileBar.cpp"
    "src/FileBar.hpp"
    "src/FileCommands.cpp"
    "src/FileCommands.hpp"
    "src/InspectorPanel.cpp"
    "src/InspectorPanel.hpp"
    "src/LabApp.cpp"
    "src/LabApp.hpp"
    "src/LabBoot.cpp"
    "src/LabBoot.hpp"
    "src/LabGraph.cpp"
    "src/LabGraph.hpp"
    "src/NodeInsert.cpp"
    "src/NodeInsert.hpp"
    "src/ParameterEdits.cpp"
    "src/ParameterEdits.hpp"
    "src/PointLists.cpp"
    "src/PointLists.hpp"
    "src/PreviewAtlas.cpp"
    "src/PreviewAtlas.hpp"
    "src/RandomEdits.cpp"
    "src/RandomEdits.hpp"
    "src/ScreenCapture.cpp"
    "src/ScreenCapture.hpp"
    "src/StarterGraph.cpp"
    "src/StarterGraph.hpp")
target_include_directories(NoiseLab PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${PROJECT_SOURCE_DIR}/modules/PlatformSystem/include")
target_compile_definitions(NoiseLab PRIVATE
    "NOMINMAX"
    "NOISE_LAB_FONT_DIR=\"${PROJECT_SOURCE_DIR}/assets/fonts\""
    "NOISE_LAB_MANIFEST=\"$<TARGET_PROPERTY:noise_lab_shaders,LODESTONE_MANIFEST>\"")
target_link_libraries(NoiseLab PRIVATE
    bootstrap_vulkan
    color_pipe
    editor_ui
    frame_capture
    graph_document_gpu
    imgui_loom
    imgui_module
    input_system
    loom_vulkan
    loom_vulkan_platform
    noise_kinds
    platform_system)
set_target_properties(NoiseLab PROPERTIES FOLDER "Applications/NoiseLab" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_dependencies(NoiseLab noise_lab_shaders)
