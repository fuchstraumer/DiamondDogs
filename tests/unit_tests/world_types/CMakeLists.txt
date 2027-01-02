cmake_minimum_required(VERSION 3.10)

set(WORLD_TYPES_TEST_SOURCES
    test_world_types.cpp
)

add_unit_test_target(world_types_tests
    "${WORLD_TYPES_TEST_SOURCES}"
    "world_types;verity_types;foundation")

target_include_directories(world_types_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/modules/World/include"
    "${PROJECT_SOURCE_DIR}/third_party/json/include")

dd_add_schema_lock_check(world_types_tests
    FILTER "SchemaLock.DumpSchemas"
    LOCKFILE "${PROJECT_SOURCE_DIR}/modules/World/schemas.lock.json")
