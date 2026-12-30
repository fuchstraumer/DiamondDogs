cmake_minimum_required(VERSION 3.10)

set(VERITY_TEST_SOURCES
    test_verity_ids.cpp
    test_type_registry.cpp
    test_blob_store.cpp
    test_asset_file.cpp
    test_asset_validator.cpp
    test_asset_merge.cpp
    test_asset_index.cpp
)

add_unit_test_target(verity_tests
    "${VERITY_TEST_SOURCES}"
    "verity")

target_include_directories(verity_tests PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
