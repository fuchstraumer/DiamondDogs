cmake_minimum_required(VERSION 3.10)

set(VERITY_UI_TEST_SOURCES
    test_asset_browser_panel.cpp
    test_verity_proposal_sink.cpp
)

add_unit_test_target(verity_ui_tests
    "${VERITY_UI_TEST_SOURCES}"
    "verity_ui;verity;editor_ui")

target_include_directories(verity_ui_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/Verity/ui/include"
    "${CMAKE_SOURCE_DIR}/modules/Verity/include"
    "${CMAKE_SOURCE_DIR}/modules/Verity/types/include"
    "${CMAKE_SOURCE_DIR}/modules/EditorUi/include"
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_SOURCE_DIR}/third_party/imgui"
    "${CMAKE_SOURCE_DIR}/third_party/json/include")
