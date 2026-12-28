# Times the same reads and copies through a bound buffer, through a buffer device address, and through an address with
# Aligned 16, on the graphics queue. It checks every result against the CPU, and it prints a table. The timings have no
# pass or fail limit.
lodestone_add_shader_cook(address_benchmark_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv-modern-mutable
    OPTIONS --O3
    MODULES AddressBenchmark.slang)
set_target_properties(address_benchmark_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(AddressBenchmark
    "main.cpp"
    "AddressBenchmark.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
target_link_libraries(AddressBenchmark PRIVATE bootstrap_vulkan)
add_dependencies(AddressBenchmark address_benchmark_shaders)
target_compile_definitions(AddressBenchmark PRIVATE
    "ADDRESS_BENCHMARK_MANIFEST=\"$<TARGET_PROPERTY:address_benchmark_shaders,LODESTONE_MANIFEST>\"")
