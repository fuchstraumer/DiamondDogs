set(PLANET_CLIMATE_TEST_SOURCES
    test_planet_climate.cpp
)

add_unit_test_target(planet_climate_tests
    "${PLANET_CLIMATE_TEST_SOURCES}"
    "planet_climate;planet_climate_gpu")
