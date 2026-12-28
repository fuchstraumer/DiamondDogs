add_module(web_input_translation
    "include/WebInputTranslation.hpp"
    "src/WebInputTranslation.cpp")

target_include_directories(web_input_translation PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(web_input_translation PUBLIC
    input_system)

if(EMSCRIPTEN)
    add_module(web_platform
        "include/WebInputSource.hpp"
        "src/WebInputSource.cpp")

    target_include_directories(web_platform PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include")

    target_link_libraries(web_platform PUBLIC
        input_system
        web_input_translation
        foundation)
endif()
