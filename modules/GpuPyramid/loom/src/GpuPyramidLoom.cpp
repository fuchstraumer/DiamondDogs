#include "GpuPyramidLoom.hpp"
#include "CommandBuffer.hpp"
#include "GpuPyramid.hpp"
#include "ImageDataFormatsVulkan.hpp"
#include "PassBuilders.hpp"
#include "RecordContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <array>
#include <format>
#include <span>

namespace pyramid
{
    namespace
    {
        // Any of these lets the image have a sampled view, which the generator reads every level through
        constexpr ImageUsageBits k_SampledUsages = ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderSRV |
                                                   ImageUsageBits::FragmentShaderSRV | ImageUsageBits::VertexShaderSRV;
    }

    LoomMipChain::LoomMipChain(const MipGenerator& _generator, loom::ResourceKey<loom::Image> _image) noexcept :
        generator{ _generator },
        image{ _image }
    {
    }

    LoomMipChain::~LoomMipChain() = default;

    void LoomMipChain::Record(loom::RecordContext& context)
    {
        const MipTarget* target = targetFor(context);

        if (target == nullptr)
        {
            return;
        }

        rhi::CommandBuffer& commandBuffer = context.CommandBuffer();

        // Loom made mip 0 visible to storage reads, from its ReadWrite Storage use. The generator reads through a
        // sampled view, so this barrier extends that dependency to sampled reads
        const rhi::GlobalBarrier toSampled{ rhi::PipelineStage::ComputeShader, rhi::Access::None, MipGenerator::k_ReadStages,
                                            MipGenerator::k_ReadAccess };
        commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &toSampled, 1u }, {}, {} });

        const std::array<const MipTarget*, 1u> recorded{ target };
        generator.Record(commandBuffer, recorded);
    }

    std::string_view LoomMipChain::Error() const noexcept
    {
        return error;
    }

    uint32_t LoomMipChain::TargetCount() const noexcept
    {
        return static_cast<uint32_t>(targets.size());
    }

    loom::ResourceKey<loom::Image> LoomMipChain::Image() const noexcept
    {
        return image;
    }

    const MipTarget* LoomMipChain::targetFor(loom::RecordContext& context)
    {
        const GraphicsResource object = context.ImageOf(image);

        if (!object)
        {
            error = "the pass did not declare the chain's image, or Loom has no object for it";
            return nullptr;
        }

        const auto sameObject = [&object](const CachedTarget& cached)
        {
            return cached.Object == object.VkHandle;
        };

        const auto found = std::ranges::find_if(targets, sameObject);

        if (found != targets.end())
        {
            error.clear();
            return found->Target.get();
        }

        const ResourceDescription description = context.ImageInfoOf(image);

        if (description.MipLevels < 2)
        {
            error = std::format("the image has {} mip level(s); a chain needs 2 or more", description.MipLevels);
            return nullptr;
        }

        if ((description.ImageUsage & k_SampledUsages) == ImageUsageBits::Invalid)
        {
            error = "the image has no sampled usage: add a sampled read of it to a pass in the graph";
            return nullptr;
        }

        const MipTargetCreateInfo createInfo
        {
            .Image = reinterpret_cast<VkImage>(object.VkHandle),
            .Format = ToVkFormat(description.Format),
            .Width = static_cast<uint32_t>(description.Width),
            .Height = static_cast<uint32_t>(description.Height),
            .MipLevels = static_cast<uint32_t>(description.MipLevels),
            .ArrayLayers = static_cast<uint32_t>(std::max(description.ArrayLayers, 1)),
        };

        std::expected<std::unique_ptr<MipTarget>, std::string> created = generator.CreateTarget(createInfo);

        if (!created.has_value())
        {
            error = std::move(created.error());
            return nullptr;
        }

        targets.push_back(CachedTarget{ .Object = object.VkHandle, .Target = std::move(*created) });
        error.clear();
        return targets.back().Target.get();
    }

    void DeclareMipChain(loom::RecordBuilder& pass, LoomMipChain& chain)
    {
        pass.Uses(chain.Image(), loom::ResourceAccess::ReadWrite, loom::ImageUse::Storage);
        pass.Record(Delegate<void(loom::RecordContext&)>::Create<LoomMipChain, &LoomMipChain::Record>(&chain));
    }

    void AddMipChain(loom::SequenceBuilder& sequence, loom::PassKey pass, loom::RunPolicy run_policy, LoomMipChain& chain)
    {
        const auto declare = [&chain](loom::RecordBuilder& builder)
        {
            DeclareMipChain(builder, chain);
        };

        sequence.AddRecord(pass, run_policy, loom::QueueAffinity::Graphics, declare);
    }
}
