#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_GRAPH_IMPL_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_GRAPH_IMPL_HPP
#include "AliasLayout.hpp"
#include "CommandPool.hpp"
#include "CompiledGraph.hpp"
#include "containers/SmallVector.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "HostRows.hpp"
#include "LoomFrame.hpp"
#include "TargetExtents.hpp"
#include "GpuTimers.hpp"
#include "LoomGraph.hpp"
#include "ParamsStore.hpp"
#include "PlanQueues.hpp"
#include "ResourceFuture.hpp"
#include "RhiTypes.hpp"
#include "Semaphore.hpp"
#include "ShaderProgram.hpp"
#include "record/RasterRecording.hpp"
#include "runtime/AddressSlices.hpp"
#include <vulkan/vulkan_core.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

class ResourceContext;

// The Vulkan backend's state. Realize.cpp builds it, tick/ and record/ run it, GraphImpl.cpp tears it down. Every
// array is sized at Realize, so a Tick allocates nothing.
namespace loom
{
    class DiagnosticSink;

    // One resource row. Future is the graph's own create, or the last Supply; it is empty for an import that nothing
    // supplied yet. Reported holds the epoch whose failure (LM701, LM702) the sink already has, so each is reported once.
    struct RowRuntime
    {
        rhi::ResourceFuture<GraphicsResource> Future;
        bool Owned{ false };
        bool KindMismatch{ false };     // LM701 for this epoch: the passes treat the row as Failed
        bool ImportChecked{ false };    // Avoids repeated CheckImport calls on each tick
        uint32_t Reported{ 0u };
        // The outside work that must finish before the graph uses this epoch's object (Supply with a GpuWait): an
        // encoder's read on another queue, for example. Value 0 when there is none, and once no lane needs it.
        rhi::GpuWait SupplierWait;
        // [lane]: no submit on the lane's queue has waited yet. One wait also covers every later submit on that queue.
        std::array<bool, k_QueueLaneCount> SupplierWaitPending{};
    };

    // A supplier wait that the current submit has on one lane
    struct SubmittedWait
    {
        int32_t Row{ -1 };
        QueueLane Lane{ QueueLane::Graphics };
    };

    // Graph::WaitForUpload: an upload that the GPU has finished, and the queues whose next submit waits for it. One entry
    // per semaphore, with the largest value.
    struct UploadWait
    {
        rhi::GpuWait Wait;
        std::array<bool, k_QueueLaneCount> Pending{};
    };

    // One view (FrozenGraph::Views): its object for the parent row's current epoch. An empty future: none made yet.
    struct ViewRuntime
    {
        rhi::ResourceFuture<GraphicsResource> Future;
        uint32_t Epoch{ 0u };           // the parent epoch that Future was made for
    };

    // The Vulkan objects of one pipeline. The set layouts are one per group, 0 to the highest group the slots use. A
    // pipeline that reads the descriptor table then has an empty layout for each set below the table's set.
    struct PipelineRuntime
    {
        foundation::SmallVector<VkDescriptorSetLayout, 6> SetLayouts;
        int32_t GroupCount{ 0 };        // the sets that the passes allocate: the first GroupCount layouts
        int32_t TableSet{ -1 };         // where the descriptor table binds, or -1
        VkPipelineLayout Layout{ VK_NULL_HANDLE };
        rhi::PipelineLayoutHandle LayoutHandle;
        std::unique_ptr<rhi::ShaderProgram> Program;
        rhi::ShaderStageFlags PushStages{ rhi::ShaderStageFlags::None };
        uint32_t PushBytes{ 0u };
    };

    // What the compile thread needs to make one pipeline's shader objects. Realize fills it; after the thread starts,
    // only the thread reads it. The options it builds keep spans into LayoutHandles and PushConstant.
    struct PipelineJob
    {
        int32_t Pipeline{ -1 };
        foundation::SmallVector<rhi::DescriptorSetLayoutHandle, 8> LayoutHandles;
        foundation::SmallVector<rhi::DescriptorBindingDescription, 16> LayoutBindings;     // for the cache key
        rhi::PushConstantRange PushConstant{};
        bool HasPush{ false };
        int32_t FailureCode{ 0 };       // the native result of a failed create, for LM705
        std::string_view FailureText;   // the result's message (static text)
    };

