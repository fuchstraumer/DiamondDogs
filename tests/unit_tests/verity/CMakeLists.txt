cmake_minimum_required(VERSION 3.10)

set(VERITY_TEST_SOURCES
    test_verity_ids.cpp
    test_type_registry.cpp
    test_blob_store.cpp
)

add_unit_test_target(verity_tests
    "${VERITY_TEST_SOURCES}"
    "verity")
