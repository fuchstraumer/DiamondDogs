cmake_minimum_required(VERSION 3.10)

# Foundation unit tests
set(FOUNDATION_TEST_SOURCES
    test_main.cpp

    # Async tests
    async/test_post_and_yield.cpp
    async/test_task_scheduler.cpp

    # CLI tests
    cli/test_command_line.cpp

    # Content key tests
    content/test_bytes_sink.cpp
    content/test_encode.cpp
    content/test_encode_erased.cpp
    content/test_json_decode.cpp
    content/test_json_sink.cpp
    content/test_keys.cpp
    content/test_text_sink.cpp

    # Reflection tests
    reflect/test_describe.cpp
    reflect/test_finite_check.cpp
    reflect/test_schema_hash.cpp
    reflect/test_type_info.cpp
    reflect/test_value_access.cpp

    # IO tests
    io/test_text_file.cpp

    # Timing tests
    timing/test_frame_limiter.cpp
    timing/test_frame_pacer.cpp
    timing/test_high_resolution_wait.cpp
    timing/test_monotonic_clock.cpp

    # Container tests
    containers/LifetimeTracked.cpp
    containers/test_dense_hash_map.cpp
    containers/test_lru_cache.cpp
    containers/test_ring_allocator.cpp
    containers/test_small_vector.cpp
    
    # Utility tests
    utility/test_delegate.cpp
    utility/test_multicast_delegate.cpp
    utility/test_tagged_bool.cpp
    utility/test_xxhash.cpp
    
    # Math tests
    math/MathTests.cpp
    math/MathStorageTests.cpp
    math/MathDoubleSimdTests.cpp
    math/MathWideTests.cpp
    math/BatchTests.cpp
    math/MathBitsTests.cpp
)

if(NOT EMSCRIPTEN)
    list(APPEND FOUNDATION_TEST_SOURCES
        async/test_frame_heap.cpp
        async/test_worker_threads.cpp
        containers/test_mwsr_queue.cpp
        containers/test_spsc_ring.cpp
        io/test_mapped_file.cpp
        io/test_os_primitives.cpp
        net/test_socket.cpp
        system/test_memory_info.cpp
        threading/test_atomic128.cpp
        threading/test_cpu_topology.cpp
        threading/test_critical_section.cpp
        threading/test_srw_lock.cpp
        threading/test_exponential_backoff_sleeper.cpp
        utility/test_mimalloc_override.cpp
        utility/test_source_paths.cpp
    )
    if(WIN32)
        list(APPEND FOUNDATION_TEST_SOURCES process/test_child_process.cpp)
    elseif(UNIX)
        list(APPEND FOUNDATION_TEST_SOURCES process/test_child_process_posix.cpp)
    endif()
endif()

# The shared PCH includes DirectXMath.h, which would hide a SIMD include in MathStorage.hpp.
# This file must compile without it.
set_source_files_properties(math/MathStorageTests.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# Create test target
add_unit_test_target(foundation_tests 
    "${FOUNDATION_TEST_SOURCES}"
    "foundation")

# The same differential tests with the scalar backends forced, so every backend meets one reference. No foundation
# source uses Batch or MathDouble (they are header-only), so linking foundation here breaks no ODR rule.
add_unit_test_target(math_double_scalar_tests
    "test_main.cpp;math/MathDoubleSimdTests.cpp;math/MathWideTests.cpp;math/BatchTests.cpp;math/MathBitsTests.cpp"
    "foundation")
target_include_directories(math_double_scalar_tests PRIVATE "${CMAKE_SOURCE_DIR}/foundation/include")
target_compile_definitions(math_double_scalar_tests PRIVATE "DD_MATH_BATCH_FORCE_SCALAR" "DD_MATH_BITS_FORCE_SCALAR")

# Set include directories for foundation tests
target_include_directories(foundation_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_SOURCE_DIR}/third_party"
    "${CMAKE_SOURCE_DIR}/third_party/glm")

if(NOT EMSCRIPTEN)
    target_include_directories(foundation_tests PRIVATE ${Vulkan_INCLUDE_DIR})
endif()

# the child that the ChildProcess tests start. It links foundation for its "parent" mode, which starts a child of its own
if(WIN32)
    add_executable(child_process_helper "process/child_process_helper.cpp")
    target_link_libraries(child_process_helper PRIVATE foundation)
    target_include_directories(child_process_helper PRIVATE "${CMAKE_SOURCE_DIR}/foundation/include")
    set_target_properties(child_process_helper PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES FOLDER "Tests/UnitTests")
    add_dependencies(foundation_tests child_process_helper)
    target_compile_definitions(foundation_tests PRIVATE "CHILD_PROCESS_HELPER_PATH=\"$<TARGET_FILE:child_process_helper>\"")
elseif(UNIX AND NOT EMSCRIPTEN)
    add_executable(child_process_helper "process/child_process_helper_posix.cpp")
    target_link_libraries(child_process_helper PRIVATE foundation)
    target_include_directories(child_process_helper PRIVATE "${CMAKE_SOURCE_DIR}/foundation/include")
    set_target_properties(child_process_helper PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES FOLDER "Tests/UnitTests")
    add_dependencies(foundation_tests child_process_helper)
    target_compile_definitions(foundation_tests PRIVATE "CHILD_PROCESS_HELPER_PATH=\"$<TARGET_FILE:child_process_helper>\"")
endif()

# xxHash comes from Lodestone's checkout (see cmake/ConfigureLodestone.cmake). Only this test links it for now.
target_link_libraries(foundation_tests xxHash::xxhash)
