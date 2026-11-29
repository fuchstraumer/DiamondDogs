# GPU video encode end to end, headless: a Loom graph writes a synthetic RGB sequence and converts it to NV12 with
# modules/VideoEncode's pass, video::Encoder encodes HEVC on the video encode queue, ffmpeg muxes and decodes the
# stream, and every decoded plane is compared with the color_math reference by PSNR.
lodestone_add_shader_cook(video_encode_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    INCLUDE_DIRS ${VIDEO_ENCODE_SHADER_INCLUDE_DIRS}
    MODULES VideoEncodePatterns.slang "${VIDEO_ENCODE_SHADER_MODULE}")
# the conversion imports ddColor, which reads ddColorGenerated.slang
add_dependencies(video_encode_test_shaders color_pipe_shader_data)
set_target_properties(video_encode_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

ADD_INTEGRATION_TEST(VideoEncodeTest
    "main.cpp"
    "VideoEncodePatterns.slang"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
add_dependencies(VideoEncodeTest video_encode_test_shaders)
target_link_libraries(VideoEncodeTest PRIVATE bootstrap_vulkan loom_vulkan video_encode video_encode_loom color_math)
target_compile_definitions(VideoEncodeTest PRIVATE
    "VIDEO_ENCODE_TEST_MANIFEST=\"$<TARGET_PROPERTY:video_encode_test_shaders,LODESTONE_MANIFEST>\"")
# the generated host header, with the Params type of each entry point, sits beside the manifest
target_include_directories(VideoEncodeTest PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cooked")

add_test(NAME VideoEncodeTest COMMAND VideoEncodeTest)
