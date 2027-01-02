#include "verity/cook/Ktx2Transcoder.hpp"
#include "ImageDataFormats.hpp"
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif
#include "transcoder/basisu_transcoder.h"
#include "zstd/zstd.h"
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
constexpr std::array<uint8_t, 12> k_Ktx2Identifier
{
    0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
};
constexpr size_t k_Ktx2HeaderBytes = 80;
constexpr size_t k_Ktx2LevelEntryBytes = 24;
constexpr uint32_t k_VkFormatR16Unorm = 70u;
constexpr uint32_t k_Ktx2SupercompressionNone = 0u;
constexpr uint32_t k_Ktx2SupercompressionZstd = 2u;

void EnsureTranscoderInitialized() noexcept;
[[nodiscard]] uint32_t ReadU32LE(std::span<const std::byte> bytes, size_t offset) noexcept;
[[nodiscard]] uint64_t ReadU64LE(std::span<const std::byte> bytes, size_t offset) noexcept;
[[nodiscard]] bool HasKtx2Magic(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] std::expected<vy::cook::TranscodedTexture, vy::cook::Ktx2TranscodeError> DecodeRawR16Ktx2(
    std::span<const std::byte> ktx2_bytes);
} // namespace

namespace vy::cook
{
std::string_view ToString(TranscodeTargetFormat format) noexcept
{
    switch (format)
    {
    case TranscodeTargetFormat::Invalid:
        return "Invalid";
    case TranscodeTargetFormat::Bc7Srgb:
        return "Bc7Srgb";
    case TranscodeTargetFormat::Bc7Unorm:
        return "Bc7Unorm";
    case TranscodeTargetFormat::Bc5Unorm:
        return "Bc5Unorm";
    case TranscodeTargetFormat::Rgba8Srgb:
        return "Rgba8Srgb";
    case TranscodeTargetFormat::Rgba8Unorm:
        return "Rgba8Unorm";
    case TranscodeTargetFormat::R16Unorm:
        return "R16Unorm";
    }

    return "Unknown";
}

std::string_view ToString(Ktx2TranscodeError error) noexcept
{
    switch (error)
    {
    case Ktx2TranscodeError::Invalid:
        return "Invalid";
    case Ktx2TranscodeError::Success:
        return "Success";
    case Ktx2TranscodeError::EmptyInput:
        return "EmptyInput";
    case Ktx2TranscodeError::InvalidKtx2Header:
        return "InvalidKtx2Header";
    case Ktx2TranscodeError::UnsupportedFormat:
        return "UnsupportedFormat";
    case Ktx2TranscodeError::TranscodeInitFailed:
        return "TranscodeInitFailed";
    case Ktx2TranscodeError::TranscodeLevelFailed:
        return "TranscodeLevelFailed";
    }

    return "Unknown";
}

std::expected<TranscodedTexture, Ktx2TranscodeError> TranscodeKtx2ToGpuBlocks(
    std::span<const std::byte> ktx2_bytes,
    TranscodeTargetFormat target_format)
{
    if (target_format == TranscodeTargetFormat::Invalid)
    {
        return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
    }

    if (ktx2_bytes.empty())
    {
        return std::unexpected(Ktx2TranscodeError::EmptyInput);
    }

    if (!HasKtx2Magic(ktx2_bytes))
    {
        return std::unexpected(Ktx2TranscodeError::InvalidKtx2Header);
    }

    const uint32_t vkFormat = ReadU32LE(ktx2_bytes, 12u);

    if (target_format == TranscodeTargetFormat::R16Unorm)
    {
        if (vkFormat != k_VkFormatR16Unorm)
        {
            return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
        }

        return DecodeRawR16Ktx2(ktx2_bytes);
    }

    if (vkFormat != 0u)
    {
        return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
    }

    EnsureTranscoderInitialized();

    basist::ktx2_transcoder transcoder;

    if (!transcoder.init(ktx2_bytes.data(), static_cast<uint32_t>(ktx2_bytes.size())))
    {
        return std::unexpected(Ktx2TranscodeError::TranscodeInitFailed);
    }

    if (!transcoder.start_transcoding())
    {
        return std::unexpected(Ktx2TranscodeError::TranscodeInitFailed);
    }

    basist::transcoder_texture_format basisFormat = basist::transcoder_texture_format::cTFRGBA32;
    ImageComponentFormats componentFormat = ImageComponentFormats::RGBA8;
    bool isSrgb = false;
    bool isBlockCompressed = false;

    switch (target_format)
    {
    case TranscodeTargetFormat::Bc7Srgb:
        basisFormat = basist::transcoder_texture_format::cTFBC7_RGBA;
        componentFormat = ImageComponentFormats::BC7;
        isSrgb = true;
        isBlockCompressed = true;
        break;
    case TranscodeTargetFormat::Bc7Unorm:
        basisFormat = basist::transcoder_texture_format::cTFBC7_RGBA;
        componentFormat = ImageComponentFormats::BC7;
        isSrgb = false;
        isBlockCompressed = true;
        break;
    case TranscodeTargetFormat::Bc5Unorm:
        basisFormat = basist::transcoder_texture_format::cTFBC5_RG;
        componentFormat = ImageComponentFormats::BC5;
        isSrgb = false;
        isBlockCompressed = true;
        break;
    case TranscodeTargetFormat::Rgba8Srgb:
        basisFormat = basist::transcoder_texture_format::cTFRGBA32;
        componentFormat = ImageComponentFormats::RGBA8;
        isSrgb = true;
        isBlockCompressed = false;
        break;
    case TranscodeTargetFormat::Rgba8Unorm:
        basisFormat = basist::transcoder_texture_format::cTFRGBA32;
        componentFormat = ImageComponentFormats::RGBA8;
        isSrgb = false;
        isBlockCompressed = false;
        break;
    default:
        return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
    }

    const uint32_t levelCount = transcoder.get_levels();

    if (levelCount == 0u || transcoder.get_width() == 0u || transcoder.get_height() == 0u)
    {
        return std::unexpected(Ktx2TranscodeError::InvalidKtx2Header);
    }

    TranscodedTexture output{};
    output.Width = static_cast<int32_t>(transcoder.get_width());
    output.Height = static_cast<int32_t>(transcoder.get_height());
    output.Format = target_format;
    output.ComponentFormat = componentFormat;
    output.DataType = ImageDataType::UNorm;
    output.IsSrgb = isSrgb;
    output.Mips.reserve(levelCount);

    const uint32_t bytesPerBlockOrPixel = basist::basis_get_bytes_per_block_or_pixel(basisFormat);

    for (uint32_t level = 0u; level < levelCount; ++level)
    {
        basist::ktx2_image_level_info levelInfo{};

        if (!transcoder.get_image_level_info(levelInfo, level, 0u, 0u))
        {
            return std::unexpected(Ktx2TranscodeError::TranscodeLevelFailed);
        }

        const uint32_t count = isBlockCompressed
                                   ? levelInfo.m_total_blocks
                                   : (levelInfo.m_orig_width * levelInfo.m_orig_height);
        const size_t byteSize = static_cast<size_t>(count) * static_cast<size_t>(bytesPerBlockOrPixel);

        TranscodedMip mip{};
        mip.Width = static_cast<int32_t>(levelInfo.m_orig_width);
        mip.Height = static_cast<int32_t>(levelInfo.m_orig_height);
        mip.RowPitchBytes = isBlockCompressed
                                ? static_cast<int32_t>(levelInfo.m_num_blocks_x * bytesPerBlockOrPixel)
                                : static_cast<int32_t>(levelInfo.m_orig_width * bytesPerBlockOrPixel);
        mip.Bytes.resize(byteSize);

        if (!transcoder.transcode_image_level(level,
                                              0u,
                                              0u,
                                              mip.Bytes.data(),
                                              count,
                                              basisFormat))
        {
            return std::unexpected(Ktx2TranscodeError::TranscodeLevelFailed);
        }

        output.Mips.push_back(std::move(mip));
    }

    return output;
}
} // namespace vy::cook

