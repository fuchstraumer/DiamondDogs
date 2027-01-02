#include "Realize.hpp"
#include "AliasLayout.hpp"
#include "FrameTarget.hpp"
#include "LoomFrame.hpp"
#include "LoomKeys.hpp"
#include "PassStatements.hpp"
#include "PlanQueues.hpp"
#include "RealizeUtils.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "ResourceFuture.hpp"
#include "RhiFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "RhiHandle.hpp"
#include "Records.hpp"
#include "TargetExtents.hpp"
#include "VulkanMapping.hpp"
#include "CommandPool.hpp"
#include "CompiledGraph.hpp"
#include "DescriptorHandles.hpp"
#include "Device.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceDescriptorTable.hpp"
#include "ResourcePlacement.hpp"
#include "ResourceTypes.hpp"
#include "SoleQueue.hpp"
#include "alias/Packing.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include <atomic>
#include <cstddef>
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "record/RasterRecording.hpp"
#include "size/SizedGraph.hpp"
#include "containers/SmallVector.hpp"
#include <stop_token>
#include <thread>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstdint>
#include <vector>

using namespace foundation; // smallvector and other foundation utilities

// Realize: checks that this backend can run the graph, then creates what the graph runs on. Loom builds its own
// layouts and shader objects from the compiled slot table and the copied SPIR-V (step 5 fork F1), so nothing here
// reads the bundle.
namespace loom
{

    RealizeError CheckSupported(const CompiledData& data, const RealizeInputs& inputs)
    {
        if (data.CodeFormat != lodestone::ShaderCodeFormat::Spirv)
        {
            return RealizeError::CodeNotSpirv;
        }

        if (inputs.TargetSettleSeconds < 0.0)
        {
            return RealizeError::SettleUnset;
        }

        // views (ImageViewDeclaration): of an import with no history only, for now. A declared multi-planar image
        // needs creation flags (mutable format, extended usage) that Realize does not set, and a history ring would
        // need a view per copy.
        for (const FrozenView& view : data.Frozen.Views)
        {
            const FrozenResource& parent = data.Frozen.Resources[view.Parent.Value];
            const bool supported = parent.Origin == ResourceOrigin::Imported && data.CopyCounts[view.Parent.Value] == 1;

            if (!supported)
            {
                return RealizeError::BindingNotYet;
            }
        }

        // vertices are pulled (step 7 Q8)
        for (const FrozenPass& pass : data.Frozen.Passes)
        {
            if (!pass.VertexBuffers.empty())
            {
                return RealizeError::BindingNotYet;
            }
        }

        // LoomFrame holds a fixed count of targets
        if (data.Frozen.FrameTargets.size() > k_LoomMaxFrameTargets)
        {
            return RealizeError::ResourceKindNotYet;
        }

        for (const FrozenFrameTarget& target : data.Frozen.FrameTargets)
        {
            const auto boundHere = [&target](const FrameTargetBinding& binding)
            {
                return binding.Key.Hash == target.Key.Hash;
            };

            if (std::ranges::none_of(inputs.FrameTargets, boundHere))
            {
                return RealizeError::FrameTargetUnbound;
            }
        }

        for (int32_t rowIndex = 0; rowIndex < static_cast<int32_t>(data.Frozen.Resources.size()); ++rowIndex)
        {
            const RealizeError resource = CheckResource(data, rowIndex);

            if (resource != RealizeError::Invalid)
            {
                return resource;
            }
        }

        for (const BindingSlot& slot : data.Slots)
        {
            // Bind refused an address in the push constants, so this one is in an AddressBlock slot
            if (slot.Form == lodestone::PlacementKind::Pointer)
            {
                if (!inputs.Resources.DeviceAddressesEnabled())
                {
                    return RealizeError::DeviceAddressesUnavailable;
                }

                continue;
            }

            if (!SlotIsSupported(slot))
            {
                return RealizeError::BindingNotYet;
            }
        }

        const RealizeError table = CheckDescriptorTable(data, inputs);

        if (table != RealizeError::Invalid)
        {
            return table;
        }

        return CheckSoleQueue(data, inputs);
    }

