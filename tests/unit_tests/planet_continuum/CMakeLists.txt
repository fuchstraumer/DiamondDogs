set(PLANET_CONTINUUM_TEST_SOURCES
    test_cell_split.cpp
    test_checkpoint.cpp
    test_flood.cpp
    test_lava.cpp
    test_mantle_schedule.cpp
    test_marker_split.cpp
    test_rivers.cpp
    test_timeline.cpp
    test_volcanoes.cpp
    test_waves.cpp
)

add_unit_test_target(planet_continuum_tests
    "${PLANET_CONTINUUM_TEST_SOURCES}"
    "planet_continuum_start")
