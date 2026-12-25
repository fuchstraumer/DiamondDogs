#include "tick/Uploads.hpp"
#include "AddressBlocks.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "LoomFrame.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "ShaderLibraryTypes.hpp"
#include "TargetExtents.hpp"
#include "VulkanMapping.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "layout/LaidOutGraph.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace loom
{

namespace
{

    // One write for a whole BindArray slot. An element with no object to read takes the filler's view; the pass
    // waits for the filler, so it is recordable when the pass runs. The scratch was reserved for every element.
    void WriteArraySlot(GraphImpl& graph, const BindingSlot& slot, int32_t slot_index, VkDescriptorSet set);

    // The uniform buffer descriptor of one address block, for one set instance
    void WriteAddressBlock(GraphImpl& graph, int32_t slot_index, int32_t instance, VkDescriptorSet set);

}

void UpdateFrameConstants(GraphImpl& graph)
{
    LoomFrameConstants& constants = graph.FrameConstants;
    constants.Time = static_cast<float>(graph.TimeSeconds);
    constants.DeltaTime = graph.DeltaSeconds;
    constants.FrameIndex = static_cast<uint32_t>(graph.FrameIndex);
    constants.TargetCount = static_cast<uint32_t>(graph.Targets.size());

    for (size_t target = 0u; target < graph.Targets.size(); ++target)
    {
        const TargetExtents& extents = graph.Targets[target].Extents;
        LoomTargetInfo& info = constants.Targets[target];
        info.TargetExtent = { static_cast<uint32_t>(extents.Target.Width), static_cast<uint32_t>(extents.Target.Height) };
        info.AllocationExtent = { static_cast<uint32_t>(extents.Allocation.Width), static_cast<uint32_t>(extents.Allocation.Height) };
        info.RenderExtent = { static_cast<uint32_t>(extents.Render.Width), static_cast<uint32_t>(extents.Render.Height) };

        const float width = static_cast<float>(std::max(extents.Allocation.Width, 1));
        const float height = static_cast<float>(std::max(extents.Allocation.Height, 1));
        info.RenderToAllocation = { static_cast<float>(extents.Render.Width) / width,
                                    static_cast<float>(extents.Render.Height) / height };
    }
}

void FlushHostRows(GraphImpl& graph, int32_t frame_slot)
{
    for (int32_t hostRow = 0; hostRow < graph.Host.Count(); ++hostRow)
    {
        const std::span<const std::byte> bytes = graph.Host.PendingBytes(hostRow, frame_slot);

        if (bytes.empty() || graph.States[graph.Host.RowOf(hostRow)].Readiness != ResourceReadiness::Complete)
        {
            continue;
        }

        std::memcpy(HostCopyOf(graph, hostRow, frame_slot).Mapped.Get(), bytes.data(), bytes.size());
        graph.Host.MarkFlushed(hostRow, frame_slot);
    }
}

// A frame slot's sets are rewritten only where a row changed epoch since the last write. The GPU is done with the
// slot (Tick checked its timeline value), so its sets may change.
void WriteDescriptors(GraphImpl& graph, int32_t frame_slot)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.WriteScratch.clear();
    graph.BufferInfoScratch.clear();
    graph.ImageInfoScratch.clear();

    for (const int32_t passIndex : graph.Plan.Runs)
    {
        const BoundPass& bound = data.BoundPasses[passIndex];
        const PassRuntime& pass = graph.Passes[passIndex];

        if (bound.SlotCount == 0)
        {
            continue;
        }
        
        const int32_t instance = SetInstanceOf(pass, frame_slot, graph.FrameIndex);

        if (graph.InstanceGenerations[pass.FirstInstance + instance] == graph.SupplyGeneration)
        {
            continue;
        }

        graph.InstanceGenerations[pass.FirstInstance + instance] = graph.SupplyGeneration;

        for (int32_t slotOffset = 0; slotOffset < bound.SlotCount; ++slotOffset)
        {
            const BindingSlot& slot = data.Slots[bound.FirstSlot + slotOffset];
            const int32_t slotIndex = bound.FirstSlot + slotOffset;
            const size_t epochIndex = pass.FirstWrittenEpoch + static_cast<size_t>(instance) * bound.SlotCount + slotOffset;
            uint32_t& written = graph.WrittenEpochs[epochIndex];

            // LoomFrame: one buffer for the graph's life, so each set is written once
            if (slot.BuiltIn == BuiltInBinding::LoomFrame)
            {
                if (written != 0u)
                {
                    continue;
                }

                written = 1u;
                const VkWriteDescriptorSet frame
                {
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    nullptr,
                    graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group],
                    slot.Binding,
                    0u,
                    1u,
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    nullptr,
                    &graph.BufferInfoScratch.emplace_back(VkDescriptorBufferInfo
                    {
                        reinterpret_cast<VkBuffer>(graph.LoomFrameBuffer.Get().VkHandle),
                        0u,
                        VK_WHOLE_SIZE
                    }),
                    nullptr
                };

                graph.WriteScratch.push_back(frame);
                continue;
            }

            // the same for an address block: its slice never moves
            if (slot.BuiltIn == BuiltInBinding::AddressBlock)
            {
                if (written == 0u)
                {
                    written = 1u;
                    WriteAddressBlock(graph, slotIndex, instance, graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group]);
                }

                continue;
            }

            const int32_t row = slot.Resource.Value;

            // BindArray: few slots, so each write of the instance writes every element again
            if (slot.FirstElement >= 0)
            {
                WriteArraySlot(graph, slot, slotIndex, graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group]);
                continue;
            }

            if (written == graph.States[row].Epoch)
            {
                continue;
            }

            written = graph.States[row].Epoch;
            // a history ring's copy for this frame; an instance always meets the same copies (Phases)
            const GraphicsResource& object = FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, slot.Previous)).Get();

            if (slot.Form == lodestone::PlacementKind::Pointer)
            {
                WriteAddress(graph, slotIndex, instance, object.DeviceAddress);
                continue;
            }

            const VkDescriptorSet set = graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group];
            const bool writable = data.SlotReflectedAccess[slotIndex] != ResourceAccess::Read;

            VkWriteDescriptorSet write
            {
                VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                nullptr,
                set,
                slot.Binding,
                0u,
                1u,
                *ToDescriptorType(slot.Kind, writable),
                nullptr,
                nullptr,
                nullptr
            };

            // the scratch was reserved for every slot, so these pointers stay valid
            switch (slot.Kind)
            {
            case lodestone::BindingKind::Texture:
                [[fallthrough]];
            case lodestone::BindingKind::StorageTexture:
                // a view's slot reads its own view of the parent (PollRows made it for this epoch)
                write.pImageInfo = &graph.ImageInfoScratch.emplace_back(VkDescriptorImageInfo
                {
                    VK_NULL_HANDLE,
                    reinterpret_cast<VkImageView>(slot.View >= 0 ? graph.Views[slot.View].Future.Get().VkViewHandle :
                                                                   object.VkViewHandle),
                    static_cast<VkImageLayout>(data.SlotLayouts[slotIndex])
                });

                break;
            case lodestone::BindingKind::Sampler:
                write.pImageInfo = &graph.ImageInfoScratch.emplace_back(VkDescriptorImageInfo
                {
                    reinterpret_cast<VkSampler>(object.VkSamplerHandle),
                    VK_NULL_HANDLE,
                    VK_IMAGE_LAYOUT_UNDEFINED
                });

                break;
            default:
                write.pBufferInfo = &graph.BufferInfoScratch.emplace_back(VkDescriptorBufferInfo
                {
                    reinterpret_cast<VkBuffer>(object.VkHandle),
                    0u,
                    VK_WHOLE_SIZE
                });

                break;
            }

            graph.WriteScratch.push_back(write);
        }
    }

    if (!graph.WriteScratch.empty())
    {
        vkUpdateDescriptorSets(graph.VulkanDevice, static_cast<uint32_t>(graph.WriteScratch.size()),
                                graph.WriteScratch.data(), 0u, nullptr);
    }
}

