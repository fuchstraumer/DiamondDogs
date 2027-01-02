
set(LOOM_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Compile.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/CompiledGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphDeviceNeeds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/DecideRuns.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/FramePlan.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomDeviceLimits.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/HostRows.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ParamsStore.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/PlanBarriers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/PlanQueues.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Declarations.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Iteration.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GraphBuilder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomDiagnostic.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomError.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomFormats.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomKeys.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/PassBuilders.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/PassStatements.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/SequenceBuilder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/PathListBuilder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/TargetExtents.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/LoomFrame.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Records.hpp"
)

# LoomFrame.slang: the shader side of LoomFrame.hpp. A cook whose shaders import LoomFrame adds this folder to its
# INCLUDE_DIRS.
set(LOOM_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders" CACHE INTERNAL "The INCLUDE_DIRS entry for import LoomFrame")

# Each source sits beside its own header; a *Context.hpp holds a stage's shared state and has no source.
set(LOOM_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Declarations.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/FreezeContext.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/FrozenGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/FrozenGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Reports.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Reports.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Publish.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Publish.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/TriggerSets.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/TriggerSets.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveKey.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveKey.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveNames.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveNames.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveDraw.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/ResolveDraw.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Validate.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/freeze/Validate.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphBuilder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LoomDiagnostic.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LoomError.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LoomFormats.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/PassBuilders.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/PassStatements.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SequenceBuilder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/PathListBuilder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GraphDeviceNeeds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/OrderContext.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/OrderedGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/OrderedGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Accesses.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Accesses.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Edges.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Edges.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Explain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Explain.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Sort.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Sort.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/DataChecks.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/DataChecks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Liveness.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/order/Liveness.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/ResolveContext.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/ResolvedGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/ResolvedGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Shaders.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Shaders.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Pins.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Pins.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Variants.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Variants.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Helpers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolve/Helpers.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/AddressBlocks.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/AddressBlocks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/BindContext.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/BoundGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/BoundGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Layout.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Layout.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Slots.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Slots.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Params.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Params.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Helpers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bind/Helpers.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/size/SizedGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/size/Size.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/size/Size.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/size/ImageSize.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/size/ImageSize.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/LayoutContext.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/LaidOutGraph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Layout.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Layout.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Dispatch.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Dispatch.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Attachments.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Attachments.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Feedback.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Feedback.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Limits.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Limits.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Diagnostics.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/layout/Diagnostics.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/ChoosePaths.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/ChoosePaths.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/CompiledData.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Compile.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/CompiledGraph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/PathChoice.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Pipelines.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Pipelines.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Handles.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Handles.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Uses.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compile/Uses.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/alias/Lifetimes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/alias/Lifetimes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/alias/Packing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/alias/Packing.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/FramePlan.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/DecideRuns.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/PlanBarriers.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/PlanQueues.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/HostRows.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/AddressSlices.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/AddressSlices.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/ParamsStore.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/TargetExtents.cpp"
)

add_module(loom
    ${LOOM_HEADERS}
    ${LOOM_SOURCES}
)

# The core links no RHI: each backend (loom_vulkan below, loom_webgpu later) does. It links the plain-type targets of
# RhiSystem and RhiResources (the barrier vocabulary, SamplerCreateInfo, ResourceDescription), which link no RHI.
target_include_directories(loom PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

# The freeze/ headers include the stage headers in src/ by name.
target_include_directories(loom PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

# bootstrap: the neutral device capabilities that path lists choose by (it links no RHI either)
target_link_libraries(loom PUBLIC foundation shader_bundle rhi_types rhi_resource_types bootstrap)

bootstrap_assert_no_rhi(loom)

if(NOT EMSCRIPTEN)
    # The Vulkan backend: Realize, recording and submit. It reads the core's compiled tables (src/compile), so it sees the
    # core's src folder; the core never sees this one.
    add_module(loom_vulkan
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/include/LoomGraph.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/include/FrameTarget.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/include/RecordContext.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/LoomGraph.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/OffscreenFrameTarget.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/GraphImpl.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/GraphImpl.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/AddressBlocks.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/AddressBlocks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/DescriptorHandles.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/DescriptorHandles.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/Realize.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/Realize.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/RealizeUtils.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/RealizeUtils.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/SoleQueue.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Polling.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Polling.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Submit.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Submit.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Targets.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Targets.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Uploads.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/tick/Uploads.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/Barriers.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/Barriers.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/Passes.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/Passes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/RasterRecording.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/RasterRecording.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/record/RecordContext.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/VulkanMapping.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src/VulkanMapping.cpp"
    )

    target_include_directories(loom_vulkan PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/include")
    target_include_directories(loom_vulkan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/src")
    target_link_libraries(loom_vulkan PUBLIC loom rhi_system rhi_resources)
    # LoomDebugModes (LoomGraph.hpp) work in every build below Release, the same split as RHI_GPU_TIMERS_ENABLED.
    # Public, so that a test knows whether Realize refuses a mode (RealizeError::DebugModesNotBuilt).
    target_compile_definitions(loom_vulkan PUBLIC "LOOM_DEBUG_MODES_ENABLED=$<IF:$<CONFIG:Release,MinSizeRel>,0,1>")

    # The swapchain as a frame target: its own target, so loom_vulkan does not link PlatformSystem (step 7 Q6)
    add_module(loom_vulkan_platform
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/platform/include/SwapchainFrameTarget.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/platform/src/SwapchainFrameTarget.cpp"
    )

    target_include_directories(loom_vulkan_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vulkan/platform/include")
    target_link_libraries(loom_vulkan_platform PUBLIC loom_vulkan platform_system)
else()
    # The WebGPU backend: Realize, recording and submit. It reads the core's compiled tables (src/compile), so it sees the
    # core's src folder; the core never sees this one.
    add_module(loom_webgpu
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/include/LoomGraph.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/include/FrameTarget.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/include/CanvasFrameTarget.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/include/RecordContext.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/RecordContext.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/OffscreenFrameTarget.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/CanvasFrameTarget.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Targets.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Targets.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/PassTimers.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/PassTimers.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/RenderPipelines.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/RenderPipelines.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/DrawRecording.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/DrawRecording.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/LoomGraph.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/GraphImpl.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/GraphImpl.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Realize.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Realize.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Tick.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/Tick.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/WebGpuMapping.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src/WebGpuMapping.cpp"
    )

    target_include_directories(loom_webgpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/include")
    target_include_directories(loom_webgpu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/webgpu/src")
    target_link_libraries(loom_webgpu PUBLIC loom rhi_context rhi_resources emdawnwebgpu_cpp)
endif()
