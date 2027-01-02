set(CONTENT_COMPILER_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ArtifactStore.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ArtifactTable.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/AssetKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ContentDiagnostic.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ContentTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Executor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ExecutorTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/FieldKinds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphAutosave.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphJson.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Ingest.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/KindRegistry.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/MemoryPressure.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ParamsBox.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/RecipeHold.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/RecipeTable.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ScratchFolder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/SourceKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/SourceTable.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/TextFile.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ToolKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ToolRun.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ToolTable.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ChildWatchdog.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/KindHealth.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MemoryQueue.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/IngestValidation.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MoveIntoPlace.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/NodeRow.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/OpenSourceFile.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ResultIndex.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WriteWholeFile.hpp"
)

set(CONTENT_COMPILER_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ArtifactStore.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ArtifactTable.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ChildWatchdog.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ContentTypes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Executor.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ExecutorTypes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/FieldKinds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MemoryPressure.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MemoryQueue.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphAutosave.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphJson.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Ingest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/IngestValidation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/KindHealth.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/KindRegistry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MoveIntoPlace.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ParamsBox.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RecipeHold.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RecipeTable.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ResultIndex.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SourceKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SourceTable.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/TextFile.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ToolKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ToolTable.cpp"
)

# foundation maps files and starts processes on Windows and Linux
if(NOT EMSCRIPTEN)
    list(APPEND CONTENT_COMPILER_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/OpenSourceFileMapped.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ScratchFolder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ToolRun.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/WriteWholeFileMapped.cpp")
else()
    list(APPEND CONTENT_COMPILER_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/OpenSourceFileRead.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/WriteWholeFileStream.cpp")
endif()

add_module(content_compiler
    ${CONTENT_COMPILER_HEADERS}
    ${CONTENT_COMPILER_SOURCES}
)

# foundation only: no rhi, no Vulkan, no Loom
target_include_directories(content_compiler PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include")

target_include_directories(content_compiler PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

# the graph file reader parses JSON with nlohmann; no public header includes it
target_include_directories(content_compiler PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")

# the GPU half, on Loom's Vulkan backend
if(NOT EMSCRIPTEN)
    add_subdirectory(gpu)
endif()
