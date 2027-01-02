cmake_minimum_required(VERSION 3.10)

set(VERITY_TEST_SOURCES
    test_verity_ids.cpp
    test_type_registry.cpp
    test_blob_store.cpp
    test_asset_file.cpp
    test_prototype_flatten.cpp
    test_asset_validator.cpp
    test_asset_merge.cpp
    test_asset_index.cpp
    test_verity_assets.cpp
    test_core_assets.cpp
    test_world_assets.cpp
    test_world_runtime.cpp
    test_world_trust.cpp
    test_asset_in_cc.cpp
    test_verity_cli.cpp
    test_proposal_state.cpp
    test_snapshot_epoch.cpp
    test_proposal_apply.cpp
    test_committer.cpp
    test_host_persistence.cpp
    test_verity_host.cpp
    test_verity_tools.cpp
    test_snapshot_cook.cpp
    test_mesh_and_texture_extract.cpp
    test_mesh_cook_hardening.cpp
    test_runtime_mesh.cpp
    test_asset_cook_pipeline.cpp
    test_asset_cook_parity_and_cache.cpp
    test_verity_v1_acceptance.cpp
    test_verity_v2_acceptance.cpp
)

add_unit_test_target(verity_tests
    "${VERITY_TEST_SOURCES}"
    "verity_assets;verity;verity_cc;verity_tools;verity_ui;agent_tools;content_compiler;basisu_transcoder;ufbx_lib;asset_types;world_runtime;world_types")

target_include_directories(verity_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
    "${PROJECT_SOURCE_DIR}/third_party/basis_universal"
    "${PROJECT_SOURCE_DIR}/third_party/ufbx"
    "${PROJECT_SOURCE_DIR}/third_party/stb"
)

add_executable(verity_crash_worker
    verity_crash_worker.cpp
)
target_link_libraries(verity_crash_worker PRIVATE verity_assets verity world_types foundation)
target_include_directories(verity_crash_worker PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
set_target_properties(verity_crash_worker PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(verity_crash_worker PROPERTIES FOLDER "Tests")

add_executable(verity_crash_tool
    verity_crash_tool.cpp
)
set_target_properties(verity_crash_tool PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(verity_crash_tool PROPERTIES FOLDER "Tests")

add_dependencies(verity_tests VerityCli verity_crash_worker verity_crash_tool VerityBasisEncoder VerityMeshImporter)
target_compile_definitions(verity_tests PRIVATE
    "VERITY_CLI_PATH=\"$<TARGET_FILE:VerityCli>\""
    "VERITY_CRASH_WORKER_PATH=\"$<TARGET_FILE:verity_crash_worker>\""
    "VERITY_CRASH_TOOL_PATH=\"$<TARGET_FILE:verity_crash_tool>\""
    "VERITY_BASIS_ENCODER_PATH=\"$<TARGET_FILE:VerityBasisEncoder>\""
    "VERITY_MESH_IMPORTER_PATH=\"$<TARGET_FILE:VerityMeshImporter>\""
    "VERITY_UFBX_DATA_DIR=\"${PROJECT_SOURCE_DIR}/third_party/ufbx/data\""
    "VERITY_PLANET_WORLDS_DIR=\"${PROJECT_SOURCE_DIR}/applications/PlanetGen/descriptor/worlds\"")

dd_add_schema_lock_check(verity_tests
    FILTER "SchemaLock.DumpSchemas"
    LOCKFILE "${PROJECT_SOURCE_DIR}/modules/Verity/assets/schemas.lock.json")
