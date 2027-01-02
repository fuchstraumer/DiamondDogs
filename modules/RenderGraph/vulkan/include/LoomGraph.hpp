#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_GRAPH_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_GRAPH_HPP
#include "CompiledGraph.hpp"
#include "AliasLayout.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "TargetExtents.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "GpuTimers.hpp"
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
    class Device;
    class ShaderBinaryCache;
}

// loom_vulkan: the Vulkan backend of Loom. Realize turns a CompiledGraph into a runtime Graph on one
// device; Tick decides, records and submits one frame without blocking. The core decides what runs and which
// barriers go where (FramePlan.hpp); this backend creates the objects, polls the futures, and records.
namespace loom
{
    class DiagnosticSink;
    struct GraphImpl;

    // Per-pass GPU timestamps, through rhi::GpuTimers (compiled out of Release). An explicit choice, with no default.
    enum class PassTimestamps : uint8_t
    {
        Invalid = 0,
        Off = 1,
        On = 2
    };

    // `Sink` receives the runtime diagnostics (LM701 to LM705) and must outlive the Graph. FrameSlots is the count of
    // frames in flight: one command pool and one descriptor set per pass for each.
    // FrameTargets names the object of each imported FrameTargetKey; every one must outlive the Graph.
    // TargetSettleSeconds is how long a frame target's extent must keep one value before the OfTarget images follow it
    // (step 7, round 2 Q1; about 0.15 is a good start). It must be set, to 0 or more, even with no frame targets.
    // Memory aliasing (AliasLayout.hpp). Off gives every row its own memory: turn it off to find out whether a bug
    // comes from aliasing. OnPoisoned is a debug mode: On, and each placed buffer is filled with k_AliasPoisonWord at
    // its takeover, so a pass that reads bytes it did not write this frame fails every time, not now and then.
    enum class MemoryAliasing : uint8_t
    {
        Invalid = 0,
        Off = 1,
        On = 2,
        OnPoisoned = 3
    };

    // A quiet NaN for float data, the default word of LoomDebugModes::PoisonWord
    inline constexpr uint32_t k_DebugPoisonWord = 0x7FC00000u;

    // Debug modes to bisect GPU bugs. All are off in a default value. They work only in a build with
    // LOOM_DEBUG_MODES_ENABLED (every configuration below Release); Realize refuses a mode that is on in another build
    // (RealizeError::DebugModesNotBuilt). The Loom README, "Debug modes", has the rules.
    // FullBarriers: an all-commands to all-commands memory barrier after each pass in the range that
    // Graph::SetDebugBarriers sets (every pass until it is called), as well as the planned barriers.
    // HostFence: Tick waits on the CPU for its own submit to finish before it returns.
    // Poison: each graph-declared buffer and color image is filled with PoisonWord when it gets a new object, and each
    // buffer that may alias (a Frame buffer that nothing persists) again at the start of each frame. PoisonImports adds
    // imported buffers: their supplier must give them transfer-destination usage.
    struct LoomDebugModes
    {
        bool FullBarriers{ false };
        bool HostFence{ false };
        bool Poison{ false };
        bool PoisonImports{ false };
        uint32_t PoisonWord{ k_DebugPoisonWord };
    };

    struct RealizeInputs
    {
        ResourceContext& Resources;
        const rhi::Device& Device;
        int32_t FrameSlots{ 0 };
        PassTimestamps Timestamps{ PassTimestamps::Invalid };
        MemoryAliasing Aliasing{ MemoryAliasing::Invalid };
        DiagnosticSink& Sink;
        std::span<const FrameTargetBinding> FrameTargets;
        double TargetSettleSeconds{ -1.0 };
        LoomDebugModes Debug{};
        // Async compute: a queue from rhi::Device::GetComputeQueue (or a second graphics queue) for the passes with
        // QueueAffinity::AsyncCompute. The app makes sure that only one thread submits to it. An empty handle, or the
        // device's general queue, runs those passes on the graphics queue.
        rhi::QueueHandle AsyncComputeQueue{};
        // Runs the whole graph on this one queue from rhi::Device::GetComputeQueue (or a second graphics queue), whatever
        // affinity its passes have: nothing reaches the device's general queue, so another thread can submit and present
        // there. Only the thread that ticks the graph may submit to it. Realize refuses a graph that needs a graphics
        // queue (SoleQueueGraphicsWork), and the general queue, another family's queue or an AsyncComputeQueue beside it
        // (SoleQueueUnusable). It never falls back to the general queue. An empty handle: the general queue, as before.
        rhi::QueueHandle SoleQueue{};
        // Shader object binaries on disk, or nullptr for none. From Realize until the graph is destroyed, only the
        // graph's pipeline thread uses the cache: the caller must not use it or give it to another graph in that time
        rhi::ShaderBinaryCache* ShaderCache{ nullptr };
    };

