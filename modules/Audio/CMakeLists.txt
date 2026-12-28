add_module(audio
    "include/AudioSettings.hpp"
    "include/AudioSettings.reflect.hpp"
    "include/AudioSystem.hpp"
    "src/AudioSettings.cpp"
    "src/AudioSystem.cpp"
    "src/SoundClip.cpp"
    "src/SoundClip.hpp")

target_include_directories(audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# no public header includes miniaudio
target_link_libraries(audio PRIVATE miniaudio)
