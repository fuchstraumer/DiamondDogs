cmake_minimum_required(VERSION 3.10)

# The parts of NoiseLab that have logic and need no window and no device.
set(NOISE_LAB_SOURCE_DIR "${PROJECT_SOURCE_DIR}/applications/NoiseLab/src")
set(GRAPH_DOCUMENT_TEST_DIR "${PROJECT_SOURCE_DIR}/tests/unit_tests/graph_document")
set(NOISE_LAB_TEST_SOURCES
    test_main.cpp
    test_noise_lab.cpp
    "${GRAPH_DOCUMENT_TEST_DIR}/test_document_kinds.cpp"
    test_file_commands.cpp
    "${NOISE_LAB_SOURCE_DIR}/FileBar.cpp"
    "${NOISE_LAB_SOURCE_DIR}/FileCommands.cpp"
    "${NOISE_LAB_SOURCE_DIR}/InspectorPanel.cpp"
    "${NOISE_LAB_SOURCE_DIR}/NodeInsert.cpp"
    "${NOISE_LAB_SOURCE_DIR}/ParameterEdits.cpp"
    "${NOISE_LAB_SOURCE_DIR}/PointLists.cpp")

add_unit_test_target(noise_lab_tests
    "${NOISE_LAB_TEST_SOURCES}"
    "graph_document;editor_ui;noise_kinds")
target_include_directories(noise_lab_tests PRIVATE
    "${NOISE_LAB_SOURCE_DIR}"
    "${GRAPH_DOCUMENT_TEST_DIR}")
