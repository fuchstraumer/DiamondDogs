# Cooks MeshDecodeKernels.slang with ddMeshDecode (assets/shaders/common/ddMeshDecode.slang), runs every decoder
# function on the GPU headless for quantized, full, 16-bit, and 32-bit DDMR v1 cases, and compares each output with
# RuntimeMesh.hpp's CPU decoder.

lodestone_add_shader_cook(mesh_decode_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/assets/shaders/common"
    MODULES "${CMAKE_CURRENT_SOURCE_DIR}/MeshDecodeKernels.slang")
set_target_properties(mesh_decode_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(MeshDecodeTest
    "main.cpp"
    "MeshDecodeKernels.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(MeshDecodeTest mesh_decode_test_shaders)
target_link_libraries(MeshDecodeTest PRIVATE verity_cc bootstrap_vulkan)
target_compile_definitions(MeshDecodeTest PRIVATE
    "MESH_DECODE_TEST_MANIFEST=\"$<TARGET_PROPERTY:mesh_decode_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME MeshDecodeTest COMMAND MeshDecodeTest)
