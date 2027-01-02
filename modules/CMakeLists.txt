
set(VPR_INCLUDE_DIRS_MODULE_RELATIVE
    "../../third_party/vulpesrender/alloc/include"
    "../../third_party/vulpesrender/command/include"
    "../../third_party/vulpesrender/common"
    "../../third_party/vulpesrender/core/include"
    "../../third_party/vulpesrender/render/include"
    "../../third_party/vulpesrender/resource/include"
    "../../third_party/vulpesrender/sync/include"
)

function(add_module NAME)
    add_library(${NAME} STATIC ${ARGN})
    target_include_directories(${NAME} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "../../foundation/include")
    target_link_libraries(${NAME} PUBLIC foundation)
    if(DIAMOND_DOGS_COMPILER_IS_CL)
        target_compile_options(${NAME} PRIVATE $<$<CONFIG:RELEASE>:/MP> $<$<CONFIG:RELWITHDEBINFO>:/MP>)
    endif()
    if(MSVC)
        target_compile_options(${NAME} PRIVATE $<$<CONFIG:RELEASE>:/Oi> $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
        target_compile_definitions(${NAME} PRIVATE 
            "NOMINMAX")
        target_compile_options(${NAME} PRIVATE "/arch:AVX2")
    endif()
    set_target_properties(${NAME} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
    set_target_properties(${NAME} PROPERTIES FOLDER "Modules")
    diamond_dogs_add_pch(${NAME} LIBRARY)
endfunction()

# reads cooked Lodestone bundles with no graphics device; rhi_system links it
add_subdirectory(ShaderBundle)
# the boot stages that need no RHI: launch, core, content; bootstrap_vulkan adds the device stages
add_subdirectory(Bootstrap)
# exposes plain RHI/resource vocabulary targets (`rhi_types`, `rhi_resource_types`, `rhi_resource_barriers`) everywhere;
# full backend targets gate inside their own CMakeLists
add_subdirectory(RhiSystem)
add_subdirectory(RhiContext)
add_subdirectory(RhiResources)
add_subdirectory(RenderGraph)
# input control space, frame assembly, pointer state, and record and replay
add_subdirectory(InputSystem)
# DOM input translation on all platforms; WebInputSource on Emscripten
add_subdirectory(WebPlatform)
# arcball camera and controller
add_subdirectory(Camera)
# recipes, kinds and ingestion of the content compiler; depends on foundation only
add_subdirectory(ContentCompiler)
# authored content store: verity_types on all platforms, full verity native only
add_subdirectory(Verity)
# zero-RHI core authored asset schemas (Texture2D, Material, StaticMesh)
add_subdirectory(Assets)
# zero-RHI authored world schema and save state
add_subdirectory(World)
# the authored graph of an editor, and its one-way handover to the content compiler; no UI
add_subdirectory(GraphDocument)
# exposes `platform_types` on both native and Emscripten; full `platform_system` is native only
add_subdirectory(PlatformSystem)
# color math for the HDR pipe: gamut matrices, luminance, transfer functions and Kelvin, in double
add_subdirectory(ColorPipe)
# HEALPix and body surface shapes in double, no GPU; PlanetView uses it
add_subdirectory(PlanetGeo)

if(EMSCRIPTEN)
    # the device stages on WebGPU
    add_subdirectory(BootstrapWebGpu)
else()
    # the device stages on Vulkan: window, device, GPU
    add_subdirectory(BootstrapVulkan)
    # copies rendered images out to PNG files
    add_subdirectory(FrameCapture)
    # fills mip chains with compute shaders (NvproPyramid)
    add_subdirectory(GpuPyramid)
    # Hillaire (2020) planetary atmosphere Loom subgraph
    add_subdirectory(Atmosphere)
    # deferred G-buffer post-passes (SpecularAA, Hi-Z, deferred lighting)
    add_subdirectory(SceneDeferred)
    # HEVC encode on the Vulkan video encode queue, and the RGB to NV12 conversion as a Loom pass
    add_subdirectory(VideoEncode)
    # sound output through miniaudio; depends on foundation only
    add_subdirectory(Audio)
    # the noise field library (Slang) and its cook; the C++ side comes with the content compiler kinds
    add_subdirectory(NoiseGraph)
    # core ocean FFT simulation, SeaState, FoamMaterial, and Loom subgraphs
    add_subdirectory(Ocean)
    # This module provides imgui as a basic debugging UI
    # that sits just BARELY over the resource and rendering contexts
    add_subdirectory(ImGuiModule)
    # RAII layout containers, telemetry theme, and reusable editor controls over ImGui
    add_subdirectory(EditorUi)
    # the self-describing tool surface for agents; depends on foundation only
    add_subdirectory(AgentTools)
endif()
