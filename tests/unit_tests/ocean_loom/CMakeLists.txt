cmake_minimum_required(VERSION 3.10)

# no GPU: the Loom port's settings descriptors, frame data builders and clock
set(OCEAN_LOOM_TEST_SOURCES
    test_main.cpp
    test_clock.cpp
    test_foam_stepper.cpp
    test_frame_data.cpp
    test_settings.cpp
)

add_unit_test_target(ocean_loom_tests
    "${OCEAN_LOOM_TEST_SOURCES}"
    "ocean_loom_frame")
