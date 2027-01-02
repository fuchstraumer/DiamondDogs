add_library(asset_types INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include/assets/AssetTypes.hpp"
)

target_include_directories(asset_types INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_link_libraries(asset_types INTERFACE
    verity_types
    foundation
)

bootstrap_assert_no_rhi(asset_types)
