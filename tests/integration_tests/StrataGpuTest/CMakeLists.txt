# Cooks StrataKernels.slang with ddStrata (assets/shaders/common/Geo), runs it on the GPU headless, and compares the
# float stratigraphy function with planet_geo's double reference (geo::EvaluateStrata).

lodestone_add_shader_cook(strata_gpu_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    INCLUDE_DIRS "${PLANET_GEO_SHADER_DIR}"
    MODULES "${CMAKE_CURRENT_SOURCE_DIR}/StrataKernels.slang")
set_target_properties(strata_gpu_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(StrataGpuTest
    "main.cpp"
    "StrataKernels.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(StrataGpuTest strata_gpu_test_shaders)
target_link_libraries(StrataGpuTest PRIVATE planet_geo bootstrap_vulkan)
target_compile_definitions(StrataGpuTest PRIVATE
    "STRATA_GPU_TEST_MANIFEST=\"$<TARGET_PROPERTY:strata_gpu_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME StrataGpuTest COMMAND StrataGpuTest)
