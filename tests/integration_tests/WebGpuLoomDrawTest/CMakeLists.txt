# LoomDrawTest's graph in a browser: into an offscreen image and into a canvas. It uses LoomDrawTest's shaders and graph.
lodestone_add_shader_cook(webgpu_loom_draw_test_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    TARGETS wgsl
    HOST_TYPES "math/ShaderHostTypes.hpp"
    # LoomDraw imports LoomFrame
    INCLUDE_DIRS "${LOOM_SHADER_DIR}"
    MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../LoomDrawTest/LoomDraw.slang" LoomOverlay.slang LoomTimer.slang)
set_target_properties(webgpu_loom_draw_test_shaders PROPERTIES FOLDER "Tests/Integration Tests")

add_executable(WebGpuLoomDrawTest
    "main.cpp"
    "CountScene.hpp"
    "CountScene.cpp"
    "RecordScene.hpp"
    "RecordScene.cpp"
    "TimerScene.hpp"
    "TimerScene.cpp"
    "../LoomDrawTest/LoomDrawPasses.hpp"
    "../LoomDrawTest/LoomDrawPasses.cpp"
    "../LoomDrawTest/LoomImportPasses.hpp"
    "../LoomDrawTest/LoomImportPasses.cpp"
    "../LoomDrawTest/LoomDrawPixels.hpp"
    "../LoomDrawTest/LoomDrawPixels.cpp"
)

set_target_properties(WebGpuLoomDrawTest PROPERTIES
    SUFFIX ".html"
    FOLDER "Tests/Integration Tests"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
)

add_dependencies(WebGpuLoomDrawTest webgpu_loom_draw_test_shaders)
target_include_directories(WebGpuLoomDrawTest PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    "${CMAKE_CURRENT_SOURCE_DIR}/../LoomDrawTest")

target_link_libraries(WebGpuLoomDrawTest PRIVATE
    bootstrap_webgpu
    loom_webgpu
    rhi_resources
    rhi_context
    shader_bundle
    emdawnwebgpu_cpp
    foundation
)

target_link_options(WebGpuLoomDrawTest PRIVATE
    "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/shell.html"
    "--embed-file" "${CMAKE_CURRENT_BINARY_DIR}/cooked/ShaderLibrary.ldmanifest@/ShaderLibrary.ldmanifest"
    "-sEXIT_RUNTIME=0"
    "-sDYNAMIC_EXECUTION=0"
    "-sINITIAL_MEMORY=32MB"
    "-sALLOW_MEMORY_GROWTH=1"
    "$<IF:$<BOOL:${DIAMOND_DOGS_WEB_THREADS}>,-sENVIRONMENT=web$<COMMA>worker,-sENVIRONMENT=web>"
)

set_property(TARGET WebGpuLoomDrawTest APPEND PROPERTY
    LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/shell.html"
        "${CMAKE_CURRENT_BINARY_DIR}/cooked/ShaderLibrary.ldmanifest"
)
