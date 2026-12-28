# Loom's async compute on a real device, headless: a chain that crosses between the compute and the graphics queue in
# both directions, against the CPU, with a compute queue and with the single-queue fallback.
lodestone_add_shader_cook(loom_async_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    MODULES ../LoomComputeTest/LoomHashFill.slang)
set_target_properties(loom_async_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomAsyncTest
    "main.cpp"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp"
    "../fixtures/DestroyAndWait.hpp"
    "../fixtures/DestroyAndWait.cpp")
add_dependencies(LoomAsyncTest loom_async_test_shaders)
target_link_libraries(LoomAsyncTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomAsyncTest PRIVATE
    "LOOM_ASYNC_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_async_test_shaders,LODESTONE_MANIFEST>\"")
target_include_directories(LoomAsyncTest PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cooked")

add_test(NAME LoomAsyncTest COMMAND LoomAsyncTest)
