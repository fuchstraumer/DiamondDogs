cmake_minimum_required(VERSION 3.10)

set(CONTENT_COMPILER_TEST_SOURCES
    test_main.cpp
    test_kinds.hpp
    test_kinds.cpp
    test_params_box.cpp
    test_kind_registry.cpp
    test_recipe_table.cpp
    test_recipe_lifetime.cpp
    test_ingest.cpp
    test_executor_kinds.hpp
    test_executor_kinds.cpp
    test_asset_kind.cpp
    test_artifact_store.cpp
    test_artifact_table.cpp
    test_executor.cpp
    test_graph_json.cpp
    test_graph_save.cpp
    test_field_kinds.cpp
    test_gpu_identity.cpp
    test_gpu_memory.cpp
    test_gpu_seam.cpp
    test_recorded_runs.cpp
    test_payloads.cpp
    test_source_files.cpp
    test_stop_and_progress.cpp
)

if(NOT EMSCRIPTEN)
    list(APPEND CONTENT_COMPILER_TEST_SOURCES test_worker_kinds.cpp)
endif()

# the tests of outside programs need ChildProcess
if(WIN32)
    list(APPEND CONTENT_COMPILER_TEST_SOURCES test_tools.cpp)
endif()

add_unit_test_target(content_compiler_tests
    "${CONTENT_COMPILER_TEST_SOURCES}"
    "content_compiler")

# the batch collision check is internal to the module, and a test feeds it forged keys
target_include_directories(content_compiler_tests PRIVATE "${CMAKE_SOURCE_DIR}/modules/ContentCompiler/src")

# the outside program that test_tools.cpp starts, with a DLL of its own. The two are alone in their folder
if(WIN32)
    set(TOOL_HELPER_FOLDER "${CMAKE_CURRENT_BINARY_DIR}/tool_helper/$<CONFIG>")
    add_library(tool_helper_library SHARED "tool_helper_library.cpp")
    add_executable(tool_helper "tool_helper.cpp")
    target_link_libraries(tool_helper PRIVATE tool_helper_library)
    set_target_properties(tool_helper tool_helper_library PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES
        FOLDER "Tests/UnitTests" RUNTIME_OUTPUT_DIRECTORY "${TOOL_HELPER_FOLDER}")
    add_dependencies(content_compiler_tests tool_helper)
    target_compile_definitions(content_compiler_tests PRIVATE "TOOL_HELPER_FOLDER=\"${TOOL_HELPER_FOLDER}\"")
endif()
