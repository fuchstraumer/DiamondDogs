set(VERITY_CC_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/BasisEncodeKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/SnapshotCook.hpp"
)

set(VERITY_CC_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/BasisEncodeKind.cpp"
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

if(NOT TARGET basisu_encoder)
    set(BASISU_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/basis_universal"
                     "${CMAKE_BINARY_DIR}/third_party/basis_universal"
                     EXCLUDE_FROM_ALL)
    if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(basisu_encoder PRIVATE -clang:-msse4.1)
    endif()
endif()

add_executable(VerityBasisEncoder
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/VerityBasisEncoder.cpp"
)

target_link_libraries(VerityBasisEncoder PRIVATE
    basisu_encoder
)

target_include_directories(VerityBasisEncoder PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/basis_universal"
)

if(MSVC)
    target_compile_definitions(VerityBasisEncoder PRIVATE NOMINMAX)
    target_compile_options(VerityBasisEncoder PRIVATE /W4)
endif()

set_target_properties(VerityBasisEncoder PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
    FOLDER "Tools"
)
