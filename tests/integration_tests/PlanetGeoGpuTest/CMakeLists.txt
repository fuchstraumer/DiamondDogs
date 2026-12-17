# Cooks HealpixKernels.slang with ddHealpix (assets/shaders/common/Geo), runs it on the GPU headless, and compares the
# float face map with planet_geo's double precision map: the patch offsets at every quadtree level, and the absolute
# directions.

lodestone_add_shader_cook(planet_geo_gpu_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    INCLUDE_DIRS "${PLANET_GEO_SHADER_DIR}"
    MODULES "${CMAKE_CURRENT_SOURCE_DIR}/HealpixKernels.slang")
set_target_properties(planet_geo_gpu_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(PlanetGeoGpuTest
    "main.cpp"
    "HealpixKernels.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(PlanetGeoGpuTest planet_geo_gpu_test_shaders)
target_link_libraries(PlanetGeoGpuTest PRIVATE planet_geo bootstrap_vulkan)
target_compile_definitions(PlanetGeoGpuTest PRIVATE
    "PLANET_GEO_GPU_TEST_MANIFEST=\"$<TARGET_PROPERTY:planet_geo_gpu_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME PlanetGeoGpuTest COMMAND PlanetGeoGpuTest)
