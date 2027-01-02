# Textures and samplers through descriptor handles, headless: one graph with bound descriptors (spirv) and with handles
# (spirv-modern-mutable), then tiles whose handles the shader reads from a buffer. Every word is compared with the CPU.
lodestone_add_shader_cook(loom_handle_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv spirv-modern-mutable
    HOST_TYPES "math/ShaderHostTypes.hpp"
    MODULES LoomHandles.slang)
set_target_properties(loom_handle_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

# a handle in a buffer has no bound form, so this module has one profile
lodestone_add_shader_cook(loom_tile_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked_tiles"
    TARGETS spirv-modern-mutable
    HOST_TYPES "math/ShaderHostTypes.hpp"
    MODULES LoomTiles.slang)
set_target_properties(loom_tile_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(LoomHandleTest
    "main.cpp"
    "HandleTestSupport.hpp"
    "HandleTestSupport.cpp"
    "TileScenario.hpp"
    "TileScenario.cpp"
    "LoomHandles.slang"
    "LoomTiles.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp"
    "../fixtures/DestroyAndWait.hpp"
    "../fixtures/DestroyAndWait.cpp")
add_dependencies(LoomHandleTest loom_handle_test_shaders loom_tile_test_shaders)
target_link_libraries(LoomHandleTest PRIVATE bootstrap_vulkan loom_vulkan)
target_compile_definitions(LoomHandleTest PRIVATE
    "LOOM_HANDLE_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_handle_test_shaders,LODESTONE_MANIFEST>\""
    "LOOM_TILE_TEST_MANIFEST=\"$<TARGET_PROPERTY:loom_tile_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME LoomHandleTest COMMAND LoomHandleTest)
