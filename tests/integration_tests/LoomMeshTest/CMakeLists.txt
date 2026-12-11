# Loom's mesh draws on the GPU, headless: a task stage that culls, a mesh stage that makes the triangles, into an
# image that a Record pass copies out, every pixel against the CPU. loom_tests cooks the same source.
lodestone_add_shader_cook(loom_mesh_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    MODULES LoomMesh.slang)
set_target_properties(loom_mesh_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomMeshTest
    "main.cpp"
    "LoomMesh.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(LoomMeshTest loom_mesh_test_shaders)
target_link_libraries(LoomMeshTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomMeshTest PRIVATE
    "LOOM_MESH_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_mesh_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME LoomMeshTest COMMAND LoomMeshTest)
