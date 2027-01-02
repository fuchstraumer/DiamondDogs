cmake_minimum_required(VERSION 3.10)

# RhiResources unit tests. These run against a real headless device with full validation
set(RESOURCE_CONTEXT_TEST_SOURCES
    test_main.cpp
    ResourceContextFixture.hpp
    ResourceContextFixture.cpp
    test_buffers.cpp
    test_map_batches.cpp
    test_device_address.cpp
    test_regions.cpp
    test_images.cpp
    test_concurrency.cpp
    test_retirement.cpp
    test_futures.cpp
    test_handoff.cpp
    test_placement.cpp
    test_transfer_sets.cpp
    test_waits.cpp
    test_staging_ring.cpp
    test_memory_budget.cpp
    test_memory_priority.cpp
    test_description.cpp
    test_barriers.cpp
    test_reference_resource.cpp
    test_image_views.cpp
    test_video_resources.cpp
    TestEnv.hpp
    ../fixtures/StartTestRhi.hpp
    ../fixtures/StartTestRhi.cpp
)

if(WIN32)
    list(APPEND RESOURCE_CONTEXT_TEST_SOURCES TestEnvWin32.cpp)
else()
    list(APPEND RESOURCE_CONTEXT_TEST_SOURCES TestEnvPosix.cpp)
endif()

set(resource_context_test_link_targets
    foundation
    rhi_system
    rhi_resources
    # VulkanConversions.hpp includes the VMA header
    VulkanMemoryAllocator)

add_unit_test_target(resource_context_tests
    "${RESOURCE_CONTEXT_TEST_SOURCES}"
    "${resource_context_test_link_targets}")

target_include_directories(resource_context_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/tests/unit_tests/fixtures"
    # test_device_address.cpp calls BufferMemoryAlignment, which is private to the module
    "${CMAKE_SOURCE_DIR}/modules/RhiResources/src")