    RealizeError CreatePipelines(GraphImpl& graph)
    {
        const CompiledData& data = graph.Compiled.Data();
        const size_t pipelineCount = data.Pipelines.size();
        graph.Pipelines.resize(pipelineCount);
        graph.PipelineJobs.reserve(pipelineCount);
        graph.PipelineAtomics = std::vector<std::atomic<PipelineReadiness>>(pipelineCount);
        graph.PipelineStates.assign(pipelineCount, PipelineReadiness::Pending);
        graph.PipelineReported.assign(pipelineCount, uint8_t{ 0u });
        // null handles when the context has no table: CheckDescriptorTable let no pipeline that reads it through
        const rhi::bindless::DescriptorTable table = rhi::bindless::GetDescriptorTable(graph.Resources);
        graph.DescriptorTable = table.Set;
        graph.DescriptorTableLayout = table.Layout.As<VkDescriptorSetLayout>();

        for (size_t index = 0u; index < pipelineCount; ++index)
        {
            const CompiledPipeline& compiled = data.Pipelines[index];

            // a pipeline that no pass uses has nothing to make
            if (compiled.LayoutPass < 0)
            {
                graph.PipelineAtomics[index].store(PipelineReadiness::Ready, std::memory_order_relaxed);
                continue;
            }

            graph.PipelineAtomics[index].store(PipelineReadiness::Pending, std::memory_order_relaxed);
            const RealizeError error = CreatePipeline(graph, static_cast<int32_t>(index), compiled, graph.Pipelines[index]);

            if (error != RealizeError::Invalid)
            {
                return error;
            }
        }

        // the handoff: from here, only the worker touches PipelineJobs and each PipelineRuntime::Program
        const auto compile = [&graph](std::stop_token stop)
        {
            const CompiledData& compiledData = graph.Compiled.Data();

            for (PipelineJob& job : graph.PipelineJobs)
            {
                if (stop.stop_requested())
                {
                    return;
                }

                const CompiledPipeline& compiledPipeline = compiledData.Pipelines[job.Pipeline];
                // the cache key has the bindings of each layout, and the table's counts are the context's: two contexts
                // with tables of different sizes would share a binary
                rhi::ShaderBinaryCache* const cache = compiledPipeline.ReadsDescriptorTable ? nullptr : graph.ShaderCache;
                const bool made = MakeShaderObjects(graph.Device, cache, compiledPipeline, job, graph.Pipelines[job.Pipeline]);
                const PipelineReadiness state = made ? PipelineReadiness::Ready : PipelineReadiness::Failed;
                graph.PipelineAtomics[job.Pipeline].store(state, std::memory_order_release);
            }
        };

        graph.PipelineWorker = std::jthread{ compile };
        return RealizeError::Invalid;
    }

    RealizeError CreateDescriptors(GraphImpl& graph, int32_t frame_slots)
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t passCount = static_cast<int32_t>(data.Passes.size());
        graph.Passes.resize(passCount);

        uint32_t setCount = 0u;
        SmallVector<VkDescriptorPoolSize, 8> poolSizes;

        const auto countType = [&poolSizes](VkDescriptorType type, int32_t instances)
        {
            const auto sameType = [type](const VkDescriptorPoolSize& size)
            {
                return size.type == type;
            };

            const auto existing = std::ranges::find_if(poolSizes, sameType);

            if (existing == poolSizes.end())
            {
                poolSizes.push_back(VkDescriptorPoolSize{ type, static_cast<uint32_t>(instances) });
                return;
            }

            existing->descriptorCount += static_cast<uint32_t>(instances);
        };

        int32_t epochCount = 0;
        int32_t instanceCount = 0;

