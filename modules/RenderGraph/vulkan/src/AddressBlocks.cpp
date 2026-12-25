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
#include "runtime/AddressSlices.hpp"
#include <vulkan/vulkan_core.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace loom
{

namespace
{

    constexpr std::string_view k_AddressBlocksName{ "Loom.AddressBlocks" };

    uint32_t UniformOffsetAlignment(const GraphImpl& graph);

    std::byte* MappedBlocks(const GraphImpl& graph);

}

void CreateAddressBlocks(GraphImpl& graph, int32_t frame_slots)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.AddressedRows.assign(static_cast<size_t>(data.RowCount), uint8_t{ 0u });

    for (const BindingSlot& slot : data.Slots)
    {
        if (slot.Form == lodestone::PlacementKind::Pointer)
        {
            graph.AddressedRows[slot.Resource.Value] = 1u;
        }
    }

    std::vector<int32_t> phases;
    phases.reserve(graph.Passes.size());

    for (const PassRuntime& pass : graph.Passes)
    {
        phases.push_back(pass.Phases);
    }

    graph.AddressSlices = PackAddressSlices(data, phases, frame_slots, UniformOffsetAlignment(graph));

    if (graph.AddressSlices.ByteSize == 0u)
    {
        return;
    }

    BufferCreateInfo info{};
    info.Domain = ResourceDomain::CPUToGPU;
    info.Flags = ResourceCreationFlags::PersistentlyMapped;
    info.Usage = BufferUsageBits::AllShaderUBO;
    info.Size = graph.AddressSlices.ByteSize;
    info.Name = k_AddressBlocksName;
    graph.AddressBlocks.Future = graph.Resources.CreateBuffer(info, {});
}

ResourceReadiness PollAddressBlocks(GraphImpl& graph)
{
    if (graph.AddressSlices.ByteSize == 0u || graph.AddressBlocksReadiness == ResourceReadiness::Complete ||
        graph.AddressBlocksReadiness == ResourceReadiness::Failed)
    {
        return graph.AddressSlices.ByteSize == 0u ? ResourceReadiness::Complete : graph.AddressBlocksReadiness;
    }

    HostCopy& blocks = graph.AddressBlocks;
    const rhi::FutureState made = blocks.Future.State();

    if (made == rhi::FutureState::Complete && blocks.Mapped.State() == rhi::FutureState::Invalid)
    {
        blocks.Mapped = graph.Resources.MapBuffer(blocks.Future.Get(), graph.AddressSlices.ByteSize, 0u);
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
        std::memset(MappedBlocks(graph), 0, graph.AddressSlices.ByteSize);
        graph.AddressBlocksReadiness = ResourceReadiness::Complete;
    }

    return graph.AddressBlocksReadiness;
}

VkDescriptorBufferInfo AddressBlockInfo(const GraphImpl& graph, int32_t slot_index, int32_t instance)
{
    return VkDescriptorBufferInfo
    {
        reinterpret_cast<VkBuffer>(graph.AddressBlocks.Future.Get().VkHandle),
        graph.AddressSlices.OffsetOf(slot_index, instance),
        graph.Compiled.Data().Slots[slot_index].BlockBytes
    };
}

void WriteAddress(GraphImpl& graph, int32_t slot_index, int32_t instance, uint64_t address)
{
    // a slice can serve passes that a frame in flight already runs: they read this field only when it has this address
    std::memcpy(MappedBlocks(graph) + graph.AddressSlices.OffsetOf(slot_index, instance), &address, sizeof(address));
}

namespace
{

    uint32_t UniformOffsetAlignment(const GraphImpl& graph)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(graph.Device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties);
        return static_cast<uint32_t>(properties.limits.minUniformBufferOffsetAlignment);
    }

    std::byte* MappedBlocks(const GraphImpl& graph)
    {
        return static_cast<std::byte*>(graph.AddressBlocks.Mapped.Get());
    }

}

}
