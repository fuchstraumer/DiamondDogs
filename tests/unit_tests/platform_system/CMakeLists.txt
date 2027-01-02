cmake_minimum_required(VERSION 3.10)

set(PLATFORM_SYSTEM_TEST_SOURCES
    TestMain.cpp
    TestPlatformSystem.cpp
    TestSwapchain.cpp
    TestGlfwInput.cpp
    TestEdidRange.cpp)

if(WIN32)
    list(APPEND PLATFORM_SYSTEM_TEST_SOURCES TestFileDialog.cpp)
endif()

add_unit_test_target(platform_system_tests
    "${PLATFORM_SYSTEM_TEST_SOURCES}"
    "platform_system;input_system;foundation;rhi_system;glfw;${Vulkan_LIBRARY}")

target_include_directories(platform_system_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/PlatformSystem/include"
    "${CMAKE_SOURCE_DIR}/modules/PlatformSystem/src"
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_SOURCE_DIR}/third_party"
    "${Vulkan_INCLUDE_DIR}")
