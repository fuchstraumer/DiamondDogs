cmake_minimum_required(VERSION 3.10)

set(GRAPH_DOCUMENT_TEST_SOURCES
    test_main.cpp
    test_document_kinds.hpp
    test_document_kinds.cpp
    test_graph_document.cpp
    test_runtime_part.cpp
    test_live_graph.cpp
    test_random_edits.cpp
)

add_unit_test_target(graph_document_tests
    "${GRAPH_DOCUMENT_TEST_SOURCES}"
    "graph_document")
