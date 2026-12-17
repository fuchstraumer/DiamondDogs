# planet_geo: geometry for bodies at planet scale, with no GPU. HEALPix in the nested scheme and the surface shape
# interface (README.md). PlanetView uses it.
ADD_MODULE(planet_geo
    "include/geo/Drainage.hpp"
    "include/geo/Healpix.hpp"
    "include/geo/SphereShape.hpp"
    "include/geo/Strata.hpp"
    "include/geo/SurfaceShape.hpp"
    "src/Drainage.cpp"
    "src/Healpix.cpp"
    "src/SphereShape.cpp"
    "src/Strata.cpp")

target_include_directories(planet_geo PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/foundation/include")
target_link_libraries(planet_geo PUBLIC foundation)

# ddHealpix (the float face map) and ddStrata (the stratigraphy function) for the GPU. A cook that imports them adds
# this folder to INCLUDE_DIRS
set(PLANET_GEO_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/common/Geo"
    CACHE INTERNAL "The folder of the ddHealpix and ddStrata Slang modules")
