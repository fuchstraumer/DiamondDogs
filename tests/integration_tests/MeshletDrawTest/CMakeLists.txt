lodestone_add_shader_cook(meshlet_draw_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    INCLUDE_DIRS
        "${PROJECT_SOURCE_DIR}/assets/shaders/common"
        "${PROJECT_SOURCE_DIR}/assets/shaders/compute/MeshDraw"
    MODULES
        "${PROJECT_SOURCE_DIR}/assets/shaders/compute/MeshDraw/MeshDrawCommon.slang"
        "${PROJECT_SOURCE_DIR}/assets/shaders/compute/MeshDraw/MeshDrawKernels.slang"
        "${PROJECT_SOURCE_DIR}/assets/shaders/compute/MeshDraw/MeshDrawRaster.slang"
        "${PROJECT_SOURCE_DIR}/assets/shaders/compute/MeshDraw/MeshDrawSmoke.slang")
set_target_properties(meshlet_draw_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(MeshletDrawTest
    "main.cpp"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(MeshletDrawTest meshlet_draw_test_shaders)
target_link_libraries(MeshletDrawTest PRIVATE verity_cc loom_vulkan bootstrap_vulkan)
target_compile_definitions(MeshletDrawTest PRIVATE
    "MESHLET_DRAW_TEST_MANIFEST=\"$<TARGET_PROPERTY:meshlet_draw_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME MeshletDrawTest COMMAND MeshletDrawTest)
