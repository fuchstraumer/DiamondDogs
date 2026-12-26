set(PLANET_CONTINUUM_TEST_SOURCES
    test_mantle_schedule.cpp
)

add_unit_test_target(planet_continuum_tests
    "${PLANET_CONTINUUM_TEST_SOURCES}"
    "planet_continuum_start")
