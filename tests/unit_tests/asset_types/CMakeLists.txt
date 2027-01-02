cmake_minimum_required(VERSION 3.10)

set(ASSET_TYPES_TEST_SOURCES
    test_asset_types.cpp
)

add_unit_test_target(asset_types_tests
    "${ASSET_TYPES_TEST_SOURCES}"
    "asset_types;verity_types;foundation")

target_include_directories(asset_types_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/modules/Assets/include"
    "${PROJECT_SOURCE_DIR}/third_party/json/include")

dd_add_schema_lock_check(asset_types_tests
    FILTER "SchemaLock.DumpSchemas"
    LOCKFILE "${PROJECT_SOURCE_DIR}/modules/Assets/schemas.lock.json")
