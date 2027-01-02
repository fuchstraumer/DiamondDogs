#include "Device.hpp"
#include "FutureTable.hpp"
#include "ImageDataFormats.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextImpl.hpp"
#include "ResourceDescriptorTable.hpp"
#include "ResourceFuture.hpp"
#include "ResourceMessageTypesInternal.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// The textures that the table shows when a handle names nothing. The context makes them with its own public calls, before
// the table opens, so they get no slots of their own.

namespace
{
    using Texel = std::array<uint8_t, 4>;

    // the author's checkerboard of 2019 (modules/old/EmbeddedTextures.hpp): these two colors, in squares of 32 texels
    constexpr Texel k_Magenta{ 255u, 12u, 231u, 255u };
    constexpr Texel k_Black{ 0u, 0u, 0u, 255u };
    constexpr Texel k_CheckerAverage{ 128u, 6u, 116u, 255u };
    constexpr Texel k_Grey{ 128u, 128u, 128u, 255u };
    constexpr int32_t k_CheckerExtent = 256;
    constexpr int32_t k_CheckerSquare = 32;
    constexpr int32_t k_CheckerMips = 9;
    constexpr int32_t k_CubeFaces = 6;

    /** @brief Returns the texels of one mip level, `layers` times. A level whose squares are smaller than a texel has the
     *  average color. */
    [[nodiscard]] std::vector<Texel> CheckerTexels(int32_t mip_level, int32_t layers);
    [[nodiscard]] ImageCreateInfo FillerImageInfo(ImageViewType view_type, int32_t extent, int32_t mips, int32_t layers, std::string_view name);
    /** @brief Each of these returns nullopt when the context could not make the object, and waits for its upload. */
    [[nodiscard]] std::optional<GraphicsResource> MakeChecker(ResourceContext& context, ImageViewType view_type, int32_t layers, std::string_view name);
    [[nodiscard]] std::optional<GraphicsResource> MakeGrey(ResourceContext& context);
    [[nodiscard]] std::optional<GraphicsResource> MakeCheckerView(ResourceContext& context, const GraphicsResource& image, ImageViewType view_type, int32_t layers);
    [[nodiscard]] std::optional<GraphicsResource> Finish(const ResourceContext& context, const rhi::ResourceFuture<GraphicsResource>& future);
}

ResourceContextError ResourceContextImpl::OpenDescriptorTable(ResourceContext& context)
{
    if (!descriptorTableEnabled)
    {
        return ResourceContextError::Success;
    }

    const std::optional<GraphicsResource> cube = MakeChecker(context, ImageViewType::Cube, k_CubeFaces, "descriptor_table_missing");
    const std::optional<GraphicsResource> volume = MakeChecker(context, ImageViewType::Type3D, 1, "descriptor_table_missing_3d");
    const std::optional<GraphicsResource> grey = MakeGrey(context);
    rhi::ResourceFuture<GraphicsResource> samplerFuture = context.CreateSampler(SamplerCreateInfo{ .Name = "descriptor_table_sampler" });
    const std::optional<GraphicsResource> sampler = Finish(context, samplerFuture);

    if (!cube.has_value() || !volume.has_value() || !grey.has_value() || !sampler.has_value())
    {
        return ResourceContextError::DescriptorTableFailed;
    }

    const std::optional<GraphicsResource> flat = MakeCheckerView(context, *cube, ImageViewType::Type2D, 1);
    const std::optional<GraphicsResource> array = MakeCheckerView(context, *cube, ImageViewType::Type2DArray, k_CubeFaces);

    if (!flat.has_value() || !array.has_value())
    {
        return ResourceContextError::DescriptorTableFailed;
    }

    OpenDescriptorTableMessage message{};
    message.MissingFlat = flat->VkViewHandle;
    message.MissingArray = array->VkViewHandle;
    message.MissingCube = cube->VkViewHandle;
    message.MissingVolume = volume->VkViewHandle;
    message.Pending = grey->VkViewHandle;
    message.Sampler = sampler->VkSamplerHandle;

    const rhi::OperationFuture opened = futures.AllocateOperation();
    message.Future = rhi::FutureTable::SlotOf(opened);

    if (rhi::FutureTable::IsFullTableSlot(message.Future))
    {
        return ResourceContextError::DescriptorTableFailed;
    }

    PushMessage(message);
    const bool isOpen = context.Wait(opened, rhi::k_WaitForever) == rhi::FutureState::Complete;
    return isOpen ? ResourceContextError::Success : ResourceContextError::DescriptorTableFailed;
}