    // One pass's descriptor sets, one set of groups per (frame slot, ring phase) (spec R3): a pass that binds history
    // rings has Phases = the least common multiple of their copy counts, else 1. With
    // instance = frame_slot * Phases + phase. The arrays are the graph's, one block per pass, so that Tick reads every
    // pass's entries from three contiguous arrays:
    //  - GraphImpl::DescriptorSets[FirstSet + instance * GroupCount + group]
    //  - GraphImpl::WrittenEpochs[FirstWrittenEpoch + instance * SlotCount + slot]: the epoch of the slot's row when
    //    that set was last written; 0 means never
    //  - GraphImpl::InstanceGenerations[FirstInstance + instance]: the SupplyGeneration of the last write, which lets
    //    WriteDescriptors skip an instance when nothing was supplied since
    struct PassRuntime
    {
        int32_t GroupCount{ 0 };
        int32_t Phases{ 1 };
        int32_t FirstSet{ 0 };
        int32_t FirstWrittenEpoch{ 0 };
        int32_t FirstInstance{ 0 };
    };

    // With async compute, Pool has one command buffer per graphics segment and ComputePool one per compute segment
    // (GraphImpl::SegmentBuffers each); without it, Pool has one and ComputePool is empty.
    struct FrameSlotRuntime
    {
        rhi::CommandPool Pool;
        uint64_t SignaledValue{ 0u };   // the timeline value of the last submit that used this slot
        std::optional<rhi::CommandPool> ComputePool;
    };

    // One frame target (step 7). Target is the caller's object. Acquired is this Tick's image, or nothing. Presented:
    // the graph has presented to it, so its teardown waits for the presents.
    struct TargetRuntime
    {
        FrameTarget* Target{ nullptr };
        TargetExtents Extents;
        std::optional<AcquiredTarget> Acquired;
        bool Presented{ false };
    };

    // A settled resize's new image for one copy of an OfTarget image. Every new image of a target swaps in on one
    // Tick, once all of them exist (step 7, round 2 Q1).
    struct NextImage
    {
        int32_t Copy{ -1 };
        rhi::ResourceFuture<GraphicsResource> Future;
    };

    // The object of one host-written row for one frame slot, and its mapped memory (an empty future until the object
    // exists). The memory is coherent, so a write needs no flush.
    struct HostCopy
    {
        rhi::ResourceFuture<GraphicsResource> Future;
        rhi::ResourceFuture<void*> Mapped;
    };

    struct GraphImpl;

    // The object of a host-written row that frame `frame_index` reads
    [[nodiscard]] const HostCopy& HostCopyOf(const GraphImpl& graph, int32_t host_row, int64_t frame_index) noexcept;

    // The object of one copy (CompiledData::CopyRows) of a resource row: a row's first copy is the row's own future,
    // and a ring's other copies follow every row (CompiledData::RowCount). A host-written row gives the object of this
    // frame's slot. Not for a frame-target row.
    [[nodiscard]] const rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(const GraphImpl& graph, int32_t copy) noexcept;
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(GraphImpl& graph, int32_t copy) noexcept;

    // The image and view of an image copy: a resource row's object, or a frame target's acquired image
    [[nodiscard]] VkImage ImageOfCopy(const GraphImpl& graph, int32_t copy) noexcept;
    [[nodiscard]] VkImageView ViewOfCopy(const GraphImpl& graph, int32_t copy) noexcept;

    // The instance of a pass's sets that frame `frame_index` uses.
    [[nodiscard]] int32_t SetInstanceOf(const PassRuntime& pass, int32_t frame_slot, int64_t frame_index) noexcept;

    struct GraphImpl
    {
        GraphImpl(CompiledGraph&& compiled, const RealizeInputs& inputs);
        ~GraphImpl();

        CompiledGraph Compiled;
        ResourceContext& Resources;
        const rhi::Device& Device;
        DiagnosticSink& Sink;
        VkDevice VulkanDevice{ VK_NULL_HANDLE };
        // The general queue, or RealizeInputs::SoleQueue. ComputeOnly: it is a SoleQueue, so barriers keep only what a
        // compute queue has.
        rhi::QueueHandle Queue;
        uint32_t QueueFamily{ 0u };
        bool ComputeOnly{ false };

        rhi::TimelineSemaphore Timeline;
        uint64_t LastSignaled{ 0u };
        rhi::OperationFuture TimelineRegistration;
        bool RegistrationReported{ false };             // LM709 went to the sink

