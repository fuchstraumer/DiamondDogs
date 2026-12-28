# Loom's graph-declared image views on the GPU: two plane views of one imported NV12 image, written with
# DispatchThreadsOver each view and read back through a sampling pass, headless.
lodestone_add_shader_cook(loom_view_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    MODULES LoomViews.slang)
set_target_properties(loom_view_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomViewTest
    "main.cpp"
    "LoomViews.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp"
    "../fixtures/DestroyAndWait.hpp"
    "../fixtures/DestroyAndWait.cpp")
add_dependencies(LoomViewTest loom_view_test_shaders)
target_link_libraries(LoomViewTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomViewTest PRIVATE
    "LOOM_VIEW_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_view_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME LoomViewTest COMMAND LoomViewTest)
