cmake_minimum_required(VERSION 3.10)

# Rendering Context unit tests
set(RENDERING_CONTEXT_TEST_SOURCES
    CountingAllocator.cpp
    CountingAllocator.hpp
    CountingAllocatorPlatform.hpp
    TestCommandBuffer.cpp
    TestDeviceFault.cpp
    TestGpuTimeline.cpp
    TestGpuTimers.cpp
    TestExecutableStatistics.cpp
    TestMain.cpp
    TestRhiSystem.cpp
    TestRhiSystemStart.cpp
    TestShaderBinaryCache.cpp
    TestShaderBundle.cpp
    TestShaderProgram.cpp
    ../fixtures/StartTestRhi.hpp
    ../fixtures/StartTestRhi.cpp)

if(WIN32)
    list(APPEND RENDERING_CONTEXT_TEST_SOURCES CountingAllocatorWin32.cpp)
else()
    list(APPEND RENDERING_CONTEXT_TEST_SOURCES CountingAllocatorPosix.cpp)
endif()

# Create test target
add_unit_test_target(rhi_system_tests 
    "${RENDERING_CONTEXT_TEST_SOURCES}"
    "foundation;rhi_system")

# Set include directories for rendering context tests
target_include_directories(rhi_system_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/RhiSystem/include/core"
    "${CMAKE_SOURCE_DIR}/modules/RhiSystem/include/objects"
    "${CMAKE_SOURCE_DIR}/modules/RhiSystem/include/shaders"
    # TestRhiSystemStart tests the device planner, which is internal to rhi_system
    "${CMAKE_SOURCE_DIR}/modules/RhiSystem/src/core"
    "${CMAKE_SOURCE_DIR}/tests/unit_tests/fixtures"
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_SOURCE_DIR}/third_party"
    "${CMAKE_SOURCE_DIR}/third_party/json/include"
    ${Vulkan_INCLUDE_DIR})

# TestShaderBundle opens the HashFill bundle that ComputeManifestTest cooks, with no device
add_dependencies(rhi_system_tests compute_manifest_test_shaders)
target_compile_definitions(rhi_system_tests PRIVATE
    "HASH_FILL_BUNDLE=\"$<TARGET_PROPERTY:compute_manifest_test_shaders,LODESTONE_MANIFEST>\"")
