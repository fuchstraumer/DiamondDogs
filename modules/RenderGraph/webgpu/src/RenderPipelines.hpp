#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_RENDER_PIPELINES_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_RENDER_PIPELINES_HPP
#include "LoomGraph.hpp"
#include <cstdint>

// RenderPipelines.cpp: WebGPU bakes the draw state and the target formats into a pipeline, so Realize makes one for each
// of Layout's pipeline descriptions. The baked pipelines stay private to this backend.
namespace loom
{
    struct CompiledData;
    struct CompiledPipeline;
    struct GraphImpl;
    struct PipelineRuntime;

    // The render passes that WebGPU cannot run: a draw's raster state with no equal, and attachments of different sizes
    // in one Draw or Record pass
    [[nodiscard]] RealizeError CheckRenderPasses(const CompiledData& data, double settle_seconds);

    // Starts the browser's compile. The result arrives in graph.Results, as for a compute pipeline.
    [[nodiscard]] RealizeError CreateRenderPipeline(GraphImpl& graph, int32_t pipeline_index,
                                                    const CompiledPipeline& compiled, const PipelineRuntime& pipeline);

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_RENDER_PIPELINES_HPP
