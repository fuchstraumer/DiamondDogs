#include "RealizeUtils.hpp"
#include "AliasLayout.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "GraphImpl.hpp"
#include "ImageDataFormats.hpp"
#include "LoomFormats.hpp"
#include "LoomFrame.hpp"
#include "LoomGraph.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourcePlacement.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiResult.hpp"
#include "RhiTypes.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderProgram.hpp"
#include "ShaderTypes.hpp"
#include "VulkanMapping.hpp"
#include "alias/Packing.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "containers/SmallVector.hpp"
#include "freeze/FrozenGraph.hpp"
#include "size/SizedGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <vulkan/vulkan_core.h>

using namespace foundation; // smallvector and other foundation utilities

namespace loom
{

namespace
{

    // The SRV and UAV usage bits of each shader stage that a use names.
    struct StageImageUsage
    {
        rhi::PipelineStage Stage;
        ImageUsageBits Sampled;
        ImageUsageBits Storage;
    };

    constexpr StageImageUsage k_StageImageUsages[]
    {
        { rhi::PipelineStage::VertexShader, ImageUsageBits::VertexShaderSRV, ImageUsageBits::VertexShaderUAV },
        { rhi::PipelineStage::FragmentShader, ImageUsageBits::FragmentShaderSRV, ImageUsageBits::FragmentShaderUAV },
        { rhi::PipelineStage::ComputeShader, ImageUsageBits::ComputeShaderSRV, ImageUsageBits::ComputeShaderUAV },
        { rhi::PipelineStage::TaskShader, ImageUsageBits::TaskShaderSRV, ImageUsageBits::TaskShaderUAV },
        { rhi::PipelineStage::MeshShader, ImageUsageBits::MeshShaderSRV, ImageUsageBits::MeshShaderUAV },
    };

    // The uniform and storage usage bits of each shader stage that a use names
    struct StageBufferUsage
    {
        rhi::PipelineStage Stage;
        BufferUsageBits Uniform;
        BufferUsageBits Storage;
    };

    constexpr StageBufferUsage k_StageBufferUsages[]
    {
        { rhi::PipelineStage::VertexShader, BufferUsageBits::VertexShaderUBO, BufferUsageBits::VertexShaderUAV },
        { rhi::PipelineStage::FragmentShader, BufferUsageBits::FragmentShaderUBO, BufferUsageBits::FragmentShaderUAV },
        { rhi::PipelineStage::ComputeShader, BufferUsageBits::ComputeShaderUBO, BufferUsageBits::ComputeShaderUAV },
        { rhi::PipelineStage::TaskShader, BufferUsageBits::TaskShaderUBO, BufferUsageBits::TaskShaderUAV },
        { rhi::PipelineStage::MeshShader, BufferUsageBits::MeshShaderUBO, BufferUsageBits::MeshShaderUAV },
    };