        for (int32_t passIndex = 0; passIndex < passCount; ++passIndex)
        {
            const int32_t pipeline = data.LaidOut.Passes[passIndex].Pipeline;

            if (pipeline == k_NoPipeline)
            {
                continue;
            }

            const BoundPass& bound = data.BoundPasses[passIndex];
            PassRuntime& pass = graph.Passes[passIndex];
            pass.GroupCount = graph.Pipelines[pipeline].GroupCount;
            pass.Phases = PhasesOf(data, bound);
            const int32_t instances = frame_slots * pass.Phases;

            // this pass's blocks in the graph's arrays
            pass.FirstSet = static_cast<int32_t>(setCount);
            pass.FirstWrittenEpoch = epochCount;
            pass.FirstInstance = instanceCount;
            setCount += static_cast<uint32_t>(pass.GroupCount * instances);
            epochCount += instances * bound.SlotCount;
            instanceCount += instances;

            for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
            {
                if (!HasDescriptor(data.Slots[slotIndex]))
                {
                    continue;
                }

                // CheckSupported let only kinds with a descriptor type through; an array slot takes one per element
                countType(*ToDescriptorType(data.Slots[slotIndex].Kind, data.SlotReflectedAccess[slotIndex] != ResourceAccess::Read),
                          instances * static_cast<int32_t>(data.Slots[slotIndex].ArrayCount));
            }
        }

        if (setCount == 0u)
        {
            return RealizeError::Invalid;
        }

        graph.DescriptorSets.assign(setCount, VK_NULL_HANDLE);
        graph.WrittenEpochs.assign(static_cast<size_t>(epochCount), 0u);
        graph.InstanceGenerations.assign(static_cast<size_t>(instanceCount), 0u);

        const VkDescriptorPoolCreateInfo poolInfo
        {
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            nullptr,
            0,
            setCount,
            static_cast<uint32_t>(poolSizes.size()),
            poolSizes.data()
        };

        if (vkCreateDescriptorPool(graph.VulkanDevice, &poolInfo, nullptr, &graph.DescriptorPool) != VK_SUCCESS)
        {
            return RealizeError::DescriptorPoolFailed;
        }

        for (int32_t passIndex = 0; passIndex < passCount; ++passIndex)
        {
            PassRuntime& pass = graph.Passes[passIndex];

            if (pass.GroupCount == 0)
            {
                continue;
            }

            const PipelineRuntime& pipeline = graph.Pipelines[data.LaidOut.Passes[passIndex].Pipeline];
            const int32_t instances = frame_slots * pass.Phases;

            for (int32_t instance = 0; instance < instances; ++instance)
            {
                const VkDescriptorSetAllocateInfo allocateInfo
                {
                    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                    nullptr,
                    graph.DescriptorPool,
                    static_cast<uint32_t>(pass.GroupCount),
                    pipeline.SetLayouts.data()
                };

                VkDescriptorSet* sets = graph.DescriptorSets.data() + pass.FirstSet +
                                        static_cast<size_t>(instance) * pass.GroupCount;

                if (vkAllocateDescriptorSets(graph.VulkanDevice, &allocateInfo, sets) != VK_SUCCESS)
                {
                    return RealizeError::DescriptorPoolFailed;
                }
            }
        }

