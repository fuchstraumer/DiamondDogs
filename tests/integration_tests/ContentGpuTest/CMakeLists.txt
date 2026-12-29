# The content compiler's GPU kinds on a real device, headless: a graph file runs through the executor into one Loom
# graph, and every sample matches the CPU field kinds. Also an edit, an undo, two edits in one frame, a structure
# change, a size mismatch, and the re-supply that waits for ReferenceResource (CC-RR1).
lodestone_add_shader_cook(content_gpu_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    MODULES "${CC_GPU_FIELD_SHADER_MODULE}")
set_target_properties(content_gpu_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(ContentGpuTest
    "main.cpp"
    "ShaderRefusal.hpp"
    "ShaderRefusal.cpp"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(ContentGpuTest content_gpu_test_shaders)
target_link_libraries(ContentGpuTest PRIVATE bootstrap_vulkan content_compiler_gpu graph_document_gpu)
target_compile_definitions(ContentGpuTest PRIVATE
    "CONTENT_GPU_TEST_MANIFEST=\"$<TARGET_PROPERTY:content_gpu_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME ContentGpuTest COMMAND ContentGpuTest)
