# planet_geo: geometry for bodies at planet scale, with no GPU. HEALPix in the nested scheme and the surface shape
# interface (README.md). PlanetView uses it.
ADD_MODULE(planet_geo
    "include/geo/Healpix.hpp"
    "include/geo/SphereShape.hpp"
    "include/geo/SurfaceShape.hpp"
    "src/Healpix.cpp"
    "src/SphereShape.cpp")

target_include_directories(planet_geo PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/foundation/include")
target_link_libraries(planet_geo PUBLIC foundation)
