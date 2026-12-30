set(VERITY_TOOLS_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/tools/VerityTools.hpp"
)

set(VERITY_TOOLS_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/VerityTools.cpp"
)

add_library(verity_tools STATIC
    ${VERITY_TOOLS_HEADERS}
    ${VERITY_TOOLS_SOURCES}
)

target_include_directories(verity_tools PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../types/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../AgentTools/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../foundation/include"
)

target_include_directories(verity_tools PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
)

target_link_libraries(verity_tools PUBLIC
    verity
    agent_tools
    foundation
)

if(DIAMOND_DOGS_COMPILER_IS_CL)
    target_compile_options(verity_tools PRIVATE $<$<CONFIG:RELEASE>:/MP> $<$<CONFIG:RELWITHDEBINFO>:/MP>)
endif()

if(MSVC)
    target_compile_options(verity_tools PRIVATE $<$<CONFIG:RELEASE>:/Oi> $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
    target_compile_definitions(verity_tools PRIVATE "NOMINMAX")
    target_compile_options(verity_tools PRIVATE "/arch:AVX2")
endif()

set_target_properties(verity_tools PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(verity_tools PROPERTIES FOLDER "Modules")
diamond_dogs_add_pch(verity_tools LIBRARY)
