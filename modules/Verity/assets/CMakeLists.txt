set(VERITY_ASSETS_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/VerityAssets.hpp"
)

set(VERITY_ASSETS_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/VerityAssets.cpp"
)

add_module(verity_assets
    ${VERITY_ASSETS_HEADERS}
    ${VERITY_ASSETS_SOURCES}
)

target_include_directories(verity_assets PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../types/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_include_directories(verity_assets PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
)

target_link_libraries(verity_assets PUBLIC
    verity
    asset_types
    graph_document
    ocean_sea_state_types
    planet_descriptor
    world_types
    foundation
)

set_target_properties(verity_assets PROPERTIES FOLDER "Modules")
