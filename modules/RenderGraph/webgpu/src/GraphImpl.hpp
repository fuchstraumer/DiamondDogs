#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_IMPL_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_IMPL_HPP
#include "CompiledGraph.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "HostRows.hpp"
#include "LoomFrame.hpp"
#include "LoomGraph.hpp"
#include "ParamsStore.hpp"
#include "PassTimers.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include <webgpu/webgpu_cpp.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ResourceContext;

// The WebGPU backend's state. Realize.cpp builds it, Tick.cpp runs it, GraphImpl.cpp tears it down. Every array is
// sized at Realize, so a steady-state Tick allocates nothing.
namespace loom
{
    class DiagnosticSink;

    constexpr static size_t k_MaxGroupLayouts = 4ull;
    // Layout checks the slots against the device's maxColorAttachments (LM601), and no device has more than 8
    constexpr static size_t k_MaxColorSlots = 8ull;

    // One resource row. Future is the graph's own create, or the last Supply; it is empty for an import that nothing
    // supplied yet. Reported holds the epoch whose failure (LM701, LM702) the sink already has, so each is reported once.
    struct RowRuntime
    {
        rhi::ResourceFuture<GraphicsResource> Future;
        bool Owned{ false };
        bool KindMismatch{ false };     // LM701 for this epoch: the passes treat the row as Failed
        bool ImportChecked{ false };
        uint32_t Reported{ 0u };
    };

    // The WebGPU objects of one pipeline. The layouts are one per group, 0 to the highest group the pipeline uses.
    struct PipelineRuntime
    {
        std::array<wgpu::BindGroupLayout, k_MaxGroupLayouts> GroupLayouts;
        size_t NumGroupLayouts{ 0u }; // avoids std::vector, and we know 4 is the max supported everywhere
        wgpu::PipelineLayout Layout;
        // one of the two, as the pass kind says
        wgpu::ComputePipeline Compute;
        wgpu::RenderPipeline Render;
    };

    // One frame target. Target is the caller's object. Acquired is this Tick's image, or nothing.
    struct TargetRuntime
    {
        FrameTarget* Target{ nullptr };
        TargetExtents Extents;
        std::optional<AcquiredTarget> Acquired;
    };

    // What the Create...PipelineAsync calls hand back (round 2 Q3). Each callback holds a share, so a callback that comes
    // after the Graph is gone writes here and not into freed memory: shared ownership, not a lock. The callbacks run
    // on the browser's main thread, between Ticks, and Tick moves each made pipeline into its PipelineRuntime.
    struct PipelineResults
    {
        std::vector<wgpu::ComputePipeline> Made;        // [pipeline]
        std::vector<wgpu::RenderPipeline> MadeRender;   // [pipeline]
        std::vector<PipelineReadiness> States;          // [pipeline]: the span that DecideRuns reads
        std::vector<std::string> Messages;              // [pipeline]: a failure's message, for LM705
    };

    // One pass's cached bind groups, one set of groups per ring phase (spec R3): a pass that binds history rings has
    // Phases = the least common multiple of their copy counts, else 1. With phase = frame_index % Phases:
    // BindGroups[phase * GroupCount + group], and WrittenEpochs[phase * SlotCount + slot] is the epoch of the slot's
    // row when that group was last built; 0 means never. ParamsOffset and ParamsSize are the pass's slice of the
    // shared params buffer, and 0 and 0 for a pass with no constants block.
    struct PassRuntime
    {
        int32_t GroupCount{ 0 };
        int32_t Phases{ 1 };
        uint64_t ParamsOffset{ 0u };
        uint64_t ParamsSize{ 0u };
        std::vector<wgpu::BindGroup> BindGroups;
        std::vector<uint32_t> WrittenEpochs;
        std::vector<uint64_t> PhaseGeneration;
    };

    struct GraphImpl;

    // The object of one copy (CompiledData::CopyRows): a row's first copy is the row's own future.
    [[nodiscard]] const rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(const GraphImpl& graph, int32_t copy) noexcept;
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(GraphImpl& graph, int32_t copy) noexcept;
    // This frame's copy of a buffer row, for the buffers that a statement names (indirect arguments, indices)
    [[nodiscard]] wgpu::Buffer BufferOfRow(const GraphImpl& graph, int32_t row);
    // The ring phase of a frame (PassRuntime)
    [[nodiscard]] int32_t PhaseOf(int32_t phases, int64_t frame_index) noexcept;
    [[nodiscard]] const wgpu::BindGroup& BindGroupOf(const PassRuntime& pass, int32_t group, int64_t frame_index) noexcept;

    struct GraphImpl
    {
        GraphImpl(CompiledGraph&& compiled, const RealizeInputs& inputs);
        ~GraphImpl();

        CompiledGraph Compiled;
        ResourceContext& Resources;
        DiagnosticSink& Sink;
        wgpu::Device Device;
        wgpu::Queue Queue;

        std::vector<RowRuntime> Rows;                   // [row]; a frame target's row has no future
        std::vector<TargetRuntime> Targets;             // [frame target]
        double SettleSeconds{ 0.0 };
        // the history copies after each row's first: ExtraCopies[copy - Rows.size()] (CompiledData::ExtraCopyBase)
        std::vector<rhi::ResourceFuture<GraphicsResource>> ExtraCopies;
        std::vector<PipelineRuntime> Pipelines;
        std::shared_ptr<PipelineResults> Results;
        std::vector<uint8_t> PipelineReported;          // [pipeline]: LM705 went to the sink, or the pipeline moved in
        bool AllPipelinesSettled{ false };
        std::vector<PassRuntime> Passes;
        // One buffer for LoomFrame and the constants of every pass that takes them in a uniform buffer. ParamsBytes is
        // what the buffer holds, so Tick sends the changed range in one write.
        wgpu::Buffer ParamsBuffer;
        std::vector<std::byte> ParamsBytes;
        bool HasLoomFrame{ false };     // LoomFrame is the first slice
        LoomFrameConstants FrameConstants{};
        double TimeSeconds{ 0.0 };
        double RefusedSeconds{ 0.0 };   // the time of the Ticks that found no frame slot since the last one that did
        int64_t FrameIndex{ 0 };
        int32_t FrameSlots{ 0 };
        // the submits that the GPU has not finished. The work-done callbacks have a share, so one that comes after the
        // graph is gone writes to live memory.
        std::shared_ptr<int32_t> FramesInFlight{ std::make_shared<int32_t>(0) };

        // the core's state. States[row] is what the last poll saw. Sync has one entry per copy: here it only tells
        // whether a copy has contents, since Dawn tracks hazards and layouts.
        std::vector<ResourceState> States;
        std::vector<ResourceSync> Sync;
        std::vector<PassControl> Controls;
        std::vector<uint64_t> UnknownTriggers;          // keys Trigger reported as LM706, each once
        ParamsStore Params;
        HostRows Host;          // CpuAccess::Upload buffers. One slot: the queue orders its writes with the submits
        FramePlan Plan;
        std::unique_ptr<PassTimers> Timers;     // null with PassTimestamps::Off, or on a device without timestamps

        // Tick's scratch, sized at Realize
        std::vector<wgpu::BindGroupEntry> EntryScratch;
        std::vector<std::byte> ZeroScratch;
        uint64_t SupplyGeneration{ 1u };
        uint64_t SyncedGeneration{ 0u };
        uint64_t EmptyCopyCount{ 0u };
        bool AllRowsSettled{ false };
    };

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_IMPL_HPP