    bool HasAccess(const PassUse& use, rhi::Access access);
    bool IsDepthFormat(lodestone::TextureFormat format);
    ImageUsageBits TargetUsageOf(const PassUse& use, bool stencil);
    ImageUsageBits ImageUsageOf(const CompiledData& data, int32_t row, CpuAccess cpu);
    ImageType ImageTypeOf(lodestone::TextureDimension dimension);
    ImageViewType ViewTypeOf(const SizedResource& sized, int32_t layers);
    int32_t MipCountOf(const MipSource& mips, const ImageExtent& extent);
    rhi::PipelineStage PipelineStagesOf(lodestone::ShaderStageKind kinds);
    BufferUsageBits UsageOf(const CompiledData& data, int32_t row, CpuAccess cpu);
    int32_t GroupCountOf(const CompiledData& data, int32_t pass);

}

bool HasDescriptor(const BindingSlot& slot)
{
    return slot.Form == lodestone::PlacementKind::Bound;
}

bool SlotIsSupported(const BindingSlot& slot)
{
    switch (slot.Kind)
    {
    case lodestone::BindingKind::Texture:
        // BindArray: a sampled texture array of fixed size
        return slot.ArrayCount == 1u || (slot.ArrayCount > 1u && slot.FirstElement >= 0);
    case lodestone::BindingKind::UniformBuffer:
        [[fallthrough]];
    case lodestone::BindingKind::StorageBuffer:
        [[fallthrough]];
    case lodestone::BindingKind::StorageTexture:
        [[fallthrough]];
    case lodestone::BindingKind::Sampler:
        return slot.ArrayCount == 1u;
    default:
        break;
    }

    return false;
}

ImageCreateInfo ImageInfoOf(const GraphImpl& graph, int32_t row, std::string_view name, const ImageExtent& extent)
{
    const CompiledData& data = graph.Compiled.Data();
    const FrozenResource& frozen = data.Frozen.Resources[row];
    const ImageDeclaration& declaration = data.Frozen.Images[frozen.DeclarationIndex].Declaration;
    const SizedResource& sized = data.Sized.Resources[row];
    const bool volume = sized.Dimension == lodestone::TextureDimension::Texture3D;
    const int32_t layers = std::max(sized.Layers, 1);
    const int32_t mips = MipCountOf(declaration.Mips, extent);

    ImageCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = ImageUsageOf(data, row, declaration.Cpu);

    // LoomDebugModes::Poison clears the image with vkCmdClearColorImage
    if (graph.Debug.Poison)
    {
        info.Usage |= ImageUsageBits::TransferDestination;
    }

    info.Type = ImageTypeOf(sized.Dimension);
    // CheckSupported refused a format with no ImageFormat
    info.Format = *ToImageFormat(declaration.Format);
    info.Width = static_cast<uint32_t>(std::max(extent.Width, 1));
    info.Height = static_cast<uint32_t>(std::max(extent.Height, 1));
    info.Depth = volume ? static_cast<uint32_t>(std::max(extent.Depth, 1)) : 1u;
    info.MipLevels = static_cast<uint32_t>(mips);
    info.ArrayLayers = static_cast<uint32_t>(layers);
    info.Name = name;

    // a depth target's view sees its depth (and stencil) aspect
    ImageAspectFlags aspect = ImageAspectFlags::Color;

    if (IsDepthFormat(declaration.Format))
    {
        const bool stencil = declaration.Format == lodestone::TextureFormat::Depth24PlusStencil8;
        aspect = stencil ? ImageAspectFlags::DepthStencil : ImageAspectFlags::Depth;
    }

    ImageViewCreateInfo view{};
    view.ViewType = ViewTypeOf(sized, layers);
    view.Range = ImageRange{ aspect, 0u, static_cast<uint32_t>(mips), 0u, static_cast<uint32_t>(layers) };
    info.ViewInfo = view;
    return info;
}

rhi::ResourceFuture<GraphicsResource> CreateImage(GraphImpl& graph, int32_t row, std::string_view name,
                                                  const ImageExtent& extent)
{
    return graph.Resources.CreateImage(ImageInfoOf(graph, row, name, extent));
}

std::string CopyName(const CompiledData& data, int32_t row, int32_t copy)
{
    const std::string_view key = data.Frozen.Resources[row].Key.Name;

    if (copy == row)
    {
        return std::string{ key };
    }

    return std::format("{}#{}", key, copy - data.ExtraCopyBase[row] + 1);
}

RealizeError CheckResource(const CompiledData& data, int32_t row)
{
    const FrozenResource& frozen = data.Frozen.Resources[row];

    if (frozen.Kind != ResourceKind::Image)
    {
        return RealizeError::Invalid;
    }

    // an imported image brings its own view, so an imported cube is fine
    if (frozen.Origin != ResourceOrigin::Declared)
    {
        return RealizeError::Invalid;
    }

    if (data.Sized.Resources[row].Cube)
    {
        return RealizeError::ResourceKindNotYet;
    }

    const ImageDeclaration& declaration = data.Frozen.Images[frozen.DeclarationIndex].Declaration;

    if (!ToImageFormat(declaration.Format).has_value())
    {
        return RealizeError::ResourceKindNotYet;
    }

    return RealizeError::Invalid;
}

int32_t PhasesOf(const CompiledData& data, const BoundPass& bound)
{
    int32_t phases = 1;

    for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
    {
        const ResourceIndex resource = data.Slots[slotIndex].Resource;

        if (resource.IsValid())
        {
            phases = std::lcm(phases, data.CopyCounts[resource.Value]);
        }
    }

    return phases;
}

RealizeError CreatePipeline(GraphImpl& graph, int32_t pipeline_index, const CompiledPipeline& compiled,
                            PipelineRuntime& pipeline)
{
    const CompiledData& data = graph.Compiled.Data();
    const BoundPass& bound = data.BoundPasses[compiled.LayoutPass];
    const int32_t groups = GroupCountOf(data, compiled.LayoutPass);
    PipelineJob& job = graph.PipelineJobs.emplace_back();

    for (int32_t group = 0; group < groups; ++group)
    {
        SmallVector<VkDescriptorSetLayoutBinding, 16> bindings;

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            const BindingSlot& slot = data.Slots[slotIndex];

            if (std::cmp_not_equal(slot.Group, group) || !HasDescriptor(slot))
            {
                continue;
            }

            // CheckSupported let only kinds with a descriptor type through
            const VkDescriptorType type = *ToDescriptorType(slot.Kind, data.SlotReflectedAccess[slotIndex] != ResourceAccess::Read);
            bindings.push_back(VkDescriptorSetLayoutBinding{ slot.Binding, type, slot.ArrayCount, ToVkShaderStages(slot.Stages), nullptr });
            job.LayoutBindings.push_back(rhi::DescriptorBindingDescription{ static_cast<uint32_t>(group),
                                                                            slot.Binding,
                                                                            static_cast<uint32_t>(type),
                                                                            slot.ArrayCount,
                                                                            ToVkShaderStages(slot.Stages),
                                                                            0u });
        }

        const VkDescriptorSetLayoutCreateInfo layoutInfo
        {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            nullptr,
            0,
            static_cast<uint32_t>(bindings.size()),
            bindings.data()
        };

        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;

        if (vkCreateDescriptorSetLayout(graph.VulkanDevice, &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        {
            return RealizeError::DescriptorLayoutFailed;
        }

        pipeline.SetLayouts.push_back(setLayout);
    }

    pipeline.GroupCount = groups;
    SmallVector<VkDescriptorSetLayout, 8> layouts(pipeline.SetLayouts.begin(), pipeline.SetLayouts.end());

    if (compiled.ReadsDescriptorTable)
    {
        pipeline.TableSet = data.DescriptorTableSet;

        // a pipeline layout has no holes
        while (std::cmp_less(pipeline.SetLayouts.size(), pipeline.TableSet))
        {
            const VkDescriptorSetLayoutCreateInfo emptyInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 0u, nullptr };
            VkDescriptorSetLayout empty = VK_NULL_HANDLE;

            if (vkCreateDescriptorSetLayout(graph.VulkanDevice, &emptyInfo, nullptr, &empty) != VK_SUCCESS)
            {
                return RealizeError::DescriptorLayoutFailed;
            }

            pipeline.SetLayouts.push_back(empty);
            layouts.push_back(empty);
        }

        // the context owns this one, so it is not in SetLayouts, which the graph destroys
        layouts.push_back(graph.DescriptorTableLayout);
    }

    // Slang puts every stage's push constant block at offset 0, so one range covers the pipeline
    const VkPushConstantRange pushRange{ ToVkShaderStages(compiled.PushConstantStages), 0u, compiled.PushConstantBytes };
    const bool hasPush = compiled.PushConstantBytes > 0u;

    const VkPipelineLayoutCreateInfo pipelineLayoutInfo
    {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        nullptr,
        0,
        static_cast<uint32_t>(layouts.size()),
        layouts.data(),
        hasPush ? 1u : 0u,
        hasPush ? &pushRange : nullptr
    };

    if (vkCreatePipelineLayout(graph.VulkanDevice, &pipelineLayoutInfo, nullptr, &pipeline.Layout) != VK_SUCCESS)
    {
        return RealizeError::PipelineLayoutFailed;
    }

    pipeline.LayoutHandle.Set(pipeline.Layout);
    pipeline.PushStages = ToRhiShaderStages(compiled.PushConstantStages);
    pipeline.PushBytes = compiled.PushConstantBytes;

    // the shader objects come later, on the compile thread: the job keeps what their create call needs
    job.Pipeline = pipeline_index;
    job.LayoutHandles.resize(layouts.size());

    for (size_t index = 0u; index < layouts.size(); ++index)
    {
        job.LayoutHandles[index].Set(layouts[index]);
    }

    job.PushConstant = rhi::PushConstantRange{ pipeline.PushStages, 0u, compiled.PushConstantBytes };
    job.HasPush = hasPush;
    return RealizeError::Invalid;
}

bool MakeShaderObjects(const rhi::Device& device, rhi::ShaderBinaryCache* cache, const CompiledPipeline& compiled,
                       PipelineJob& job, PipelineRuntime& pipeline)
{
    const std::span<rhi::PushConstantRange> pushSpan{ &job.PushConstant, job.HasPush ? 1u : 0u };

    // 4 should be WAYYYY more than enough for 99.9% of shaders, except raytracing payloads
    // where it's whatever, we spill to the heap to handle those stupid things
    foundation::SmallVector<rhi::ShaderBinaryOptions, 4> options;
    options.reserve(compiled.Stages.size());

    for (const CompiledStage& stage : compiled.Stages)
    {
        std::span<rhi::DescriptorSetLayoutHandle> layoutSpan{ job.LayoutHandles };
        const std::span<const uint32_t> spirvWords = SpirvWords(stage);
        options.emplace_back(spirvWords,
                             ToRhiShaderStages(stage.Stage),
                             stage.EntryPoint,
                             pushSpan,
                             layoutSpan);
        options.back().LayoutBindings = job.LayoutBindings;
    }

    const rhi::Result result = rhi::ShaderProgram::CreateFromBinary(device.Handle(), options, cache, pipeline.Program);

    if (result.IsFailure())
    {
        job.FailureCode = result.GetNativeResult();
        job.FailureText = result.GetMessage();
        return false;
    }

    return true;
}

BufferCreateInfo RowBufferInfo(const GraphImpl& graph, int32_t row)
{
    const CompiledData& data = graph.Compiled.Data();
    const FrozenResource& frozen = data.Frozen.Resources[row];
    const BufferDeclaration& declaration = data.Frozen.Buffers[frozen.DeclarationIndex];

    BufferCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = UsageOf(data, row, declaration.Cpu);
    info.Size = static_cast<size_t>(data.Sized.Resources[row].ByteSize);
    info.Name = frozen.Key.Name;

    // LoomDebugModes::Poison fills the buffer with vkCmdFillBuffer
    if (graph.Debug.Poison)
    {
        info.Usage |= BufferUsageBits::TransferDestination;
    }

    return info;
}

BufferCreateInfo PlacedBufferInfo(const GraphImpl& graph, int32_t row)
{
    BufferCreateInfo info = RowBufferInfo(graph, row);

    if (graph.Aliases.Poison)
    {
        info.Usage |= BufferUsageBits::TransferDestination;
    }

    return info;
}

void PlanAliasing(GraphImpl& graph, bool poison)
{
    const CompiledData& data = graph.Compiled.Data();
    std::vector<MemoryNeed> needs;
    needs.reserve(data.AliasCandidates.size());

    for (const AliasCandidate& candidate : data.AliasCandidates)
    {
        rhi::placement::MemoryRequirements requirements{};

        if (candidate.Class == AliasClass::Image)
        {
            const ImageCreateInfo info = ImageInfoOf(graph, candidate.Row, data.Frozen.Resources[candidate.Row].Key.Name,
                                                     data.Sized.Resources[candidate.Row].Extent);
            requirements = rhi::placement::GetImageMemoryRequirements(graph.Resources, info);
        }
        else
        {
            BufferCreateInfo info = RowBufferInfo(graph, candidate.Row);

            if (poison)
            {
                info.Usage |= BufferUsageBits::TransferDestination;
            }

            requirements = rhi::placement::GetBufferMemoryRequirements(graph.Resources, info);
        }

        needs.push_back(MemoryNeed
        {
            .Size = requirements.Size,
            .Alignment = requirements.Alignment,
            .MemoryTypeBits = requirements.MemoryTypeBits
        });
    }

    graph.Aliases = PackAliases(data.AliasCandidates, needs, data.RowCount);
    graph.Aliases.Poison = poison && !graph.Aliases.Heaps.empty();
    graph.Heaps.reserve(graph.Aliases.Heaps.size());

    for (const AliasHeap& heap : graph.Aliases.Heaps)
    {
        const rhi::placement::MemoryHeapCreateInfo info
        {
            .Size = heap.Size,
            .MemoryTypeBits = heap.MemoryTypeBits,
            .Name = heap.Class == AliasClass::Image ? "Loom.AliasHeap.Images" : "Loom.AliasHeap.Buffers",
        };

        graph.Heaps.push_back(rhi::placement::CreateMemoryHeap(graph.Resources, info));
    }
}

void CreateHostCopies(GraphImpl& graph)
{
    const size_t slotCount = graph.FrameSlots.size();
    graph.HostCopies.reserve(static_cast<size_t>(graph.Host.Count()) * slotCount);

    for (int32_t hostRow = 0; hostRow < graph.Host.Count(); ++hostRow)
    {
        const int32_t row = graph.Host.RowOf(hostRow);
        BufferCreateInfo info = RowBufferInfo(graph, row);
        info.Domain = ResourceDomain::CPUToGPU;
        info.Flags = ResourceCreationFlags::PersistentlyMapped;
        info.Size = graph.Host.ByteSizeOf(hostRow);

        for (size_t slot = 0u; slot < slotCount; ++slot)
        {
            const std::string name = std::format("{} slot {}", graph.Compiled.Data().Frozen.Resources[row].Key.Name, slot);
            info.Name = name;
            graph.HostCopies.push_back(HostCopy{ .Future = graph.Resources.CreateBuffer(info, {}), .Mapped = {} });
        }
    }
}

void CreateHistoryCopies(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();
    const int32_t rowCount = data.RowCount;
    graph.ExtraCopies.clear();
    graph.ExtraCopies.reserve(data.CopyRows.size() - static_cast<size_t>(rowCount));

    for (int32_t copy = rowCount; copy < static_cast<int32_t>(data.CopyRows.size()); ++copy)
    {
        const int32_t row = data.CopyRows[copy];
        const FrozenResource& frozen = data.Frozen.Resources[row];
        const std::string name = CopyName(data, row, copy);

        // an OfTarget copy waits for its target's first extent, like the row's first copy; an unused row has none
        if (IsTargetSized(data, row) || data.UnusedRows[row] != 0u)
        {
            graph.ExtraCopies.emplace_back();
            continue;
        }

        if (frozen.Kind == ResourceKind::Image)
        {
            graph.ExtraCopies.push_back(CreateImage(graph, row, name, data.Sized.Resources[row].Extent));
            continue;
        }

        BufferCreateInfo info = RowBufferInfo(graph, row);
        info.Name = name;
        graph.ExtraCopies.push_back(graph.Resources.CreateBuffer(info, {}));
    }
}

void CreateLoomFrameBuffer(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();

    // LoomFrame: one uniform buffer, written by vkCmdUpdateBuffer at the start of each frame
    const auto loomFrame = [](const BindingSlot& slot)
    {
        return slot.BuiltIn == BuiltInBinding::LoomFrame;
    };

    graph.HasLoomFrame = std::ranges::any_of(data.Slots, loomFrame);

    if (!graph.HasLoomFrame)
    {
        return;
    }

    BufferUsageBits usage = BufferUsageBits::TransferDestination;

    for (const BindingSlot& slot : data.Slots)
    {
        if (!loomFrame(slot))
        {
            continue;
        }

        const rhi::PipelineStage stages = PipelineStagesOf(slot.Stages);

        for (const StageBufferUsage& stage : k_StageBufferUsages)
        {
            if ((stages & stage.Stage) != rhi::PipelineStage::None)
            {
                usage |= stage.Uniform;
            }
        }
    }

    BufferCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = usage;
    info.Size = sizeof(LoomFrameConstants);
    info.Name = "LoomFrame";
    graph.LoomFrameBuffer = graph.Resources.CreateBuffer(info, {});
}

namespace
{

