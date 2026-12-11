cmake_minimum_required(VERSION 3.10)

# The parts of modules/VideoEncode that need no device: the parameter choices, the parameter sets, the GOP plan and
# the Annex-B file sink
set(VIDEO_ENCODE_TEST_SOURCES
    test_bitstream_sink.cpp
    test_hevc_parameters.cpp
)

add_unit_test_target(video_encode_tests
    "${VIDEO_ENCODE_TEST_SOURCES}"
    "video_encode")
target_include_directories(video_encode_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/VideoEncode/src")