        std::vector<RowRuntime> Rows;                   // [resource row]; frame-target rows have none
        std::vector<ViewRuntime> Views;                 // [view]: made by PollRows for each epoch of the parent
        // Aliasing: the packing, one heap per AliasLayout::Heaps entry, and the placed rows that wait for their heap.
        // A placed row's future is empty until Tick makes it (CreatePlacedRows).
        AliasLayout Aliases;
        std::vector<rhi::ResourceFuture<GraphicsResource>> Heaps;
        std::vector<int32_t> PendingPlacedRows;
        // the history copies after each row's first: ExtraCopies[copy - RowCount] (CompiledData::ExtraCopyBase)
        std::vector<rhi::ResourceFuture<GraphicsResource>> ExtraCopies;
        std::vector<PipelineRuntime> Pipelines;
        // The shader objects are made on their own thread (round 2 Q6): an ownership handoff, no lock. Realize fills
        // PipelineJobs and starts PipelineWorker; then only the worker touches the jobs and writes
        // PipelineRuntime::Program, and it publishes each pipeline with one release store to PipelineAtomics. Tick
        // copies the atomics (acquire) into PipelineStates, the span that DecideRuns reads, and reads Program only for
        // a Ready pipeline. PipelineReported: LM705 went to the sink.
        std::vector<PipelineJob> PipelineJobs;
        std::vector<std::atomic<PipelineReadiness>> PipelineAtomics;    // [pipeline]
        std::vector<PipelineReadiness> PipelineStates;                  // [pipeline]
        std::vector<uint8_t> PipelineReported;                          // [pipeline]
        bool AllPipelinesSettled{ false };                              // none Pending: PollPipelines has no work
        bool AllPipelinesReady{ false };                                // every pipeline Ready (DecideHints)
        std::jthread PipelineWorker;
        std::vector<PassRuntime> Passes;
        std::vector<VkDescriptorSet> DescriptorSets;       // PassRuntime says how each pass indexes these three
        std::vector<uint32_t> WrittenEpochs;
        std::vector<uint64_t> InstanceGenerations;
        std::vector<FrameSlotRuntime> FrameSlots;
        VkDescriptorPool DescriptorPool{ VK_NULL_HANDLE };
        int64_t FrameIndex{ 0 };

        // the core's state. States[row] is what the last poll saw; Sync has one entry per copy.
        std::vector<ResourceState> States;
        std::vector<ResourceSync> Sync;
        std::vector<PassControl> Controls;
        std::vector<uint64_t> UnknownTriggers;          // keys Trigger reported as LM706, each once
        ParamsStore Params;
        // CpuAccess::Upload buffers: the contents, and HostCopies[host row * FrameSlots.size() + frame slot]. Their Rows
        // entries have no future.
        HostRows Host;
        std::vector<HostCopy> HostCopies;
        // Device addresses (AddressBlocks.cpp): one mapped uniform buffer with every block. AddressedRows[row] is 1 for a
        // buffer that some pass reads through its address: it must have one before the pass can run.
        HostCopy AddressBlocks;
        ResourceReadiness AddressBlocksReadiness{ ResourceReadiness::Pending };
        AddressSliceLayout AddressSlices;
        std::vector<uint8_t> AddressedRows;             // [row]
        // Descriptor handles. HandledRows[row] is 1 for an image that some pass reads through the handle of its own view
        std::vector<uint8_t> HandledRows;               // [row]
        rhi::DescriptorSetHandle DescriptorTable;       // the context's set; null when it has none
        VkDescriptorSetLayout DescriptorTableLayout{ VK_NULL_HANDLE };
        FramePlan Plan;

        // Tick's scratch, sized at Realize
        std::vector<rhi::SemaphoreSubmitInfo> WaitScratch;
        std::vector<SubmittedWait> SubmittedWaits;              // one per use, so a row can be here more than once
        std::vector<VkWriteDescriptorSet> WriteScratch;
        std::vector<VkDescriptorBufferInfo> BufferInfoScratch;
        std::vector<VkDescriptorImageInfo> ImageInfoScratch;
        std::vector<VkImageMemoryBarrier2> ImageBarrierScratch;
        std::vector<VkImageAspectFlags> CopyAspects;            // [copy]: PrepareBarrierAspects

