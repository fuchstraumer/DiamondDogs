cmake_minimum_required(VERSION 3.10)

# no GPU: this tests the sea state descriptor
set(SEA_STATE_TEST_SOURCES
    test_sea_state.cpp
)

add_unit_test_target(sea_state_tests
    "${SEA_STATE_TEST_SOURCES}"
    "ocean_simulation")
