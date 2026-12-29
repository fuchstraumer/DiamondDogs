add_module(graph_document
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphDocument.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphDocumentTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LiveGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/RuntimePart.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphDocument.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LiveGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RuntimePart.cpp"
)

target_include_directories(graph_document PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# no UI and no RHI: the editing domain knows cc, and cc does not know it
target_link_libraries(graph_document PUBLIC content_compiler)

if(NOT EMSCRIPTEN)
    add_subdirectory(gpu)
endif()
