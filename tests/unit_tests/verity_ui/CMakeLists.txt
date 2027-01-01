cmake_minimum_required(VERSION 3.10)

set(VERITY_UI_TEST_SOURCES
    test_asset_browser_panel.cpp
    test_cook_health_panel.cpp
    test_verity_proposal_sink.cpp
    test_world_ui.cpp
)

add_unit_test_target(verity_ui_tests
    "${VERITY_UI_TEST_SOURCES}"
    "verity_ui;verity_assets;verity;content_compiler;editor_ui;world_runtime;world_types")

target_include_directories(verity_ui_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/Verity/ui/include"
    "${CMAKE_SOURCE_DIR}/modules/Verity/assets/include"
    "${CMAKE_SOURCE_DIR}/modules/Verity/include"
    "${CMAKE_SOURCE_DIR}/modules/Verity/types/include"
    "${CMAKE_SOURCE_DIR}/modules/World/include"
    "${CMAKE_SOURCE_DIR}/modules/World/runtime/include"
    "${CMAKE_SOURCE_DIR}/modules/ContentCompiler/include"
    "${CMAKE_SOURCE_DIR}/modules/EditorUi/include"
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_SOURCE_DIR}/third_party/imgui"
    "${CMAKE_SOURCE_DIR}/third_party/json/include")

if(WIN32)
    add_dependencies(verity_ui_tests tool_helper)
    target_compile_definitions(verity_ui_tests PRIVATE
        "VERITY_UI_TOOL_HELPER_FOLDER=\"$<TARGET_FILE_DIR:tool_helper>\"")
endif()