    bool HasAccess(const PassUse& use, rhi::Access access)
    {
        return (use.Scope.Accesses & access) != rhi::Access::None;
    }

    bool IsDepthFormat(lodestone::TextureFormat format)
    {
        return format == lodestone::TextureFormat::Depth16Unorm || format == lodestone::TextureFormat::Depth24Plus ||
               format == lodestone::TextureFormat::Depth24PlusStencil8 || format == lodestone::TextureFormat::Depth32Float;
    }

    // The attachment and transfer usages of one use (step 7): targets, and a Record pass's copies
    ImageUsageBits TargetUsageOf(const PassUse& use, bool stencil)
    {
        ImageUsageBits usage = ImageUsageBits::Invalid;

        if (HasAccess(use, rhi::Access::ColorAttachmentRead))
        {
            usage |= ImageUsageBits::RenderTargetRead;
        }

        if (HasAccess(use, rhi::Access::ColorAttachmentWrite))
        {
            usage |= ImageUsageBits::RenderTargetWrite;
        }

        if (HasAccess(use, rhi::Access::DepthStencilAttachmentRead))
        {
            usage |= stencil ? ImageUsageBits::DepthStencilRead : ImageUsageBits::DepthRead;
        }

        if (HasAccess(use, rhi::Access::DepthStencilAttachmentWrite))
        {
            usage |= stencil ? ImageUsageBits::DepthStencilWrite : ImageUsageBits::DepthWrite;
        }

        if (HasAccess(use, rhi::Access::TransferRead))
        {
            usage |= ImageUsageBits::TransferSource;
        }

        if (HasAccess(use, rhi::Access::TransferWrite))
        {
            usage |= ImageUsageBits::TransferDestination;
        }

        return usage;
    }

