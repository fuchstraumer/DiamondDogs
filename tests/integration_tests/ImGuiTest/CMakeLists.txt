# Windowed smoke test for ImGuiModule: the Dear ImGui demo window over a cleared swapchain image, drawn by the official
# Vulkan backend or by imgui_loom (--backend=loom)
lodestone_add_shader_cook(imgui_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    MODULES "${IMGUI_LOOM_SHADER_MODULE}")
set_target_properties(imgui_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(ImGuiTest
    "main.cpp"
    "ImGuiScene.hpp"
    "ImGuiScene.cpp"
    "ImGuiLoomRun.hpp"
    "ImGuiLoomRun.cpp"
    "../fixtures/VulkanScene.hpp"
    "../fixtures/VulkanScene.cpp"
    "../fixtures/FrameLimit.hpp"
    "../fixtures/FrameLimit.cpp"
    "../fixtures/ResizeTest.hpp"
    "../fixtures/ResizeTest.cpp"
    "../fixtures/WindowedBoot.hpp"
    "../fixtures/WindowedBoot.cpp"
)
add_dependencies(ImGuiTest imgui_test_shaders)
target_link_libraries(ImGuiTest PRIVATE imgui_module imgui_loom bootstrap_vulkan loom_vulkan loom_vulkan_platform frame_capture)
target_compile_definitions(ImGuiTest PRIVATE
    "IMGUI_TEST_MANIFEST=\"$<TARGET_PROPERTY:imgui_test_shaders,LODESTONE_MANIFEST>\"")
