add_module(audio
    "include/AudioSystem.hpp"
    "src/AudioSystem.cpp"
    "src/SoundClip.cpp"
    "src/SoundClip.hpp"
    "src/VoicePool.cpp"
    "src/VoicePool.hpp")

target_include_directories(audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# no public header includes miniaudio
target_link_libraries(audio PRIVATE miniaudio)
