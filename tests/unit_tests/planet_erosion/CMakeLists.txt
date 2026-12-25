set(PLANET_EROSION_TEST_SOURCES
    ReferenceLakes.cpp
    ReferenceLakes.hpp
    TestTerrain.cpp
    TestTerrain.hpp
    test_erosion_anchor.cpp
    test_erosion_flood.cpp
    test_erosion_inherited_lakes.cpp
    test_erosion_lakes.cpp
    test_erosion_planet.cpp
    test_erosion_rebound.cpp
    test_erosion_rocks.cpp
    test_erosion_volcanoes.cpp
)

add_unit_test_target(planet_erosion_tests
    "${PLANET_EROSION_TEST_SOURCES}"
    "planet_erosion_host")
