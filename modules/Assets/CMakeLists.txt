set(ASSET_TYPES_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/assets/AssetTypes.hpp"
)

set(ASSET_TYPES_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetTypes.cpp"
)

add_module(asset_types
    ${ASSET_TYPES_HEADERS}
    ${ASSET_TYPES_SOURCES}
)

target_include_directories(asset_types PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_link_libraries(asset_types PUBLIC
    verity_types
    foundation
)

bootstrap_assert_no_rhi(asset_types)
