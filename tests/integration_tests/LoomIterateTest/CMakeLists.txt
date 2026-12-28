# The worked example of Loom's iterated passes: a ping-pong prefix sum and an in-place bitonic sort, each an
# AddIterated family, fired by one pass group. Headless; every output word is compared with the CPU.
lodestone_add_shader_cook(loom_iterate_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    MODULES LoomIterate.slang)
set_target_properties(loom_iterate_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomIterateTest
    "main.cpp"
    "LoomIterate.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp"
    "../fixtures/DestroyAndWait.hpp"
    "../fixtures/DestroyAndWait.cpp")
add_dependencies(LoomIterateTest loom_iterate_test_shaders)
target_link_libraries(LoomIterateTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomIterateTest PRIVATE
    "LOOM_ITERATE_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_iterate_test_shaders,LODESTONE_MANIFEST>\"")
# the generated host header, with the Params type of each entry point, sits beside the manifest
target_include_directories(LoomIterateTest PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cooked")

add_test(NAME LoomIterateTest COMMAND LoomIterateTest)