namespace rhi::bindless
{
    bool IsSupported(const Device& device) noexcept
    {
        const auto isEnabled = [&device](std::string_view feature)
        {
            return device.IsFeatureEnabled(feature);
        };

        return std::ranges::all_of(k_RequiredFeatures, isEnabled);
    }

    DescriptorTable GetDescriptorTable(const ResourceContext& context) noexcept
    {
        return context.impl->BindlessTable();
    }
}

namespace
{
    std::vector<Texel> CheckerTexels(int32_t mip_level, int32_t layers)
    {
        const int32_t extent = k_CheckerExtent >> mip_level;
        const int32_t square = k_CheckerSquare >> mip_level;
        std::vector<Texel> texels;
        texels.reserve(static_cast<size_t>(extent) * extent * layers);

        for (int32_t texel = 0; texel < extent * extent * layers; ++texel)
        {
            if (square == 0)
            {
                texels.push_back(k_CheckerAverage);
                continue;
            }

            const int32_t column = (texel % extent) / square;
            const int32_t row = ((texel / extent) % extent) / square;
            texels.push_back(((column + row) % 2) == 0 ? k_Magenta : k_Black);
        }

        return texels;
    }

    ImageCreateInfo FillerImageInfo(ImageViewType view_type, int32_t extent, int32_t mips, int32_t layers, std::string_view name)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = view_type == ImageViewType::Type3D ? ImageType::Type3D : ImageType::Type2D;
        info.Format = CommonFormats::RGBA8_SRGB;
        info.Usage = ImageUsageBits::SampledImage;
        info.Width = static_cast<uint32_t>(extent);
        info.Height = static_cast<uint32_t>(extent);
        info.Depth = 1u;
        info.MipLevels = static_cast<uint32_t>(mips);
        info.ArrayLayers = static_cast<uint32_t>(layers);
        info.Name = name;

        ImageViewCreateInfo view{};
        view.ViewType = view_type;
        view.Range = ImageRange{ ImageAspectFlags::Color, 0u, info.MipLevels, 0u, info.ArrayLayers };
        info.ViewInfo = view;
        return info;
    }

    std::optional<GraphicsResource> MakeChecker(ResourceContext& context, ImageViewType view_type, int32_t layers, std::string_view name)
    {
        std::array<std::vector<Texel>, k_CheckerMips> texels;
        std::array<RhiImageResourceData, k_CheckerMips> pieces{};

        for (int32_t mip = 0; mip < k_CheckerMips; ++mip)
        {
            texels[mip] = CheckerTexels(mip, layers);
            pieces[mip] = RhiImageResourceData
            {
                .Data = std::as_bytes(std::span{ texels[mip] }),
                .Width = k_CheckerExtent >> mip,
                .Height = k_CheckerExtent >> mip,
                .ArrayLayer = 0,
                .NumLayers = layers,
                .MipLevel = mip,
                .NumMips = 1,
            };
        }

        const ImageCreateInfo info = FillerImageInfo(view_type, k_CheckerExtent, k_CheckerMips, layers, name);
        return Finish(context, context.CreateImage(info, pieces, ImageUsageBits::SampledImage));
    }

    std::optional<GraphicsResource> MakeGrey(ResourceContext& context)
    {
        const RhiImageResourceData piece{ .Data = std::as_bytes(std::span{ k_Grey }), .Width = 1, .Height = 1, .NumMips = 1 };
        const ImageCreateInfo info = FillerImageInfo(ImageViewType::Type2D, 1, 1, 1, "descriptor_table_pending");
        return Finish(context, context.CreateImage(info, std::span{ &piece, 1u }, ImageUsageBits::SampledImage));
    }

    std::optional<GraphicsResource> MakeCheckerView(ResourceContext& context, const GraphicsResource& image, ImageViewType view_type, int32_t layers)
    {
        ImageViewCreateInfo info{};
        info.ViewType = view_type;
        info.Range = ImageRange{ ImageAspectFlags::Color, 0u, static_cast<uint32_t>(k_CheckerMips), 0u, static_cast<uint32_t>(layers) };
        return Finish(context, context.CreateImageView(image, info));
    }

    std::optional<GraphicsResource> Finish(const ResourceContext& context, const rhi::ResourceFuture<GraphicsResource>& future)
    {
        if (context.Wait(future, rhi::k_WaitForever) != rhi::FutureState::Complete)
        {
            return std::nullopt;
        }

        return future.Get();
    }
}
