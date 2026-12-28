set(PLANET_DESCRIPTOR_TEST_SOURCES
    test_planet_descriptor.cpp
)

add_unit_test_target(planet_descriptor_tests
    "${PLANET_DESCRIPTOR_TEST_SOURCES}"
    "planet_descriptor")
target_compile_definitions(planet_descriptor_tests PRIVATE
    "PLANET_WORLDS_DIR=\"${PROJECT_SOURCE_DIR}/applications/PlanetGen/descriptor/worlds\"")
