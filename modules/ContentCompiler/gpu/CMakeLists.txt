# content_compiler_gpu: the GPU half of the content compiler (the module README, section "GPU kinds"). GPU kinds record
# into one Loom graph per authored graph shape. The core, content_compiler, links none of this.
add_module(content_compiler_gpu
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GpuBatch.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GpuFieldKinds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GpuKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/GpuKindTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GpuBatch.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/GpuFieldKinds.cpp"
)

target_include_directories(content_compiler_gpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(content_compiler_gpu PUBLIC content_compiler loom_vulkan rhi_resources)

# The module has no bundle of its own: a consumer cooks this file into its own bundle, as with GpuPyramid. It is not
# registered for the shared cook yet, so that a fault in it cannot break the build of another application.
set(CC_GPU_FIELD_SHADER_MODULE "${PROJECT_SOURCE_DIR}/assets/shaders/compute/ContentCompiler/ContentFields.slang"
    CACHE INTERNAL "The Slang module of the GPU field kinds, for consumers to cook into their bundles")
