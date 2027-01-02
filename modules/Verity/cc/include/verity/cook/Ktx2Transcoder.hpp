#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_KTX2_TRANSCODER_HPP
#define DIAMOND_DOGS_VERITY_COOK_KTX2_TRANSCODER_HPP
#include "ImageDataFormats.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

namespace vy::cook
{
/** @brief GPU-ready target format produced by TranscodeKtx2ToGpuBlocks. */
enum class TranscodeTargetFormat : uint8_t
{
    Invalid = 0,
    Bc7Srgb = 1,
    Bc7Unorm = 2,
    Bc5Unorm = 3,
    Rgba8Srgb = 4,
    Rgba8Unorm = 5,
    R16Unorm = 6,
};

/** @brief Returns a stable text name for a TranscodeTargetFormat value. */
[[nodiscard]] std::string_view ToString(TranscodeTargetFormat format) noexcept;

/** @brief Error returned when decoding or transcoding a KTX2 payload fails. */
enum class Ktx2TranscodeError : uint8_t
{
    Invalid = 0,
    Success = 1,
    EmptyInput = 2,
    InvalidKtx2Header = 3,
    UnsupportedFormat = 4,
    TranscodeInitFailed = 5,
    TranscodeLevelFailed = 6,
};

/** @brief Returns a stable text name for a Ktx2TranscodeError value. */
[[nodiscard]] std::string_view ToString(Ktx2TranscodeError error) noexcept;

/** @brief One transcoded mip level ready for GPU upload. */
struct TranscodedMip
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
    int32_t RowPitchBytes{ 0 };
    std::vector<std::byte> Bytes;
};

/** @brief Complete mip chain transcoded from a KTX2 Basis UASTC/ETC1S or raw R16_UNORM buffer. */
struct TranscodedTexture
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
    TranscodeTargetFormat Format{ TranscodeTargetFormat::Invalid };
    ImageComponentFormats ComponentFormat{ ImageComponentFormats::Invalid };
    ImageDataType DataType{ ImageDataType::Invalid };
    bool IsSrgb{ false };
    std::vector<TranscodedMip> Mips;
};

/** @brief Transcodes a KTX2 payload into GPU-ready block-compressed or uncompressed mip levels. */
[[nodiscard]] std::expected<TranscodedTexture, Ktx2TranscodeError> TranscodeKtx2ToGpuBlocks(
    std::span<const std::byte> ktx2_bytes,
    TranscodeTargetFormat target_format);

/** @brief Decodes a raw or Zstd-compressed R16_UNORM KTX2 whose mip levels store high bytes then low bytes. */
[[nodiscard]] std::expected<TranscodedTexture, Ktx2TranscodeError> DecodeR16BytePlanesKtx2(
    std::span<const std::byte> ktx2_bytes);
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_KTX2_TRANSCODER_HPP