    // Every GPU use of an image row, and the transfer that its CpuAccess needs.
    ImageUsageBits ImageUsageOf(const CompiledData& data, int32_t row, CpuAccess cpu)
    {
        constexpr rhi::Access k_Storage = rhi::Access::ShaderStorageRead | rhi::Access::ShaderStorageWrite;
        ImageUsageBits usage = ImageUsageBits::Invalid;
        const ImageDeclaration& declaration = data.Frozen.Images[data.Frozen.Resources[row].DeclarationIndex].Declaration;
        const bool stencil = declaration.Format == lodestone::TextureFormat::Depth24PlusStencil8;

        for (const PassUse& use : data.Uses)
        {
            if (use.Resource != row)
            {
                continue;
            }

            usage |= TargetUsageOf(use, stencil);
            const bool sampled = (use.Scope.Accesses & rhi::Access::ShaderSampledRead) != rhi::Access::None;
            const bool storage = (use.Scope.Accesses & k_Storage) != rhi::Access::None;

            for (const StageImageUsage& stage : k_StageImageUsages)
            {
                if ((use.Scope.Stages & stage.Stage) == rhi::PipelineStage::None)
                {
                    continue;
                }

                if (sampled)
                {
                    usage |= stage.Sampled;
                }

                if (storage)
                {
                    usage |= stage.Storage;
                }
            }
        }

        if (cpu == CpuAccess::Readback)
        {
            usage |= ImageUsageBits::TransferSource;
        }

        if (cpu == CpuAccess::Upload)
        {
            usage |= ImageUsageBits::TransferDestination;
        }

        // OnNoHistory::Clear clears the copy with vkCmdClearColorImage
        if (declaration.NoHistoryAction == OnNoHistory::Clear)
        {
            usage |= ImageUsageBits::TransferDestination;
        }

        return usage;
    }

