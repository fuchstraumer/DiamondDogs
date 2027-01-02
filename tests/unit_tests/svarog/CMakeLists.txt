cmake_minimum_required(VERSION 3.10)

set(SVAROG_CAMERA_TEST_SOURCES
    test_camera_controls.cpp
    "${PROJECT_SOURCE_DIR}/applications/Svarog/SvarogCamera.cpp"
)

add_unit_test_target(svarog_camera_tests
    "${SVAROG_CAMERA_TEST_SOURCES}"
    "ocean_camera;input_system;world_types")

target_include_directories(svarog_camera_tests PRIVATE "${PROJECT_SOURCE_DIR}/applications/Svarog")
