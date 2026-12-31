set(VERITY_CC_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/SnapshotCook.hpp"
)

set(VERITY_CC_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SnapshotCook.cpp"
)

add_module(verity_cc
    ${VERITY_CC_HEADERS}
    ${VERITY_CC_SOURCES}
)

target_include_directories(verity_cc PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../types/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ContentCompiler/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_link_libraries(verity_cc PUBLIC
    verity
    content_compiler
    foundation
)

set_target_properties(verity_cc PROPERTIES FOLDER "Modules")