namespace
{
void EnsureTranscoderInitialized() noexcept
{
    static const bool s_initialized = []() noexcept -> bool
    {
        basist::basisu_transcoder_init();
        return true;
    }();
    (void)s_initialized;
}

uint32_t ReadU32LE(std::span<const std::byte> bytes, size_t offset) noexcept
{
    return static_cast<uint32_t>(bytes[offset]) |
           (static_cast<uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<uint32_t>(bytes[offset + 3u]) << 24u);
}

uint64_t ReadU64LE(std::span<const std::byte> bytes, size_t offset) noexcept
{
    return static_cast<uint64_t>(ReadU32LE(bytes, offset)) |
           (static_cast<uint64_t>(ReadU32LE(bytes, offset + 4u)) << 32u);
}

bool HasKtx2Magic(std::span<const std::byte> bytes) noexcept
{
    if (bytes.size() < k_Ktx2HeaderBytes)
    {
        return false;
    }

    for (size_t i = 0u; i < k_Ktx2Identifier.size(); ++i)
    {
        if (static_cast<uint8_t>(bytes[i]) != k_Ktx2Identifier[i])
        {
            return false;
        }
    }

    return true;
}

std::expected<vy::cook::TranscodedTexture, vy::cook::Ktx2TranscodeError> DecodeRawR16Ktx2(
    std::span<const std::byte> ktx2_bytes)
{
    const uint32_t pixelWidth = ReadU32LE(ktx2_bytes, 20u);
    const uint32_t pixelHeight = ReadU32LE(ktx2_bytes, 24u);
    const uint32_t levelCountRaw = ReadU32LE(ktx2_bytes, 40u);
    const uint32_t supercompression = ReadU32LE(ktx2_bytes, 44u);
    const uint32_t levelCount = std::max(1u, levelCountRaw);

    if (pixelWidth == 0u || pixelHeight == 0u)
    {
        return std::unexpected(vy::cook::Ktx2TranscodeError::InvalidKtx2Header);
    }

    if (supercompression != k_Ktx2SupercompressionNone && supercompression != k_Ktx2SupercompressionZstd)
    {
        return std::unexpected(vy::cook::Ktx2TranscodeError::UnsupportedFormat);
    }

    const size_t levelIndexEnd = k_Ktx2HeaderBytes + (static_cast<size_t>(levelCount) * k_Ktx2LevelEntryBytes);

    if (ktx2_bytes.size() < levelIndexEnd)
    {
        return std::unexpected(vy::cook::Ktx2TranscodeError::InvalidKtx2Header);
    }

    vy::cook::TranscodedTexture output{};
    output.Width = static_cast<int32_t>(pixelWidth);
    output.Height = static_cast<int32_t>(pixelHeight);
    output.Format = vy::cook::TranscodeTargetFormat::R16Unorm;
    output.ComponentFormat = ImageComponentFormats::R16;
    output.DataType = ImageDataType::UNorm;
    output.IsSrgb = false;
    output.Mips.reserve(levelCount);

    for (uint32_t level = 0u; level < levelCount; ++level)
    {
        const size_t entryOffset = k_Ktx2HeaderBytes + (static_cast<size_t>(level) * k_Ktx2LevelEntryBytes);
        const uint64_t byteOffset = ReadU64LE(ktx2_bytes, entryOffset);
        const uint64_t byteLength = ReadU64LE(ktx2_bytes, entryOffset + 8u);
        const uint64_t uncompressedLength = ReadU64LE(ktx2_bytes, entryOffset + 16u);

        if (byteOffset > ktx2_bytes.size() || byteLength > (ktx2_bytes.size() - byteOffset))
        {
            return std::unexpected(vy::cook::Ktx2TranscodeError::InvalidKtx2Header);
        }

        const uint32_t mipW = std::max(1u, pixelWidth >> level);
        const uint32_t mipH = std::max(1u, pixelHeight >> level);
        const size_t expectedBytes = static_cast<size_t>(mipW) * static_cast<size_t>(mipH) * sizeof(uint16_t);

        vy::cook::TranscodedMip mip{};
        mip.Width = static_cast<int32_t>(mipW);
        mip.Height = static_cast<int32_t>(mipH);
        mip.RowPitchBytes = static_cast<int32_t>(mipW * sizeof(uint16_t));
        mip.Bytes.resize(expectedBytes);

        if (supercompression == k_Ktx2SupercompressionNone)
        {
            if (byteLength != expectedBytes)
            {
                return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
            }

            std::memcpy(mip.Bytes.data(), ktx2_bytes.data() + byteOffset, expectedBytes);
        }
        else
        {
            if (uncompressedLength != expectedBytes)
            {
                return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
            }

            const size_t decoded = ZSTD_decompress(mip.Bytes.data(),
                                                   expectedBytes,
                                                   ktx2_bytes.data() + byteOffset,
                                                   static_cast<size_t>(byteLength));

            if (ZSTD_isError(decoded) != 0u || decoded != expectedBytes)
            {
                return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
            }
        }

        output.Mips.push_back(std::move(mip));
    }

    return output;
}
} // namespace