    ImageType ImageTypeOf(lodestone::TextureDimension dimension)
    {
        switch (dimension)
        {
        case lodestone::TextureDimension::Texture1D:
            return ImageType::Type1D;
        case lodestone::TextureDimension::Texture3D:
            return ImageType::Type3D;
        default:
            break;
        }

        return ImageType::Type2D;
    }

    // The view must match how the shaders bind the image: as an array, or not. Cube images are refused before this.
    ImageViewType ViewTypeOf(const SizedResource& sized, int32_t layers)
    {
        const bool arrayed = sized.Arrayed || layers > 1;

        switch (sized.Dimension)
        {
        case lodestone::TextureDimension::Texture1D:
            return arrayed ? ImageViewType::Type1DArray : ImageViewType::Type1D;
        case lodestone::TextureDimension::Texture3D:
            return ImageViewType::Type3D;
        default:
            break;
        }

        return arrayed ? ImageViewType::Type2DArray : ImageViewType::Type2D;
    }

    int32_t MipCountOf(const MipSource& mips, const ImageExtent& extent)
    {
        if (mips.Kind != MipSource::Kind::Generated || mips.Count > 0)
        {
            return std::max(mips.Count, 1);
        }

        // Full: down to 1x1
        int32_t largest = std::max({ extent.Width, extent.Height, extent.Depth, 1 });
        int32_t count = 1;

        while (largest > 1)
        {
            largest /= 2;
            ++count;
        }

        return count;
    }

