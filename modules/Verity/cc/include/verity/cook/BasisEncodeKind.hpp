#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_BASIS_ENCODE_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_BASIS_ENCODE_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/cook/BasisChannelPack.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

namespace vy::cook
{
inline constexpr std::string_view k_RawRgbaPayload{ "Image/Rgba8" };
inline constexpr std::string_view k_Ktx2Payload{ "Texture/Ktx2" };
inline constexpr uint32_t k_BasisEncoderLibVersionPin = 250001u; // basisu 2.50 (BASISU_LIB_VERSION=250) + stb_image (STBI_VERSION=1)

/** @brief Header extracted from a DDTX raw RGBA8 image buffer. */
struct RawRgbaImageHeader
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
};

/** @brief Encodes an RGBA8 image into a DDTX buffer accepted by VerityBasisEncoder. */
[[nodiscard]] std::vector<std::byte> MakeRawRgbaImageBytes(int32_t width,
                                                           int32_t height,
                                                           std::span<const uint8_t> rgba);

/** @brief Validates and parses the DDTX header and exact byte count of bytes. */
[[nodiscard]] bool ReadRawRgbaImageHeader(std::span<const std::byte> bytes,
                                          RawRgbaImageHeader& out_header) noexcept;

/** @brief Selects color space and channel layout for Basis Universal UASTC encoding. */
enum class BasisLayerMode : uint8_t
{
    Invalid = 0,
    ColorSrgb,
    LinearData,
    NormalBc5,
};

/** @brief Identifies the input file format passed to VerityBasisEncoder. */
enum class BasisInputFormat : uint8_t
{
    Invalid = 0,
    Ddtx = 1,
    Png = 2,
    Jpeg = 3,
};

/** @brief Parameters controlling child-process decode, channel packing, resize, and Basis Universal KTX2 encoding. */
struct BasisEncodeParams
{
    BasisLayerMode Mode{ BasisLayerMode::LinearData };
    BasisInputFormat InputFormat{ BasisInputFormat::Ddtx };
    BasisInputFormat InputFormatB{ BasisInputFormat::Invalid };
    BasisInputFormat InputFormatC{ BasisInputFormat::Invalid };
    BasisInputFormat InputFormatD{ BasisInputFormat::Invalid };
    uint8_t PackLevel{ 1 };
    int32_t MaxResolution{ 4096 };
    bool WrapMips{ true };
    ChannelPick PackR{ ChannelPickInput::A, ChannelPickLane::R, false, 1.0f };
    ChannelPick PackG{ ChannelPickInput::A, ChannelPickLane::G, false, 1.0f };
    ChannelPick PackB{ ChannelPickInput::A, ChannelPickLane::B, false, 1.0f };
    ChannelPick PackA{ ChannelPickInput::A, ChannelPickLane::A, false, 1.0f };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::ChannelPickInput>
{
    using T = vy::cook::ChannelPickInput;

    static constexpr std::string_view Name = "vy.cook.ChannelPickInput";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "A", T::A },
        EnumCase<T>{ "B", T::B },
        EnumCase<T>{ "C", T::C },
        EnumCase<T>{ "D", T::D },
        EnumCase<T>{ "Constant", T::Constant },
    };
};

template<>
struct Describe<vy::cook::ChannelPickLane>
{
    using T = vy::cook::ChannelPickLane;

    static constexpr std::string_view Name = "vy.cook.ChannelPickLane";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "R", T::R },
        EnumCase<T>{ "G", T::G },
        EnumCase<T>{ "B", T::B },
        EnumCase<T>{ "A", T::A },
    };
};

template<>
struct Describe<vy::cook::ChannelPick>
{
    using T = vy::cook::ChannelPick;

    static constexpr std::string_view Name = "vy.cook.ChannelPick";
    static constexpr std::tuple Fields
    {
        Field<T, vy::cook::ChannelPickInput>{ "Input", &T::Input },
        Field<T, vy::cook::ChannelPickLane>{ "Channel", &T::Channel },
        Field<T, bool>{ "Invert", &T::Invert },
        Field<T, float>{ "Constant",
                         &T::Constant,
                         FieldMetadata{ .Range = FieldRange{ 0.0, 1.0 } } },
    };
};

template<>
struct Describe<vy::cook::BasisLayerMode>
{
    using T = vy::cook::BasisLayerMode;

    static constexpr std::string_view Name = "vy.cook.BasisLayerMode";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "ColorSrgb", T::ColorSrgb },
        EnumCase<T>{ "LinearData", T::LinearData },
        EnumCase<T>{ "NormalBc5", T::NormalBc5 },
    };
};

template<>
struct Describe<vy::cook::BasisInputFormat>
{
    using T = vy::cook::BasisInputFormat;

    static constexpr std::string_view Name = "vy.cook.BasisInputFormat";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "Ddtx", T::Ddtx },
        EnumCase<T>{ "Png", T::Png },
        EnumCase<T>{ "Jpeg", T::Jpeg },
    };
};

template<>
struct Describe<vy::cook::BasisEncodeParams>
{
    using T = vy::cook::BasisEncodeParams;

    static constexpr std::string_view Name = "vy.cook.BasisEncodeParams";
    static constexpr std::tuple Fields
    {
        Field<T, vy::cook::BasisLayerMode>{ "Mode", &T::Mode },
        Field<T, vy::cook::BasisInputFormat>{ "InputFormat", &T::InputFormat },
        Field<T, vy::cook::BasisInputFormat>{ "InputFormatB", &T::InputFormatB },
        Field<T, vy::cook::BasisInputFormat>{ "InputFormatC", &T::InputFormatC },
        Field<T, vy::cook::BasisInputFormat>{ "InputFormatD", &T::InputFormatD },
        Field<T, uint8_t>{ "PackLevel",
                           &T::PackLevel,
                           FieldMetadata{ .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, int32_t>{ "MaxResolution",
                           &T::MaxResolution,
                           FieldMetadata{ .Range = FieldRange{ 16.0, 4096.0 } } },
        Field<T, bool>{ "WrapMips", &T::WrapMips },
        Field<T, vy::cook::ChannelPick>{ "PackR", &T::PackR },
        Field<T, vy::cook::ChannelPick>{ "PackG", &T::PackG },
        Field<T, vy::cook::ChannelPick>{ "PackB", &T::PackB },
        Field<T, vy::cook::ChannelPick>{ "PackA", &T::PackA },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Invokes VerityBasisEncoder as a child process to decode, pack, and encode DDTX/PNG/JPEG into KTX2 UASTC. */
struct BasisEncodeKind
{
    static constexpr std::string_view Name{ "vy.BasisTextureEncode" };
    static constexpr uint32_t Version{ (k_BasisEncoderLibVersionPin * 100u) + 4u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<BasisEncodeParams>() };
    static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
    static constexpr cc::ChildProcessRules ChildProcess
    {
        .TimeoutSeconds = 120,
        .MaxCrashes = 3,
        .CrashWindowSeconds = 600,
    };
    using Params = BasisEncodeParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Encoder", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "SourceB", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "SourceC", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "SourceD", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Ktx2", cc::ArtifactKind::CpuBytes, k_Ktx2Payload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for the child encoder process. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Executes VerityBasisEncoder via cc::RunTool and emits the encoded KTX2 artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_BASIS_ENCODE_KIND_HPP
