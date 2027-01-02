set(WORLD_TYPES_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/world/WorldTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/world/WorldSave.hpp"
)

set(WORLD_TYPES_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WorldTypes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WorldSave.cpp"
)

add_module(world_types
    ${WORLD_TYPES_HEADERS}
    ${WORLD_TYPES_SOURCES}
)

target_include_directories(world_types PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_include_directories(world_types PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
)

target_link_libraries(world_types PUBLIC
    asset_types
    verity_types
    foundation
)

bootstrap_assert_no_rhi(world_types)

if(NOT EMSCRIPTEN)
    add_subdirectory(runtime)
endif()
