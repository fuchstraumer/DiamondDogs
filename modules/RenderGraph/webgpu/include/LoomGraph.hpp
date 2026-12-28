#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_HPP
#include "CompiledGraph.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "RhiResourceFlags.hpp"
#include "TargetExtents.hpp"
#include "GpuTiming.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>

class ResourceContext;

namespace rhi
{
    class RhiContext;
}

// loom_webgpu: the WebGPU backend of Loom, with the same vocabulary as loom_vulkan. Realize turns a CompiledGraph into
// a runtime Graph on one device; Tick decides, records and submits one frame without blocking. Dawn tracks hazards, so
// this backend plans no barriers. The core decides what runs; this backend creates the objects and records.
namespace loom
{
    class DiagnosticSink;
    struct GraphImpl;

    // Per-pass GPU timestamps. On needs the device feature "timestamp-query" (ask for it as Wanted); without it, On is Off.
    // WebGPU times whole encoders, so On gives each dispatch a compute pass of its own. On a PowerVR GPU, whose pass times
    // are wrong, On times the whole frame only.
    enum class PassTimestamps : uint8_t
    {
        Invalid = 0,
        Off = 1,
        On = 2
    };

    // `Sink` receives the runtime diagnostics (LM701 to LM705) and must outlive the Graph. FrameSlots is the
    // most frames that the GPU can have at once: past it, Tick returns NoFrameSlot. It must be 1 or more.
    // FrameTargets names the object of each imported FrameTargetKey; every one must outlive the Graph.
    // TargetSettleSeconds is how long a frame target's extent must keep one value before the OfTarget images follow it.
    // It must be set, to 0 or more, even with no frame targets.
    struct RealizeInputs
    {
        ResourceContext& Resources;
        const rhi::RhiContext& Context;
        int32_t FrameSlots{ 0 };
        PassTimestamps Timestamps{ PassTimestamps::Invalid };
        DiagnosticSink& Sink;
        std::span<const FrameTargetBinding> FrameTargets;
        double TargetSettleSeconds{ -1.0 };
    };

    // Why Realize refused a graph. The "NotYet" values name work of later steps; the rest are API failures.
    enum class RealizeError : uint8_t
    {
        Invalid = 0,
        FrameSlotCount = 1,             // FrameSlots < 1
        TimestampsUnset = 2,
        CodeNotWgsl = 3,                // the bundle's profile does not hold WGSL
        PassKindNotYet = 4,             // a mesh draw
        ResourceKindNotYet = 5,         // a cube image, a format that WebGPU does not have, a depth image with
                                        // OnNoHistory::Clear, or more frame targets than LoomFrame holds
        PlacementNotBound = 6,          // a Handle or Pointer form
        BindingNotYet = 7,              // a texel buffer, an array, a combined texture-sampler, an input target,
                                        // push constant delivery, a bound vertex buffer, or a view
        BindGroupLayoutFailed = 8,
        PipelineLayoutFailed = 9,
        ShaderCreateFailed = 10,        // a pipeline with no compute or vertex stage
        PipelineCreateFailed = 11,      // no longer used: CreateComputePipelineAsync reports failures (LM705)
        ParamsBufferFailed = 12,
        BindGroupMaxExceeded = 13, // WGPU can only have up to 4 bind group layouts per pipeline
        ConditionalRenderingUnavailable = 14,   // a RunIf pass or a Predicate use: WebGPU has no conditional rendering
        FrameTargetUnbound = 15,        // an imported FrameTargetKey with no RealizeInputs::FrameTargets entry
        SettleUnset = 16,               // RealizeInputs::TargetSettleSeconds < 0
        RasterStateUnavailable = 17,    // PolygonMode::Line, CullMode::FrontAndBack, or an indexed triangle strip
        // WebGPU wants one size for every attachment of a pass. A frame target beside an OfTarget image needs a
        // TargetSettleSeconds of 0, because the image keeps its old size until a resize settles. An AnyExtent import
        // must be the only attachment: give it an Exact expectation to put another one beside it.
        AttachmentSizesDiffer = 18,
        // A DrawIndirectCount pass on a device without DeviceCapability::DrawIndirectCount: ask for it as Wanted, and give
        // the pass a fallback in a path list
        DrawIndirectCountUnavailable = 19
    };

    [[nodiscard]] std::string_view ToString(RealizeError error) noexcept;

    class Graph;
    using RealizeResult = std::expected<std::unique_ptr<Graph>, RealizeError>;

    class Graph
    {
    public:
        // Creates every graph-declared resource through ResourceContext and keeps the futures, builds the layouts and
        // the pipelines, and the one buffer for the params of every pass. Does not block.
        [[nodiscard]] static RealizeResult Realize(CompiledGraph&& compiled, const RealizeInputs& inputs);

        // Does not block: WebGPU frees what the graph created when the device is done with it.
        ~Graph();
        Graph(const Graph&) = delete;
        Graph& operator=(const Graph&) = delete;
        Graph(Graph&&) = delete;
        Graph& operator=(Graph&&) = delete;

