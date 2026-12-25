#include "AddressBlocks.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include <vulkan/vulkan_core.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace loom
{

namespace
{

    constexpr std::string_view k_AddressBlocksName{ "Loom.AddressBlocks" };

    uint32_t UniformOffsetAlignment(const GraphImpl& graph);

    // The slices of one pass's blocks, and where each address of the pass goes in them. Returns the end of the slices.
    uint32_t LayOutPass(GraphImpl& graph, int32_t pass_index, int32_t frame_slots, uint32_t alignment, uint32_t begin);

    std::byte* MappedBlocks(const GraphImpl& graph);

}

void CreateAddressBlocks(GraphImpl& graph, int32_t frame_slots)
{
    const CompiledData& data = graph.Compiled.Data();
    const uint32_t alignment = UniformOffsetAlignment(graph);
    graph.AddressSlices.assign(data.Slots.size(), AddressSlice{});
    graph.AddressedRows.assign(static_cast<size_t>(data.RowCount), uint8_t{ 0u });
    uint32_t end = 0u;

    for (int32_t passIndex = 0; passIndex < graph.Compiled.PassCount(); ++passIndex)
    {
        end = LayOutPass(graph, passIndex, frame_slots, alignment, end);
    }

    graph.AddressBlockBytes = end;

    if (end == 0u)
    {
        return;
    }

    BufferCreateInfo info{};
    info.Domain = ResourceDomain::CPUToGPU;
    info.Flags = ResourceCreationFlags::PersistentlyMapped;
    info.Usage = BufferUsageBits::AllShaderUBO;
    info.Size = end;
    info.Name = k_AddressBlocksName;
    graph.AddressBlocks.Future = graph.Resources.CreateBuffer(info, {});
}

ResourceReadiness PollAddressBlocks(GraphImpl& graph)
{
    if (graph.AddressBlockBytes == 0u || graph.AddressBlocksReadiness == ResourceReadiness::Complete ||
        graph.AddressBlocksReadiness == ResourceReadiness::Failed)
    {
        return graph.AddressBlockBytes == 0u ? ResourceReadiness::Complete : graph.AddressBlocksReadiness;
    }

    HostCopy& blocks = graph.AddressBlocks;
    const rhi::FutureState made = blocks.Future.State();

    if (made == rhi::FutureState::Complete && blocks.Mapped.State() == rhi::FutureState::Invalid)
    {
        blocks.Mapped = graph.Resources.MapBuffer(blocks.Future.Get(), graph.AddressBlockBytes, 0u);
    }

    if (made == rhi::FutureState::Failed || blocks.Mapped.State() == rhi::FutureState::Failed)
    {
        const Diagnostic diag
        {
            .Code = DiagnosticCode::LM702,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM702),
            .Resource = KeyRef{ k_AddressBlocksName, detail::HashArxSv(k_AddressBlocksName) },
        };

        graph.Sink.Report(diag);
        graph.AddressBlocksReadiness = ResourceReadiness::Failed;
        return graph.AddressBlocksReadiness;
    }

    if (blocks.Mapped.State() == rhi::FutureState::Complete)
    {
        // an address that no pass reads stays 0
        std::memset(MappedBlocks(graph), 0, graph.AddressBlockBytes);
        graph.AddressBlocksReadiness = ResourceReadiness::Complete;
    }

    return graph.AddressBlocksReadiness;
}

VkDescriptorBufferInfo AddressBlockInfo(const GraphImpl& graph, int32_t slot_index, int32_t instance)
{
    const AddressSlice& slice = graph.AddressSlices[slot_index];

    return VkDescriptorBufferInfo
    {
        reinterpret_cast<VkBuffer>(graph.AddressBlocks.Future.Get().VkHandle),
        slice.Offset + static_cast<VkDeviceSize>(instance) * slice.Stride,
        graph.Compiled.Data().Slots[slot_index].BlockBytes
    };
}

void WriteAddress(GraphImpl& graph, int32_t slot_index, int32_t instance, uint64_t address)
{
    const AddressSlice& slice = graph.AddressSlices[slot_index];
    const size_t offset = slice.Offset + static_cast<size_t>(instance) * slice.Stride;
    std::memcpy(MappedBlocks(graph) + offset, &address, sizeof(address));
}

namespace
{

    uint32_t UniformOffsetAlignment(const GraphImpl& graph)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(graph.Device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties);
        return static_cast<uint32_t>(properties.limits.minUniformBufferOffsetAlignment);
    }

    uint32_t LayOutPass(GraphImpl& graph, int32_t pass_index, int32_t frame_slots, uint32_t alignment, uint32_t begin)
    {
        const CompiledData& data = graph.Compiled.Data();
        const BoundPass& bound = data.BoundPasses[pass_index];
        const uint32_t instances = static_cast<uint32_t>(frame_slots * graph.Passes[pass_index].Phases);
        const int32_t slotEnd = bound.FirstSlot + bound.SlotCount;
        uint32_t end = begin;

        for (int32_t blockSlot = bound.FirstSlot; blockSlot < slotEnd; ++blockSlot)
        {
            const BindingSlot& block = data.Slots[blockSlot];

            if (block.BuiltIn != BuiltInBinding::AddressBlock)
            {
                continue;
            }

            // Vulkan promises that the alignment is a power of two
            const uint32_t stride = (block.BlockBytes + alignment - 1u) & ~(alignment - 1u);
            graph.AddressSlices[blockSlot] = AddressSlice{ .Offset = end, .Stride = stride };

            for (int32_t slotIndex = bound.FirstSlot; slotIndex < slotEnd; ++slotIndex)
            {
                const BindingSlot& slot = data.Slots[slotIndex];
                const bool inBlock = slot.Form == lodestone::PlacementKind::Pointer && slot.Group == block.Group &&
                                     slot.Binding == block.Binding;

                if (inBlock)
                {
                    graph.AddressSlices[slotIndex] = AddressSlice{ .Offset = end + slot.ValueOffset, .Stride = stride };
                    graph.AddressedRows[slot.Resource.Value] = 1u;
                }
            }

            end += stride * instances;
        }

        return end;
    }

    std::byte* MappedBlocks(const GraphImpl& graph)
    {
        return static_cast<std::byte*>(graph.AddressBlocks.Mapped.Get());
    }

}

}
