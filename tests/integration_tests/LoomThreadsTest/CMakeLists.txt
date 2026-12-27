# Two Loom graphs on two threads, headless: Compile, Realize and the destructor at the same time, against the CPU, and
# the warning for a graph whose timeline the ResourceContext does not register (LM709). Then RealizeInputs::SoleQueue: a
# graph that finishes while the general queue is blocked, two graphs that tick at the same time, and the refusals.
lodestone_add_shader_cook(loom_threads_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    # LoomFrameWords imports LoomFrame
    INCLUDE_DIRS "${LOOM_SHADER_DIR}"
    MODULES ../LoomComputeTest/LoomHashFill.slang LoomFrameWords.slang)
set_target_properties(loom_threads_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomThreadsTest
    "main.cpp"
    "LoomFrameWords.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(LoomThreadsTest loom_threads_test_shaders)
target_link_libraries(LoomThreadsTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomThreadsTest PRIVATE
    "LOOM_THREADS_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_threads_test_shaders,LODESTONE_MANIFEST>\"")
target_include_directories(LoomThreadsTest PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cooked")

add_test(NAME LoomThreadsTest COMMAND LoomThreadsTest)