        // Never blocks (T1). One frame at most.
        // A Tick that returns NoFrameSlot does nothing, and its time goes to the next Tick that finds a slot.
        [[nodiscard]] TickResult Tick(std::chrono::duration<double> delta_time);
        // Never blocks, and records nothing: polls every row and every pipeline (CreateComputePipelineAsync), and
        // returns true when every resource row exists (Created or Complete) and every pipeline is Ready. Before then,
        // a Tick skips each pass whose row is missing (NotCreated) or whose pipeline is still compiling
        // (PipelinePending) and runs the rest, so an app that needs whole frames calls this until it is true, and
        // only then ticks. A Failed row or pipeline keeps it false.
        [[nodiscard]] bool Ready();

        template<typename T>
        void Set(ParamsKey<T> params, const T& value, std::source_location where = std::source_location::current())
        {
            setParams(params.ToRef(), std::as_bytes(std::span{ &value, 1u }), static_cast<uint32_t>(alignof(T)), where);
        }

        // The contents of a declared buffer with CpuAccess::Upload, from its first byte. Copies the bytes and never blocks;
        // the next Tick that submits passes them on. The buffer keeps what no Write replaces, and its readers skip until
        // the first Write (one with no bytes counts). LM708 for another key, or for more bytes than the buffer has.
        void Write(ResourceKey<Buffer> resource, std::span<const std::byte> bytes,
                   std::source_location where = std::source_location::current());

        // An imported buffer's object. Supply again to replace it: the new future starts a new epoch. The supplier
        // keeps owning the buffer. A key that is not an imported buffer of this graph is ignored.
        void Supply(ResourceKey<Buffer> resource, rhi::ResourceFuture<GraphicsResource>&& future);
        // An imported image's object, and the usage it is in when the graph gets it. The rules of the buffer form apply.
        void Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                    ImageUsageBits usage_at_handoff);
        void Enable(PassKey pass, bool enabled);
        // An OnTrigger pass runs on the next Tick whose readiness allows it. Triggers before that run count as one.
        // A pass key, or the base key of an AddIterated family (every pass of it). Returns false when nothing fires,
        // and reports to the sink once per key: LM706 for no such pass or family, LM707 for a set with no OnTrigger pass.
        bool Trigger(PassKey pass, std::source_location where = std::source_location::current());
        // Each OnTrigger pass of the sequence, or of the pass group (SequenceBuilder::OpenGroup)
        bool Trigger(SequenceKey sequence, std::source_location where = std::source_location::current());
        bool Trigger(PassGroupKey group, std::source_location where = std::source_location::current());
        // Withdraws a Trigger whose passes did not run yet, for the same keys. Returns true when at least one pass was
        // still triggered. A pass that was submitted is no longer triggered. Passes that read what a cancelled pass
        // writes run on the old contents, unless you cancel them too.
        bool CancelTrigger(PassKey pass, std::source_location where = std::source_location::current());
        bool CancelTrigger(SequenceKey sequence, std::source_location where = std::source_location::current());
        bool CancelTrigger(PassGroupKey group, std::source_location where = std::source_location::current());
        // The last Tick's decisions as text: each pass, "ran" or why it skipped.
        [[nodiscard]] std::string ExplainLastTick() const;

        // The object of a buffer row, or a null resource while it does not exist.
        [[nodiscard]] GraphicsResource BufferOf(ResourceKey<Buffer> resource) const noexcept;
        // The object of an image row, or a null resource while it does not exist.
        [[nodiscard]] GraphicsResource ImageOf(ResourceKey<Image> resource) const noexcept;
        // Renders into a part of the target's images: 0 < scale <= 1. False for another scale or an unknown key.
        [[nodiscard]] bool SetRenderScale(FrameTargetKey target, float scale);
        // A frame target's three extents (TargetExtents.hpp), or nothing for a key the graph did not import
        [[nodiscard]] std::optional<TargetExtents> ExtentsOf(FrameTargetKey target) const noexcept;
        [[nodiscard]] const FramePlan& LastPlan() const noexcept;
        [[nodiscard]] const CompiledGraph& Compiled() const noexcept;
        // The per-pass times of the latest frame that came back, when Realize had PassTimestamps::On and the device has
        // timestamps. Submission is the frame's index. A browser can round the times, to 65.536 us in Chrome 156. Two
        // passes with no hazard between them can overlap on the GPU, and then the later one reads short. On a PowerVR GPU,
        // Timings is empty and TopLevelNanoseconds is the time of the whole frame.
        [[nodiscard]] std::optional<rhi::GpuTimingBlock> LatestTimings() const;

    private:
        explicit Graph(std::unique_ptr<GraphImpl> impl) noexcept;
        void setParams(KeyRef params, std::span<const std::byte> bytes, uint32_t alignment, std::source_location where);

        std::unique_ptr<GraphImpl> impl;
    };

    // The device facts that Compile needs, read from the WebGPU device of the context.
    [[nodiscard]] ShaderDeviceLimits ShaderLimitsOf(const rhi::RhiContext& context);
    [[nodiscard]] LayoutLimits LayoutLimitsOf(const rhi::RhiContext& context);

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_GRAPH_HPP