namespace
{

    void WriteArraySlot(GraphImpl& graph, const BindingSlot& slot, int32_t slot_index, VkDescriptorSet set)
    {
        const CompiledData& data = graph.Compiled.Data();
        const VkImageLayout layout = static_cast<VkImageLayout>(data.SlotLayouts[slot_index]);
        const size_t firstInfo = graph.ImageInfoScratch.size();

        const auto viewOf = [&graph, &data](int32_t row)
        {
            return reinterpret_cast<VkImageView>(FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, false)).Get().VkViewHandle);
        };

        const VkImageView filler = viewOf(slot.Resource.Value);

        for (int32_t element = 0; std::cmp_less(element, slot.ArrayCount); ++element)
        {
            const int32_t row = data.ArrayElements[slot.FirstElement + element].Value;
            const ResourceReadiness readiness = graph.States[row].Readiness;
            const bool recordable = readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete;
            graph.ImageInfoScratch.push_back(VkDescriptorImageInfo{ VK_NULL_HANDLE, recordable ? viewOf(row) : filler, layout });
        }

        graph.WriteScratch.push_back(VkWriteDescriptorSet
        {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            nullptr,
            set,
            slot.Binding,
            0u,
            slot.ArrayCount,
            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            &graph.ImageInfoScratch[firstInfo],
            nullptr,
            nullptr
        });
    }

    void WriteAddressBlock(GraphImpl& graph, int32_t slot_index, int32_t instance, VkDescriptorSet set)
    {
        graph.WriteScratch.push_back(VkWriteDescriptorSet
        {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            nullptr,
            set,
            graph.Compiled.Data().Slots[slot_index].Binding,
            0u,
            1u,
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            nullptr,
            &graph.BufferInfoScratch.emplace_back(AddressBlockInfo(graph, slot_index, instance)),
            nullptr
        });
    }

}

}
