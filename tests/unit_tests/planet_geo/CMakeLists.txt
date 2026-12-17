set(PLANET_GEO_TEST_SOURCES
    test_main.cpp
    test_drainage.cpp
    test_healpix.cpp
    test_sphere_shape.cpp
    test_strata.cpp
)

add_unit_test_target(planet_geo_tests
    "${PLANET_GEO_TEST_SOURCES}"
    "planet_geo")
