cmake_minimum_required(VERSION 3.10)

# no GPU: this tests the sea state descriptor, and OceanFft's Sea State editor pieces that need no window
set(SEA_STATE_TEST_SOURCES
    test_sea_state.cpp
    test_sea_state_editor.cpp
    "${CMAKE_SOURCE_DIR}/applications/OceanFft/SeaStateEditor.cpp"
)

add_unit_test_target(sea_state_tests
    "${SEA_STATE_TEST_SOURCES}"
    "ocean_simulation;editor_ui")

target_include_directories(sea_state_tests PRIVATE "${CMAKE_SOURCE_DIR}/applications/OceanFft")
