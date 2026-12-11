# GPU video encode: HEVC on the Vulkan video encode queue. video_encode owns the session and the stream;
# video_encode_loom adds the RGB to NV12 conversion to a Loom graph. README.md explains both.
ADD_MODULE(video_encode
    "include/BitstreamSink.hpp"
    "include/Encoder.hpp"
    "include/EncoderConfig.hpp"
    "include/VideoEncodeError.hpp"
    "include/VideoEncodeNeeds.hpp"
    "src/BitstreamSink.cpp"
    "src/Encoder.cpp"
    "src/FfmpegMuxSink.cpp"
    "src/HevcParameters.cpp"
    "src/HevcParameters.hpp"
    "src/VideoEncodeError.cpp"
    "src/VideoEncodeNeeds.cpp"
    "src/VideoFunctions.cpp"
    "src/VideoFunctions.hpp")

target_include_directories(video_encode PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(video_encode PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(video_encode PUBLIC rhi_resources rhi_system bootstrap)

ADD_MODULE(video_encode_loom
    "loom/include/VideoEncodeLoom.hpp"
    "loom/src/VideoEncodeLoom.cpp")

target_include_directories(video_encode_loom PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/loom/include")
target_link_libraries(video_encode_loom PUBLIC video_encode loom_vulkan)

# The module has no bundle of its own: a consumer adds this file to the MODULES of its cook, with
# VIDEO_ENCODE_SHADER_INCLUDE_DIRS (the shader imports ddColor) and a dependency on color_pipe_shader_data
set(VIDEO_ENCODE_SHADER_MODULE "${PROJECT_SOURCE_DIR}/assets/shaders/compute/VideoEncode/Nv12Conversion.slang"
    CACHE INTERNAL "The Nv12Conversion Slang module, for consumers to cook into their bundles")
set(VIDEO_ENCODE_SHADER_INCLUDE_DIRS "${COLOR_PIPE_SHADER_DIR};${COLOR_PIPE_GENERATED_SHADER_DIR}"
    CACHE INTERNAL "The INCLUDE_DIRS that a cook of Nv12Conversion needs")
diamond_dogs_register_shader_modules(
    MODULES "${VIDEO_ENCODE_SHADER_MODULE}"
    INCLUDE_DIRS ${VIDEO_ENCODE_SHADER_INCLUDE_DIRS}
    DEPENDS color_pipe_shader_data)
