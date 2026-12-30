cmake_minimum_required(VERSION 3.10)

set(VERITY_TEST_SOURCES
    test_verity_ids.cpp
    test_type_registry.cpp
    test_blob_store.cpp
    test_asset_file.cpp
    test_asset_validator.cpp
    test_asset_merge.cpp
    test_asset_index.cpp
    test_verity_assets.cpp
    test_verity_cli.cpp
    test_proposal_state.cpp
    test_snapshot_epoch.cpp
    test_proposal_apply.cpp
    test_committer.cpp
    test_host_persistence.cpp
    test_verity_host.cpp
)

add_unit_test_target(verity_tests
    "${VERITY_TEST_SOURCES}"
    "verity_assets;verity")

target_include_directories(verity_tests PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
add_dependencies(verity_tests VerityCli)
target_compile_definitions(verity_tests PRIVATE
    "VERITY_CLI_PATH=\"$<TARGET_FILE:VerityCli>\""
    "VERITY_PLANET_WORLDS_DIR=\"${PROJECT_SOURCE_DIR}/applications/PlanetGen/descriptor/worlds\"")