        return RealizeError::Invalid;
    }

    void PrepareAsyncCompute(GraphImpl& graph, const RealizeInputs& inputs)
    {
        const CompiledData& data = graph.Compiled.Data();

        const auto asyncPass = [](const FrozenPass& pass)
        {
            return pass.Affinity == QueueAffinity::AsyncCompute;
        };

        const bool anyAsync = std::ranges::any_of(data.Frozen.Passes, asyncPass);
        const rhi::QueueHandle queue = inputs.AsyncComputeQueue;

        // no async pass, no queue, or the graphics queue itself: one lane, as before async compute
        if (!anyAsync || !queue.IsValid() || queue == graph.Device.GetGeneralQueue())
        {
            return;
        }

        graph.ComputeFamily = ComputeFamilyOf(graph.Device, queue).value_or(graph.Device.GetQueueFamilyIndices().Graphics);
        graph.ComputeQueue = queue;
        graph.GraphicsSegments.emplace(graph.Device.Handle());
        graph.ComputeSegments.emplace(graph.Device.Handle());
        // a segment opens only for work: at most one per run and one per level batch (no more levels than runs), plus
        // the frame-start work, the clears and the frame-end batch
        graph.SegmentBuffers = static_cast<uint32_t>(graph.Compiled.PassCount()) * 2u + 3u;
        graph.PassLanes.assign(data.Passes.size(), QueueLane::Graphics);
        graph.ReadsFrameConstants.assign(data.Passes.size(), uint8_t{ 0u });

        for (size_t pass = 0u; pass < data.Passes.size(); ++pass)
        {
            if (data.Frozen.Passes[pass].Affinity == QueueAffinity::AsyncCompute)
            {
                graph.PassLanes[pass] = QueueLane::Compute;
            }

            const BoundPass& bound = data.BoundPasses[pass];

            for (int32_t slot = bound.FirstSlot; slot < bound.FirstSlot + bound.SlotCount; ++slot)
            {
                if (data.Slots[slot].BuiltIn == BuiltInBinding::LoomFrame)
                {
                    graph.ReadsFrameConstants[pass] = 1u;
                }

            }
        }
    }

    RealizeError CreateFrameSlots(GraphImpl& graph, int32_t frame_slots)
    {
        const rhi::CommandPool::Type poolType = graph.ComputeOnly ? rhi::CommandPool::Type::Compute : rhi::CommandPool::Type::Graphics;
        const bool async = graph.ComputeQueue.IsValid();
        const uint32_t buffers = async ? graph.SegmentBuffers : 1u;
        graph.FrameSlots.reserve(static_cast<size_t>(frame_slots));

        for (int32_t frameSlot = 0; frameSlot < frame_slots; ++frameSlot)
        {
            FrameSlotRuntime& slot = graph.FrameSlots.emplace_back(
                FrameSlotRuntime{ rhi::CommandPool(graph.Device.Handle(), poolType, graph.QueueFamily), 0u });

            if (slot.Pool.AllocateCommandBuffers(buffers).IsFailure())
            {
                return RealizeError::CommandPoolFailed;
            }

            if (!async)
            {
                continue;
            }

            slot.ComputePool.emplace(graph.Device.Handle(), rhi::CommandPool::Type::Compute, graph.ComputeFamily);

            if (slot.ComputePool->AllocateCommandBuffers(buffers).IsFailure())
            {
                return RealizeError::CommandPoolFailed;
            }
        }

        return RealizeError::Invalid;
    }

    void CreateResources(GraphImpl& graph, MemoryAliasing aliasing)
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t resourceCount = static_cast<int32_t>(data.Frozen.Resources.size());
        graph.Host.Prepare(graph.Compiled, static_cast<int32_t>(graph.FrameSlots.size()));
        CreateHostCopies(graph);
        graph.Rows.resize(resourceCount);
        graph.Views.resize(data.Frozen.Views.size());
        graph.States.assign(data.RowCount, ResourceState{ .Readiness = ResourceReadiness::Pending, .Epoch = 0u });

        // LoomDebugModes::Poison also fills each placed buffer at its takeover
        if (aliasing == MemoryAliasing::On || aliasing == MemoryAliasing::OnPoisoned)
        {
            PlanAliasing(graph, aliasing == MemoryAliasing::OnPoisoned || graph.Debug.Poison);
        }

        for (int32_t row = 0; row < resourceCount; ++row)
        {
            const FrozenResource& frozen = data.Frozen.Resources[row];

            // an import waits for Supply
            if (frozen.Origin != ResourceOrigin::Declared)
            {
                continue;
            }

            // no pass uses the row and no CPU copy reads it: it gets no object, and it never holds back a frame
            if (data.UnusedRows[row] != 0u)
            {
                graph.Rows[row].Owned = true;
                graph.States[row].Readiness = ResourceReadiness::Complete;
                continue;
            }

            // an OfTarget image waits for its target's first extent (Tick makes it)
            if (IsTargetSized(data, row))
            {
                graph.Rows[row].Owned = true;
                continue;
            }

            // CreateHostCopies made its objects, one per frame slot
            if (graph.Host.IndexOf(row) >= 0)
            {
                graph.Rows[row].Owned = true;
                graph.States[row].Epoch = 1u;
                continue;
            }

            // a placed row waits for its heap (CreatePlacedRows)
            if (graph.Aliases.IsPlaced(row))
            {
                graph.PendingPlacedRows.push_back(row);
                graph.Rows[row].Owned = true;
                graph.States[row].Epoch = 1u;
                continue;
            }

            switch (frozen.Kind)
            {
            case ResourceKind::Buffer:
                graph.Rows[row].Future = graph.Resources.CreateBuffer(RowBufferInfo(graph, row), {});
                break;
            case ResourceKind::Image:
                graph.Rows[row].Future = CreateImage(graph, row, frozen.Key.Name, data.Sized.Resources[row].Extent);
                break;
            case ResourceKind::Sampler:
                graph.Rows[row].Future = graph.Resources.CreateSampler(data.Frozen.Samplers[frozen.DeclarationIndex].CreateInfo);
                break;
            case ResourceKind::Invalid:
                break;
            }

            // a graph image starts with no contents: its first barrier changes it from Undefined
            graph.Rows[row].Owned = true;
            graph.States[row].Epoch = 1u;
        }

        CreateHistoryCopies(graph);

        CreateLoomFrameBuffer(graph);
    }

    RealizeError PrepareTargets(GraphImpl& graph, const RealizeInputs& inputs)
    {
        const CompiledData& data = graph.Compiled.Data();
        graph.Targets.resize(data.FrameTargets.size());

        for (size_t target = 0u; target < data.FrameTargets.size(); ++target)
        {
            const KeyRef key = data.Frozen.FrameTargets[target].Key;

            const auto boundHere = [key](const FrameTargetBinding& binding)
            {
                return binding.Key.Hash == key.Hash;
            };

            // CheckSupported found every binding
            const auto binding = std::ranges::find_if(inputs.FrameTargets, boundHere);
            TargetRuntime& runtime = graph.Targets[target];
            runtime.Target = &binding->Target;

            // a frame-target row is always recordable; each acquire starts a new epoch in Undefined
            ResourceState& state = graph.States[data.FrameTargets[target].Row];
            state.Readiness = ResourceReadiness::Created;
            state.FinalLayout = runtime.Target->FinalLayout();
        }

        const auto draws = [](const FrozenPass& pass)
        {
            return pass.Kind == PassKind::Draw;
        };

        if (std::ranges::any_of(data.Frozen.Passes, draws) && !LoadRasterFunctions(graph.VulkanDevice, graph.Raster))
        {
            return RealizeError::DrawStateUnavailable;
        }

        const auto predicated = [](const FrozenPass& pass)
        {
            return pass.Predicate.Buffer.IsValid();
        };

        // the entry points exist only when the device was created with VK_EXT_conditional_rendering
        if (std::ranges::any_of(data.Frozen.Passes, predicated) && !LoadPredicateFunctions(graph.VulkanDevice, graph.Predicates))
        {
            return RealizeError::ConditionalRenderingUnavailable;
        }

        const auto meshDraws = [](const FrozenPass& pass)
        {
            return pass.Kind == PassKind::Draw && pass.Shader.Mesh;
        };

        // the entry points exist only when the device was created with VK_EXT_mesh_shader
        if (std::ranges::any_of(data.Frozen.Passes, meshDraws) && !LoadMeshFunctions(graph.VulkanDevice, graph.Mesh))
        {
            return RealizeError::MeshShaderUnavailable;
        }

        return RealizeError::Invalid;
    }

    void CreatePlacedRows(GraphImpl& graph)
    {
        if (graph.PendingPlacedRows.empty())
        {
            return;
        }

        const auto settled = [](const rhi::ResourceFuture<GraphicsResource>& heap)
        {
            const rhi::FutureState state = heap.State();
            return state == rhi::FutureState::Complete || state == rhi::FutureState::Failed;
        };

        if (!std::ranges::all_of(graph.Heaps, settled))
        {
            return;
        }

        const CompiledData& data = graph.Compiled.Data();

        for (const int32_t row : graph.PendingPlacedRows)
        {
            const AliasPlacement& placement = graph.Aliases.Placements[row];
            const rhi::ResourceFuture<GraphicsResource>& heap = graph.Heaps[placement.Heap];
            const bool image = data.Frozen.Resources[row].Kind == ResourceKind::Image;

            // a failed heap costs the memory it would have saved, not the row: the row gets its own memory. The
            // barriers still treat it as aliased, which only waits longer than it must.
            if (heap.State() != rhi::FutureState::Complete)
            {
                graph.Rows[row].Future = image ? CreateImage(graph, row, data.Frozen.Resources[row].Key.Name,
                                                             data.Sized.Resources[row].Extent)
                                               : graph.Resources.CreateBuffer(PlacedBufferInfo(graph, row), {});
                continue;
            }

            const rhi::placement::Placement where{ .Heap = heap.Get(), .Offset = placement.Offset };

            if (image)
            {
                const ImageCreateInfo info = ImageInfoOf(graph, row, data.Frozen.Resources[row].Key.Name,
                                                         data.Sized.Resources[row].Extent);
                graph.Rows[row].Future = rhi::placement::CreatePlacedImage(graph.Resources, info, where);
                continue;
            }

            graph.Rows[row].Future = rhi::placement::CreatePlacedBuffer(graph.Resources, PlacedBufferInfo(graph, row), where);
        }

        graph.PendingPlacedRows.clear();
        graph.AllRowsSettled = false;
    }

    rhi::ResourceFuture<GraphicsResource> CreateTargetImage(GraphImpl& graph, int32_t row, int32_t copy, Extent2D extent)
    {
        const CompiledData& data = graph.Compiled.Data();
        const float scale = data.Frozen.Images[data.Frozen.Resources[row].DeclarationIndex].Declaration.Extent.Scale;
        const Extent2D scaled = ScaledExtent(extent, scale);
        const ImageExtent imageExtent{ .Width = scaled.Width, .Height = scaled.Height, .Depth = 1 };
        return CreateImage(graph, row, CopyName(data, row, copy), imageExtent);
    }

    void PrepareCoreState(GraphImpl& graph)
    {
        const CompiledData& data = graph.Compiled.Data();
        PrepareFramePlan(graph.Compiled, graph.Plan);
        graph.Params.Prepare(graph.Compiled);
        graph.Sync.assign(data.CopyRows.size(), ResourceSync{});
        graph.Controls.assign(data.Passes.size(), PassControl{});

        // the most a Tick writes: every barrier of a plan, one wait per row and per target, every slot of every pass
        graph.WaitScratch.reserve(static_cast<size_t>(data.RowCount));
        graph.SubmittedWaits.reserve(data.Uses.size());
        graph.NextImages.reserve(data.CopyRows.size());
        graph.Retired.reserve(data.CopyRows.size());
        graph.Destroys.reserve(data.CopyRows.size());
        graph.WriteScratch.reserve(data.Slots.size());
        graph.BufferInfoScratch.reserve(data.Slots.size());
        graph.ImageInfoScratch.reserve(data.Slots.size() + data.ArrayElements.size());
        graph.ImageBarrierScratch.reserve(data.CopyRows.size());

        if (!graph.ComputeQueue.IsValid())
        {
            return;
        }

        // async compute: per segment, at most a wait, the rows' waits, a signal and the targets' signals
        PrepareQueueSync(graph.Compiled, graph.QueueSync, graph.Plan);
        const size_t segments = static_cast<size_t>(graph.SegmentBuffers) * k_QueueLaneCount + 1u;
        graph.ComputeWaitScratch.reserve(static_cast<size_t>(data.RowCount));
        graph.SegmentSemaphores.reserve(segments * 2u + static_cast<size_t>(data.RowCount) * 2u + k_LoomMaxFrameTargets * 2u);
        graph.SegmentCommandBuffers.reserve(segments);
        graph.GraphicsBatches.reserve(segments);
        graph.ComputeBatches.reserve(segments);
    }

}
