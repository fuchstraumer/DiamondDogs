cmake_minimum_required(VERSION 3.10)

# The UI tick policy is header-only and takes no ImGui, so this test links no ImGui and opens no window
add_unit_test_target(imgui_module_tests
    "test_ui_tick_policy.cpp"
    "")

target_include_directories(imgui_module_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/ImGuiModule/include")
