cmake_minimum_required(VERSION 3.10)

# Include Google Test
include(GoogleTest)
include("${PROJECT_SOURCE_DIR}/cmake/SchemaLock.cmake")

# Shared gtest/gmock main that silences Windows CRT/WER crash and assert dialogs.
add_library(dd_gtest_main STATIC dd_gtest_main.cpp)
target_include_directories(dd_gtest_main PRIVATE "${PROJECT_SOURCE_DIR}/foundation/include")
target_link_libraries(dd_gtest_main PUBLIC gtest gmock PRIVATE foundation)
set_target_properties(dd_gtest_main PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(dd_gtest_main PROPERTIES FOLDER "Tests/UnitTests")

# Common test settings
set(UNIT_TEST_COMPILE_OPTIONS)
set(UNIT_TEST_LINK_LIBRARIES dd_gtest_main gtest gmock)

if(MSVC)
    list(APPEND UNIT_TEST_COMPILE_OPTIONS
        "/arch:AVX2"
        $<$<CONFIG:RELEASE>:/Oi>
        $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
    if(DIAMOND_DOGS_COMPILER_IS_CL)
        list(APPEND UNIT_TEST_COMPILE_OPTIONS
            $<$<CONFIG:RELEASE>:/MP>
            $<$<CONFIG:RELWITHDEBINFO>:/MP>)
    endif()
    list(APPEND UNIT_TEST_LINK_LIBRARIES)
elseif(UNIX AND NOT EMSCRIPTEN)
    list(APPEND UNIT_TEST_COMPILE_OPTIONS "-std=c++23")
    list(APPEND UNIT_TEST_LINK_LIBRARIES "c++fs" "dl" "pthread")
endif()

# Helper function to create unit test targets
function(add_unit_test_target TARGET_NAME TEST_SOURCES LINK_LIBRARIES)
    add_executable(${TARGET_NAME} ${TEST_SOURCES})
    
    target_compile_options(${TARGET_NAME} PRIVATE ${UNIT_TEST_COMPILE_OPTIONS})
    
    # Include the generated header directory for SourcePaths.hpp
    target_include_directories(${TARGET_NAME} PRIVATE "${CMAKE_BINARY_DIR}/include")
    
    target_link_libraries(${TARGET_NAME} 
        ${UNIT_TEST_LINK_LIBRARIES}
        ${LINK_LIBRARIES})
        
    if(MSVC)
        target_compile_definitions(${TARGET_NAME} PRIVATE "NOMINMAX" "XM_AVX2_INTRINSICS_")
    endif()
    if(DIAMOND_DOGS_COMPILER_IS_CL)
        target_compile_definitions(${TARGET_NAME} PRIVATE "_XM_SVML_INTRINSICS_")
    endif()
    set_target_properties(${TARGET_NAME} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)

    if(EMSCRIPTEN)
        target_link_options(${TARGET_NAME} PRIVATE "-sENVIRONMENT=node")
    endif()
    set_target_properties(${TARGET_NAME} PROPERTIES FOLDER "Tests/UnitTests")
    diamond_dogs_add_pch(${TARGET_NAME} TEST)
    
    # Discover and register tests with CTest
    if(NOT EMSCRIPTEN)
        gtest_discover_tests(${TARGET_NAME})
    endif()
endfunction()

# Add subdirectories for each module's tests
add_subdirectory(foundation)
add_subdirectory(loom)
add_subdirectory(input_system)
add_subdirectory(ocean_camera)
add_subdirectory(content_compiler)
add_subdirectory(graph_document)
add_subdirectory(color_pipe)
add_subdirectory(planet_geo)
add_subdirectory(planet_view)
add_subdirectory(planet_patch)
add_subdirectory(planet_continuum)
add_subdirectory(planet_climate)
add_subdirectory(planet_erosion)
add_subdirectory(imgui_module)
add_subdirectory(planet_descriptor)
add_subdirectory(asset_types)
add_subdirectory(world_types)

if(NOT EMSCRIPTEN)
    add_subdirectory(rhi_system)
    add_subdirectory(platform_system) 
    add_subdirectory(resource_context)
    add_subdirectory(ocean_simulation)
    add_subdirectory(ocean_loom)
    add_subdirectory(agent_tools)
    add_subdirectory(audio)
    add_subdirectory(editor_ui)
    add_subdirectory(noise_lab)
    add_subdirectory(frame_capture)
    add_subdirectory(bootstrap)
    add_subdirectory(bootstrap_vulkan)
    add_subdirectory(video_encode)
    add_subdirectory(verity)
    add_subdirectory(verity_ui)
    add_subdirectory(svarog)
endif()
