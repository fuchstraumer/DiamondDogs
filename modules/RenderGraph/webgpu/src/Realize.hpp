#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_REALIZE_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_REALIZE_HPP
#include "LoomGraph.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include <cstdint>

// Realize.cpp: checks that this backend can run the graph, then creates what the graph runs on. Graph::Realize
// (LoomGraph.cpp) calls these in order.
namespace loom
{
    struct CompiledData;
    struct GraphImpl;

    [[nodiscard]] RealizeError CheckSupported(const CompiledData& data, const RealizeInputs& inputs);
    [[nodiscard]] RealizeError CreatePipelines(GraphImpl& graph);
    // Sizes each pass's runtime: groups, ring phases, cached bind groups and epochs.
    void CreatePassRuntimes(GraphImpl& graph);
    // The one params buffer, and each pass's slice of it. Needs the pass runtimes.
    [[nodiscard]] RealizeError CreateParamsBuffer(GraphImpl& graph);
    void CreateResources(GraphImpl& graph);
    void PrepareCoreState(GraphImpl& graph);

    // A new image for an OfTarget row, when its target's allocation is `allocation`
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateTargetImage(GraphImpl& graph, int32_t row, Extent2D allocation);

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_REALIZE_HPP