    // Why Realize refused a graph. The "NotYet" values name work of later steps; the rest are API failures.
    enum class RealizeError : uint8_t
    {
        Invalid = 0,
        FrameSlotCount = 1,             // FrameSlots < 1
        TimestampsUnset = 2,
        CodeNotSpirv = 3,               // the bundle's profile does not hold SPIR-V
        PassKindNotYet = 4,             // no longer used: Draw and Record passes run since step 7
        ResourceKindNotYet = 5,         // a cube image, a format that RhiResources cannot create, or more frame targets
                                        // than LoomFrame holds (k_LoomMaxFrameTargets)
        PlacementNotBound = 6,          // a profile whose handles the ResourceContext's descriptor table cannot serve
        BindingNotYet = 7,              // a texel buffer, an array, a combined texture-sampler, an input target, a
                                        // bound vertex buffer (step 7 Q8: vertices are pulled), or a view of a
                                        // declared image or of a history ring
        DescriptorLayoutFailed = 8,
        PipelineLayoutFailed = 9,
        ShaderCreateFailed = 10,        // no longer used: shader objects are made on the compile thread (LM705)
        DescriptorPoolFailed = 11,
        CommandPoolFailed = 12,
        FrameTargetUnbound = 13,        // an imported FrameTargetKey with no RealizeInputs::FrameTargets entry
        SettleUnset = 14,               // RealizeInputs::TargetSettleSeconds < 0
        DrawStateUnavailable = 15,      // a Draw pass, and the device lacks the dynamic-state entry points
        AliasingUnset = 16,             // RealizeInputs::Aliasing is Invalid
        DebugModesNotBuilt = 17,        // a LoomDebugModes mode is on, and this build has no LOOM_DEBUG_MODES_ENABLED
        ConditionalRenderingUnavailable = 18,   // a RunIf pass, and the device has no VK_EXT_conditional_rendering
        MeshShaderUnavailable = 19,             // a MeshShaders pass, and the device has no VK_EXT_mesh_shader
        DeviceAddressesUnavailable = 20,        // a shader reads buffers by address, and the ResourceContext has none
        SoleQueueUnusable = 21,                 // RealizeInputs::SoleQueue says which queues it takes
        SoleQueueGraphicsWork = 22,             // the sink has an LM710 for each pass and frame target
        DescriptorTableUnavailable = 23         // the sink has an LM711 for each pass that reads the table
    };

    [[nodiscard]] std::string_view ToString(RealizeError error) noexcept;

    class Graph;
    using RealizeResult = std::expected<std::unique_ptr<Graph>, RealizeError>;

    class Graph
    {
    public:
        // Creates every graph-declared resource through ResourceContext and keeps the futures, builds the layouts and
        // the shader objects, and registers the graph's timeline with the context. Does not block.
        [[nodiscard]] static RealizeResult Realize(CompiledGraph&& compiled, const RealizeInputs& inputs);

        // Blocks: waits for the GPU to finish the graph's last submit, then destroys what the graph created.
        ~Graph();
        Graph(const Graph&) = delete;
        Graph& operator=(const Graph&) = delete;
        Graph(Graph&&) = delete;
        Graph& operator=(Graph&&) = delete;

