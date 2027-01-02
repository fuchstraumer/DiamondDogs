set(EDITOR_UI_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/UiTheme.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/UiFrame.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/OutputLog.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/CommandLine.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/EditorShell.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/UiLayout.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/UiControls.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/EditProposal.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Inspector.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Remap.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/CanvasGeometry.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/NodeCanvas.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/SearchMenu.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/AskDialog.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/UiText.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Rotation.hpp"
)

set(EDITOR_UI_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/UiTheme.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/UiFrame.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/OutputLog.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CommandLine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/EditorShell.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/UiLayout.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/UiControls.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/EditProposal.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Inspector.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Remap.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CanvasGeometry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/NodeCanvas.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SearchMenu.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AskDialog.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/UiText.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Rotation.cpp"
)

add_module(editor_ui
    ${EDITOR_UI_HEADERS}
    ${EDITOR_UI_SOURCES}
)

target_link_libraries(editor_ui PUBLIC imgui_module)

target_include_directories(editor_ui PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include")
