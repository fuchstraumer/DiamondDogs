set(WORLD_RUNTIME_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/world/runtime/WorldLowering.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/world/runtime/WorldRuntimeEcs.hpp"
)

set(WORLD_RUNTIME_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WorldLowering.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WorldRuntimeEcs.cpp"
)

add_module(world_runtime
    ${WORLD_RUNTIME_HEADERS}
    ${WORLD_RUNTIME_SOURCES}
)

target_include_directories(world_runtime PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_link_libraries(world_runtime PUBLIC
    world_types
    verity
    foundation
)

target_link_libraries(world_runtime PRIVATE
    EnTT
    blake3
)

bootstrap_assert_no_rhi(world_runtime)