    // A slot's reflected shader stages as pipeline stages
    rhi::PipelineStage PipelineStagesOf(lodestone::ShaderStageKind kinds)
    {
        constexpr std::pair<lodestone::ShaderStageKind, rhi::PipelineStage> k_Table[]
        {
            { lodestone::ShaderStageKind::Vertex, rhi::PipelineStage::VertexShader },
            { lodestone::ShaderStageKind::Fragment, rhi::PipelineStage::FragmentShader },
            { lodestone::ShaderStageKind::Compute, rhi::PipelineStage::ComputeShader },
            { lodestone::ShaderStageKind::Task, rhi::PipelineStage::TaskShader },
            // Slang's name for the task stage
            { lodestone::ShaderStageKind::Amplification, rhi::PipelineStage::TaskShader },
            { lodestone::ShaderStageKind::Mesh, rhi::PipelineStage::MeshShader },
        };

        const uint32_t bits = static_cast<uint32_t>(kinds);
        rhi::PipelineStage result = rhi::PipelineStage::None;

        for (const auto& [kind, stage] : k_Table)
        {
            if ((bits & static_cast<uint32_t>(kind)) != 0u)
            {
                result |= stage;
            }
        }

        return result;
    }

    // Every GPU use of a buffer row, in RhiResources' usage bits, and the CPU copy that its CpuAccess needs.
    BufferUsageBits UsageOf(const CompiledData& data, int32_t row, CpuAccess cpu)
    {
        BufferUsageBits usage = BufferUsageBits::Invalid;

        for (const PassUse& use : data.Uses)
        {
            if (use.Resource != row)
            {
                continue;
            }

            constexpr rhi::Access k_Storage = rhi::Access::ShaderStorageRead | rhi::Access::ShaderStorageWrite;
            const bool uniform = (use.Scope.Accesses & rhi::Access::UniformRead) != rhi::Access::None;
            const bool storage = (use.Scope.Accesses & k_Storage) != rhi::Access::None;
            const bool indirect = (use.Scope.Accesses & rhi::Access::IndirectCommandRead) != rhi::Access::None;

            for (const StageBufferUsage& stage : k_StageBufferUsages)
            {
                if ((use.Scope.Stages & stage.Stage) == rhi::PipelineStage::None)
                {
                    continue;
                }

                if (uniform)
                {
                    usage |= stage.Uniform;
                }

                if (storage)
                {
                    usage |= stage.Storage;
                }
            }

            // one Vulkan usage serves both indirect forms
            if (indirect)
            {
                usage |= BufferUsageBits::DispatchIndirect | BufferUsageBits::DrawIndirect;
            }

            if ((use.Scope.Accesses & rhi::Access::IndexRead) != rhi::Access::None)
            {
                usage |= BufferUsageBits::IndexInput;
            }

            if ((use.Scope.Accesses & rhi::Access::ConditionalRenderingRead) != rhi::Access::None)
            {
                usage |= BufferUsageBits::ConditionalRendering;
            }

            if ((use.Scope.Accesses & rhi::Access::VertexAttributeRead) != rhi::Access::None)
            {
                usage |= BufferUsageBits::VertexInput;
            }

            if ((use.Scope.Accesses & rhi::Access::TransferRead) != rhi::Access::None)
            {
                usage |= BufferUsageBits::TransferSource;
            }

            if ((use.Scope.Accesses & rhi::Access::TransferWrite) != rhi::Access::None)
            {
                usage |= BufferUsageBits::TransferDestination;
            }
        }

        if (cpu == CpuAccess::Readback)
        {
            usage |= BufferUsageBits::TransferSource;
        }

        if (cpu == CpuAccess::Upload)
        {
            usage |= BufferUsageBits::TransferDestination;
        }

        // OnNoHistory::Clear fills the copy with vkCmdFillBuffer
        const BufferDeclaration& declaration = data.Frozen.Buffers[data.Frozen.Resources[row].DeclarationIndex];

        if (declaration.NoHistoryAction == OnNoHistory::Clear)
        {
            usage |= BufferUsageBits::TransferDestination;
        }

        return usage;
    }

    int32_t GroupCountOf(const CompiledData& data, int32_t pass)
    {
        const BoundPass& bound = data.BoundPasses[pass];
        int32_t groups = 0;

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            if (HasDescriptor(data.Slots[slotIndex]))
            {
                groups = std::max(groups, static_cast<int32_t>(data.Slots[slotIndex].Group) + 1);
            }
        }

        return groups;
    }

}

}
