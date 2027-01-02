set(GRAPH_DOCUMENT_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/include/DocumentFile.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/DocumentJson.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphDocument.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphDocumentTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LiveGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/RuntimePart.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/DocumentFile.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/DocumentJson.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphDocument.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LiveGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RuntimePart.cpp"
)

# foundation provides ProcessIdentity on Windows and Linux
if(NOT EMSCRIPTEN)
    list(APPEND GRAPH_DOCUMENT_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/include/RecoveryFolder.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/RecoveryFolder.cpp")
endif()

add_module(graph_document ${GRAPH_DOCUMENT_FILES})

target_include_directories(graph_document PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# no UI and no RHI: the editing domain knows cc, and cc does not know it
target_link_libraries(graph_document PUBLIC content_compiler)
# the file reader parses JSON with nlohmann; no public header includes it
target_include_directories(graph_document PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")

if(NOT EMSCRIPTEN)
    add_subdirectory(gpu)
endif()
