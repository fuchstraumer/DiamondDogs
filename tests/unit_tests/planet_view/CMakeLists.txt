set(PLANET_VIEW_TEST_SOURCES
    test_main.cpp
    test_capture_import.cpp
    test_terrain_lod.cpp
)

add_unit_test_target(planet_view_tests
    "${PLANET_VIEW_TEST_SOURCES}"
    "planet_view_core")