        // Never blocks (T1). One frame at most.
        [[nodiscard]] TickResult Tick(std::chrono::duration<double> delta_time);
        // Never blocks, and records nothing: moves resource creation on (the placed rows, once their heaps exist),
        // polls every row and every pipeline, and returns true when every resource row exists (Created or Complete)
        // and every pipeline is Ready. An image sized from a frame target does not count: Tick makes it from the
        // target's extent. Before then, a Tick skips each pass whose row is missing (NotCreated) or whose pipeline is
        // still compiling (PipelinePending) and runs the rest, so an app that needs whole frames (a simulation step)
        // calls this until it is true, and only then ticks. A Failed row or pipeline keeps it false.
        [[nodiscard]] bool Ready();
        // Desktop only, and never inside Tick: blocks until the next Tick's frame slot is free, or the timeout passes.
        // Returns false on a timeout.
        [[nodiscard]] bool WaitForFrameSlot(std::chrono::nanoseconds timeout);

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
        // keeps owning the buffer, and frees an old one only after LastSubmit() passes (CC-R4). A key that is not an
        // imported buffer of this graph is ignored.
        void Supply(ResourceKey<Buffer> resource, rhi::ResourceFuture<GraphicsResource>&& future);
        // As above, and the graph's first submit on each queue that uses this object waits for `supplier_wait` on the GPU:
        // work outside the graph (another graph's write, or a read of the old contents) that must end first. Later submits
        // on that queue are behind that wait, so the graph drops it: the semaphore must live until the first such submit on
        // each queue finishes. An empty wait (Value 0, or not Submitted) is the same as the form above. Vulkan only.
        void Supply(ResourceKey<Buffer> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                    const rhi::GpuWait& supplier_wait);
        // An imported image's object, and the usage it is in when the graph gets it (its first barrier starts from
        // that usage's layout). The rules of the buffer form apply: a new epoch, and the supplier keeps owning it.
        void Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                    ImageUsageBits usage_at_handoff);
        // As above, with a wait: the rules of the buffer form with a wait apply.
        void Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                    ImageUsageBits usage_at_handoff, const rhi::GpuWait& supplier_wait);
        // For a texture that a shader finds through a handle in a buffer, and that no import names. Call it with the
        // Completion() of the upload before you store the handle. True: the GPU has finished the upload, and the graph's
        // next submit on each queue waits for it. That wait makes the contents visible, and it holds nothing. False: the
        // upload is still running, and nothing waits. Keep the other handle, and ask again in a later frame. Never blocks.
        // The semaphore must live until the next submit on each queue finishes. Vulkan only.
        [[nodiscard]] bool WaitForUpload(const rhi::GpuWait& upload);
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

        // LoomDebugModes::FullBarriers only, from the next Tick: the passes that get the extra barrier. The first form
        // takes the compiled pass indices first_pass to last_pass, both included (the order of
        // CompiledGraph::PassKeys()); the second, each pass of a group (SequenceBuilder::OpenGroup). The first form
        // with 0 and PassCount() - 1 sets every pass again. Ignored when the mode is off.
        void SetDebugBarriers(int32_t first_pass, int32_t last_pass);
        void SetDebugBarriers(PassGroupKey group);

        // The scalability hook (step 7 Q4): the render extent of the target is its extent x scale, 0 < scale <= 1.
        // Viewports change at once and no image is made again. False, and no change, for another scale or key.
        [[nodiscard]] bool SetRenderScale(FrameTargetKey target, float scale);
        // A frame target's three extents (TargetExtents.hpp), or nothing for a key the graph did not import
        [[nodiscard]] std::optional<TargetExtents> ExtentsOf(FrameTargetKey target) const noexcept;

        // For the app's ResourceContext::Tick: the graph's timeline, and the value its next submit signals.
        [[nodiscard]] rhi::TimelineSemaphoreHandle Timeline() const noexcept;
        [[nodiscard]] uint64_t PendingValue() const noexcept;
        // The last submit: wait on it before a transfer reads what the graph wrote. Value 0 before the first submit.
        [[nodiscard]] rhi::GpuWait LastSubmit() const noexcept;

        // The object of a buffer row, or a null resource while it does not exist. A CpuAccess::Upload row has one object
        // per frame slot: this is the one that the last submit read.
        [[nodiscard]] GraphicsResource BufferOf(ResourceKey<Buffer> resource) const noexcept;
        // The object of an image row, or a null resource while it does not exist.
        [[nodiscard]] GraphicsResource ImageOf(ResourceKey<Image> resource) const noexcept;
        [[nodiscard]] const FramePlan& LastPlan() const noexcept;
        // Which rows share memory, and where. Empty with MemoryAliasing::Off, or when no two rows can share.
        [[nodiscard]] const AliasLayout& Aliases() const noexcept;
        // The heaps and the rows in each, as text
        [[nodiscard]] std::string ExplainAliasing() const;
        [[nodiscard]] const CompiledGraph& Compiled() const noexcept;
        // The per-pass times of the latest collected frame, when Realize had PassTimestamps::On. With async compute,
        // the scopes of both queues, graphics first.
        [[nodiscard]] std::optional<rhi::GpuTimingBlock> LatestTimings() const;
        // True when the AsyncCompute passes run on their own queue, beside the graphics queue: the graph has one, and
        // RealizeInputs gave an AsyncComputeQueue. False with a SoleQueue: nothing runs beside it.
        [[nodiscard]] bool RunsAsyncCompute() const noexcept;

    private:
        explicit Graph(std::unique_ptr<GraphImpl> impl) noexcept;
        void setParams(KeyRef params, std::span<const std::byte> bytes, uint32_t alignment, std::source_location where);

        std::unique_ptr<GraphImpl> impl;
    };

    // The device facts that Compile needs, read from the physical device.
    [[nodiscard]] ShaderDeviceLimits ShaderLimitsOf(const rhi::Device& device);
    [[nodiscard]] LayoutLimits LayoutLimitsOf(const rhi::Device& device);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_GRAPH_HPP
