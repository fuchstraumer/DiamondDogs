set(VERITY_UI_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/AssetBrowserPanel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/AssetInspectorPanel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/CookHealthPanel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/LevelOutlinerPanel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/VerityProposalSink.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ui/WorldEditSession.hpp"
)

set(VERITY_UI_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetBrowserPanel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetInspectorPanel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CookHealthPanel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LevelOutlinerPanel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/VerityProposalSink.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WorldEditSession.cpp"
)

add_library(verity_ui STATIC
    ${VERITY_UI_HEADERS}
    ${VERITY_UI_SOURCES}
)

target_include_directories(verity_ui PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../types/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ContentCompiler/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../EditorUi/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../World/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../World/runtime/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../foundation/include"
)

target_include_directories(verity_ui PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
)

target_link_libraries(verity_ui PUBLIC
    verity
    world_types
    world_runtime
    content_compiler
    editor_ui
    foundation
)

if(DIAMOND_DOGS_COMPILER_IS_CL)
    target_compile_options(verity_ui PRIVATE $<$<CONFIG:RELEASE>:/MP> $<$<CONFIG:RELWITHDEBINFO>:/MP>)
endif()

if(MSVC)
    target_compile_options(verity_ui PRIVATE $<$<CONFIG:RELEASE>:/Oi> $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
    target_compile_definitions(verity_ui PRIVATE "NOMINMAX")
    target_compile_options(verity_ui PRIVATE "/arch:AVX2")
endif()

set_target_properties(verity_ui PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(verity_ui PROPERTIES FOLDER "Modules")
diamond_dogs_add_pch(verity_ui LIBRARY)
