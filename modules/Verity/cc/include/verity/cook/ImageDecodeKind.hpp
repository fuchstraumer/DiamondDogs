#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_IMAGE_DECODE_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_IMAGE_DECODE_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>

namespace vy::cook
{
/** @brief Parameters controlling in-process PNG/JPEG decode to DDTX Image/Rgba8. */
struct ImageDecodeParams
{
    asset::NormalYConvention NormalY{ asset::NormalYConvention::OpenGlPositiveY };
    asset::TextureChannelLayout ChannelLayout{ asset::TextureChannelLayout::Rgba };
    int32_t MaxResolution{ 4096 };
};

/** @brief Decodes a PNG or JPEG Source artifact into a validated DDTX Image/Rgba8 artifact. */
struct ImageDecodeKind
{
    static constexpr std::string_view Name{ "vy.ImageDecodeRgba" };
    static constexpr uint32_t Version{ 1 };
    using Params = ImageDecodeParams;
    static constexpr std::array Slots
    {
        cc::Slot{ .Name="Source", .Use=cc::SlotUse::Required, .Accepts=cc::ArtifactKind::CpuBytes, .Payload="Source" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ .Name="Image", .Produces=cc::ArtifactKind::CpuBytes, .Payload=k_RawRgbaPayload },
    };

    /** @brief Decodes Source PNG/JPEG bytes, applies NormalY/resolution transforms, and writes DDTX bytes. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::ImageDecodeParams>
{
    using T = vy::cook::ImageDecodeParams;

    static constexpr std::string_view Name = "vy.cook.ImageDecodeParams";
    static constexpr std::tuple Fields
    {
        Field<T, asset::NormalYConvention>{ .Name="NormalY", .Pointer=&T::NormalY },
        Field<T, asset::TextureChannelLayout>{ .Name="ChannelLayout", .Pointer=&T::ChannelLayout },
        Field<T, int32_t>{ .Name="MaxResolution",
                           .Pointer=&T::MaxResolution,
                           .Metadata=FieldMetadata{ .Range = FieldRange{ .Min=16.0, .Max=4096.0 } } },
    };
};
} // namespace foundation::reflect

#endif // !DIAMOND_DOGS_VERITY_COOK_IMAGE_DECODE_KIND_HPP
