#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_KTX2_VALIDATE_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_KTX2_VALIDATE_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>

namespace vy::cook
{
/** @brief Parameters controlling KTX2 header validation for pre-packed textures. */
struct Ktx2ValidateParams
{
    asset::TextureSourceFormat SourceFormat{ asset::TextureSourceFormat::Ktx2Uastc };
    asset::TextureColorSpace ColorSpace{ asset::TextureColorSpace::Srgb };
    asset::TextureChannelLayout ChannelLayout{ asset::TextureChannelLayout::Rgba };
    asset::TextureAddressMode AddressMode{ asset::TextureAddressMode::Wrap };
    asset::NormalYConvention NormalY{ asset::NormalYConvention::OpenGlPositiveY };
    int32_t MaxResolution{ 4096 };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::Ktx2ValidateParams>
{
    using T = vy::cook::Ktx2ValidateParams;

    static constexpr std::string_view Name = "vy.cook.Ktx2ValidateParams";
    static constexpr std::tuple Fields
    {
        Field<T, asset::TextureSourceFormat>{ "SourceFormat", &T::SourceFormat },
        Field<T, asset::TextureColorSpace>{ "ColorSpace", &T::ColorSpace },
        Field<T, asset::TextureChannelLayout>{ "ChannelLayout", &T::ChannelLayout },
        Field<T, asset::TextureAddressMode>{ "AddressMode", &T::AddressMode },
        Field<T, asset::NormalYConvention>{ "NormalY", &T::NormalY },
        Field<T, int32_t>{ "MaxResolution",
                           &T::MaxResolution,
                           FieldMetadata{ .Range = FieldRange{ 16.0, 4096.0 } } },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Validates a pre-packed KTX2 Source artifact header against asset.Texture2D constraints. */
struct Ktx2ValidateKind
{
    static constexpr std::string_view Name{ "vy.Ktx2Validate" };
    static constexpr uint32_t Version{ 2 };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<Ktx2ValidateParams>() };
    using Params = Ktx2ValidateParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Ktx2", cc::ArtifactKind::CpuBytes, k_Ktx2Payload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for validating and forwarding a KTX2 payload. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Validates the KTX2 header, format, NormalY policy, and MaxResolution, then forwards the bytes. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_KTX2_VALIDATE_KIND_HPP
