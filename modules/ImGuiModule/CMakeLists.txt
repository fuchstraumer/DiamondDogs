
set(imgui_source_files
    "../../third_party/imgui/imgui.h"
    "../../third_party/imgui/imgui.cpp"
    "../../third_party/imgui/imgui_draw.cpp"
    "../../third_party/imgui/imconfig.h"
    "../../third_party/imgui/imgui_demo.cpp"
    "../../third_party/imgui/imgui_internal.h"
    "../../third_party/imgui/imgui_tables.cpp"
    "../../third_party/imgui/imgui_widgets.cpp"
    "../../third_party/imgui/backends/imgui_impl_glfw.h"
    "../../third_party/imgui/backends/imgui_impl_glfw.cpp"
    "../../third_party/imgui/backends/imgui_impl_vulkan.h"
    "../../third_party/imgui/backends/imgui_impl_vulkan.cpp"
    "../../third_party/imgui/misc/freetype/imgui_freetype.h"
    "../../third_party/imgui/misc/freetype/imgui_freetype.cpp")

source_group("imgui_ext" FILES ${imgui_source_files})

ADD_MODULE(imgui_module
    "include/ImGuiModule.hpp"
    ${imgui_source_files}
    "src/ImGuiModule.cpp")

# the Dear ImGui sources are third-party code, so they compile without our PCH
set_source_files_properties(${imgui_source_files} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# every user must see the same imgui.h, so the define is public. It turns legacy argument orders into compile errors
target_compile_definitions(imgui_module PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

# the font loader is FreeType (imgui_freetype), not stb_truetype: it hints glyphs to the pixel grid, so small text is
# sharp. Public, so that every user sees the same ImFontConfig
target_compile_definitions(imgui_module PUBLIC IMGUI_ENABLE_FREETYPE)

# MSVC 19.44 and later miscompile ImDrawList::_AddRectTinyRounding() at /O2 (imgui #9651). The fix, e2a3de38, is in
# no tag yet. /O1 does not unroll that loop. Remove this when the pin contains e2a3de38. clang is not affected
if(DIAMOND_DOGS_COMPILER_IS_CL)
    set_property(SOURCE "../../third_party/imgui/imgui_draw.cpp" APPEND PROPERTY COMPILE_OPTIONS
        "$<$<NOT:$<CONFIG:Debug>>:/O1>")
endif()

target_link_libraries(imgui_module PUBLIC rhi_system glfw ${Vulkan_LIBRARY})
target_link_libraries(imgui_module PRIVATE freetype input_system)

# users call ImGui:: directly, so the imgui folder is public
target_include_directories(imgui_module PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui"
    ${Vulkan_INCLUDE_DIR})

# imgui_loom: ImGui's renderer backend on Loom (her decision E2). Separate, so that imgui_module does not depend on Loom
ADD_MODULE(imgui_loom
    "loom/include/ImGuiLoomRenderer.hpp"
    "loom/src/ImGuiLoomRenderer.cpp"
    "shaders/ImGuiDraw.slang")
target_include_directories(imgui_loom PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/loom/include")
target_link_libraries(imgui_loom PUBLIC imgui_module loom_vulkan rhi_resources)
set_source_files_properties("shaders/ImGuiDraw.slang" PROPERTIES HEADER_FILE_ONLY ON)

# The module has no bundle of its own: a consumer adds this file to the MODULES of its lodestone_add_shader_cook, so
# one ShaderLibrary serves the consumer's shaders and the UI
set(IMGUI_LOOM_SHADER_MODULE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ImGuiDraw.slang"
    CACHE INTERNAL "The ImGuiDraw Slang module, for consumers to cook into their bundles")
diamond_dogs_register_shader_modules(MODULES "${IMGUI_LOOM_SHADER_MODULE}")
