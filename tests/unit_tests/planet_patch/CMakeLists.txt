set(PLANET_PATCH_TEST_SOURCES
    test_planet_patch.cpp
)

add_unit_test_target(planet_patch_tests
    "${PLANET_PATCH_TEST_SOURCES}"
    "planet_patch")