        std::optional<rhi::GpuTimers> Timers;
        std::vector<uint64_t> PassTimerHashes;          // [pass]: rhi::HashGpuTimerName of the pass name, at Realize
        uint32_t CreatedRowCount{ 0u };
        uint32_t SupplierWaitRows{ 0u };   // the rows whose SupplierWait has a value
        std::vector<UploadWait> UploadWaits;
        bool AllRowsSettled{ false };
        bool AllRowsRecordable{ false };   // every row Created or Complete (DecideHints); frame-target rows always are
        uint64_t SupplyGeneration{ 1u };

        // Step 7: frame targets, the OfTarget images that a settled resize is making, the objects that wait to be
        // destroyed once they exist, and the destroys in flight
        std::vector<TargetRuntime> Targets;             // [frame target]
        double SettleSeconds{ 0.0 };
        std::vector<NextImage> NextImages;
        std::vector<rhi::ResourceFuture<GraphicsResource>> Retired;
        std::vector<rhi::OperationFuture> Destroys;

        // Draw passes: the dynamic-state entry points, and the LoomFrame buffer (one buffer, updated at the start of
        // each frame's command buffer)
        RasterFunctions Raster;
        rhi::ResourceFuture<GraphicsResource> LoomFrameBuffer;
        bool HasLoomFrame{ false };
        LoomFrameConstants FrameConstants{};
        double TimeSeconds{ 0.0 };
        float DeltaSeconds{ 0.0f };

        // RunIf passes: the conditional rendering entry points, loaded at Realize when any pass has a predicate
        PredicateFunctions Predicates;

        // MeshShaders passes: the mesh draw entry points, loaded at Realize when any pass has a mesh stage
        MeshFunctions Mesh;

        // LoomDebugModes (the README, "Debug modes"). DebugBarrierPass[pass] is 1 for each pass that gets the extra
        // barrier. PoisonCopies and PoisonImages are Tick's scratch: the copies to fill or clear in this frame.
        LoomDebugModes Debug{};
        rhi::ShaderBinaryCache* ShaderCache{ nullptr };     // RealizeInputs::ShaderCache: only the pipeline thread uses it
        std::vector<uint8_t> DebugBarrierPass;
        std::vector<uint8_t> PoisonEveryFrame;          // [row]: a buffer that may alias (AliasCandidates)
        std::vector<int32_t> PoisonCopies;
        std::vector<rhi::ImageBarrier> PoisonImages;

        // Async compute (PlanQueues.hpp; the README, "Async compute"). ComputeQueue is valid only when a pass has
        // QueueAffinity::AsyncCompute and RealizeInputs gave a queue; otherwise every pass runs on Queue and the rest
        // of this block is empty. Each lane's segments signal its own segment timeline. The frame's last batch, on the
        // graphics queue, waits for the compute lane's last segment and signals Timeline, so Timeline (the frame
        // slots, LastSubmit, teardown) still means "the whole frame is done".
        rhi::QueueHandle ComputeQueue;
        uint32_t ComputeFamily{ 0u };
        std::optional<rhi::TimelineSemaphore> GraphicsSegments;
        std::optional<rhi::TimelineSemaphore> ComputeSegments;
        uint32_t SegmentBuffers{ 0u };                  // command buffers per pool: the most segments a lane can have
        QueueSyncState QueueSync;
        std::vector<QueueLane> PassLanes;               // [pass]
        std::vector<uint8_t> ReadsFrameConstants;       // [pass]
        std::optional<rhi::GpuTimers> ComputeTimers;
        std::optional<rhi::GpuTimingBlock> MergedTimings;   // the latest frame's scopes of both lanes
        std::vector<rhi::GpuTimingBlock> TakenTimings;      // CollectTimings' scratch; its blocks keep their capacity
        // the submit's scratch: every wait and signal, then the batches that point into them
        std::vector<rhi::SemaphoreSubmitInfo> ComputeWaitScratch;
        std::vector<rhi::SemaphoreSubmitInfo> SegmentSemaphores;
        std::vector<rhi::CommandBufferHandle> SegmentCommandBuffers;
        std::vector<rhi::SubmitInfo> GraphicsBatches;
        std::vector<rhi::SubmitInfo> ComputeBatches;
    };

    // GraphImpl.cpp: blocks until the graph's timeline reaches `value`, or the timeout passes. False on a timeout.
    [[nodiscard]] bool WaitForTimeline(const GraphImpl& graph, uint64_t value, uint64_t timeout_ns);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_GRAPH_IMPL_HPP
