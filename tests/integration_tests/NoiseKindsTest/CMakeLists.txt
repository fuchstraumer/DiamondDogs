# The nodes of the noise editor on a real device, headless: a graph document runs through cc, and every sample is compared
# with a reference in double that shares no code with the shaders.
lodestone_add_shader_cook(noise_kinds_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    MODULES ${NOISE_NODE_SHADER_MODULES})
set_target_properties(noise_kinds_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(NoiseKindsTest
    "main.cpp"
    "NoiseReference.hpp"
    "NoiseReference.cpp"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(NoiseKindsTest noise_kinds_test_shaders)
target_link_libraries(NoiseKindsTest PRIVATE bootstrap_vulkan noise_kinds graph_document_gpu)
target_compile_definitions(NoiseKindsTest PRIVATE
    "NOISE_KINDS_TEST_MANIFEST=\"$<TARGET_PROPERTY:noise_kinds_test_shaders,LODESTONE_MANIFEST>\"")

add_test(NAME NoiseKindsTest COMMAND NoiseKindsTest)
