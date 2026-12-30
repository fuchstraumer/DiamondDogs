# hands the graphs of a LiveGraph to cc::GpuBatch
add_module(graph_document_gpu
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GpuGraphBinder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GpuGraphBinder.cpp"
)

target_include_directories(graph_document_gpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(graph_document_gpu PUBLIC graph_document content_compiler_gpu)
