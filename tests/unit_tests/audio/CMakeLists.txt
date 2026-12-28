cmake_minimum_required(VERSION 3.10)

set(AUDIO_TEST_SOURCES
    test_main.cpp
    test_audio_system.cpp
    test_miniaudio.cpp
)

add_unit_test_target(audio_tests
    "${AUDIO_TEST_SOURCES}"
    "audio;miniaudio")
