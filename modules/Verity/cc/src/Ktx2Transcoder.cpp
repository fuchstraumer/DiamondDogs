#include "verity/cook/Ktx2Transcoder.hpp"
#include "ImageDataFormats.hpp"
#include "content/BinaryIo.hpp"
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif
#include "transcoder/basisu_transcoder.h"
#include "zstd/zstd.h"
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

static_assert(ZSTD_VERSION_NUMBER == 10507, // NOLINT(readability-math-missing-parentheses)
              "Update Ktx2ValidateKind::Version when upgrading bundled zstd");
#include <algorithm>
#include <array>
#include <bit>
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
constexpr uint32_t k_MaxR16Edge = 16384u;
constexpr uint32_t k_Ktx2SupercompressionNone = 0u;
constexpr uint32_t k_Ktx2SupercompressionZstd = 2u;

struct TranscodeFormatSpec
{
    basist::transcoder_texture_format BasisFormat{ basist::transcoder_texture_format::cTFRGBA32 };
    ImageComponentFormats ComponentFormat{ ImageComponentFormats::RGBA8 };
    bool IsSrgb{ false };
    bool IsBlockCompressed{ false };
};

struct R16Ktx2Header
{
    uint32_t Width{ 0u };
    uint32_t Height{ 0u };
    uint32_t LevelCount{ 0u };
    uint32_t Supercompression{ 0u };
};

[[nodiscard]] bool ResolveTranscodeFormat(vy::cook::TranscodeTargetFormat target_format,
                                          TranscodeFormatSpec& out_spec) noexcept;
void EnsureTranscoderInitialized() noexcept;
[[nodiscard]] bool HasKtx2Magic(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] vy::cook::Ktx2TranscodeError ParseRawR16Header(const foundation::content::BinaryReader& reader,
                                                             R16Ktx2Header& out_header) noexcept;
[[nodiscard]] std::expected<vy::cook::TranscodedTexture, vy::cook::Ktx2TranscodeError> DecodeRawR16Ktx2(
    std::span<const std::byte> ktx2_bytes,
    bool byte_planes);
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

    uint32_t vkFormat = 0u;
    const foundation::content::BinaryReader reader{ ktx2_bytes };

    if (!reader.ReadU32At(12u, vkFormat))
    {
        return std::unexpected(Ktx2TranscodeError::InvalidKtx2Header);
    }

    if (target_format == TranscodeTargetFormat::R16Unorm)
    {
        if (vkFormat != k_VkFormatR16Unorm)
        {
            return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
        }

        return DecodeRawR16Ktx2(ktx2_bytes, false);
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

    TranscodeFormatSpec spec{};

    if (!ResolveTranscodeFormat(target_format, spec))
    {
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
    output.ComponentFormat = spec.ComponentFormat;
    output.DataType = ImageDataType::UNorm;
    output.IsSrgb = spec.IsSrgb;
    output.Mips.reserve(levelCount);

    const uint32_t bytesPerBlockOrPixel = basist::basis_get_bytes_per_block_or_pixel(spec.BasisFormat);

    for (uint32_t level = 0u; level < levelCount; ++level)
    {
        basist::ktx2_image_level_info levelInfo{};

        if (!transcoder.get_image_level_info(levelInfo, level, 0u, 0u))
        {
            return std::unexpected(Ktx2TranscodeError::TranscodeLevelFailed);
        }

        const uint32_t count = spec.IsBlockCompressed
                                   ? levelInfo.m_total_blocks
                                   : (levelInfo.m_orig_width * levelInfo.m_orig_height);
        const size_t byteSize = static_cast<size_t>(count) * static_cast<size_t>(bytesPerBlockOrPixel);

        TranscodedMip mip{};
        mip.Width = static_cast<int32_t>(levelInfo.m_orig_width);
        mip.Height = static_cast<int32_t>(levelInfo.m_orig_height);
        mip.RowPitchBytes = spec.IsBlockCompressed
                                ? static_cast<int32_t>(levelInfo.m_num_blocks_x * bytesPerBlockOrPixel)
                                : static_cast<int32_t>(levelInfo.m_orig_width * bytesPerBlockOrPixel);
        mip.Bytes.resize(byteSize);

        if (!transcoder.transcode_image_level(level,
                                              0u,
                                              0u,
                                              mip.Bytes.data(),
                                              count,
                                              spec.BasisFormat))
        {
            return std::unexpected(Ktx2TranscodeError::TranscodeLevelFailed);
        }

        output.Mips.push_back(std::move(mip));
    }

    return output;
}

std::expected<TranscodedTexture, Ktx2TranscodeError> DecodeR16BytePlanesKtx2(
    std::span<const std::byte> ktx2_bytes)
{
    if (ktx2_bytes.empty())
    {
        return std::unexpected(Ktx2TranscodeError::EmptyInput);
    }

    if (!HasKtx2Magic(ktx2_bytes))
    {
        return std::unexpected(Ktx2TranscodeError::InvalidKtx2Header);
    }

    uint32_t vkFormat = 0u;
    const foundation::content::BinaryReader reader{ ktx2_bytes };

    if (!reader.ReadU32At(12u, vkFormat))
    {
        return std::unexpected(Ktx2TranscodeError::InvalidKtx2Header);
    }

    if (vkFormat != k_VkFormatR16Unorm)
    {
        return std::unexpected(Ktx2TranscodeError::UnsupportedFormat);
    }

    return DecodeRawR16Ktx2(ktx2_bytes, true);
}
} // namespace vy::cook

namespace
{
bool ResolveTranscodeFormat(vy::cook::TranscodeTargetFormat target_format,
                            TranscodeFormatSpec& out_spec) noexcept
{
    switch (target_format)
    {
    case vy::cook::TranscodeTargetFormat::Bc7Srgb:
        out_spec = TranscodeFormatSpec{ basist::transcoder_texture_format::cTFBC7_RGBA, ImageComponentFormats::BC7, true, true };
        return true;
    case vy::cook::TranscodeTargetFormat::Bc7Unorm:
        out_spec = TranscodeFormatSpec{ basist::transcoder_texture_format::cTFBC7_RGBA, ImageComponentFormats::BC7, false, true };
        return true;
    case vy::cook::TranscodeTargetFormat::Bc5Unorm:
        out_spec = TranscodeFormatSpec{ basist::transcoder_texture_format::cTFBC5_RG, ImageComponentFormats::BC5, false, true };
        return true;
    case vy::cook::TranscodeTargetFormat::Rgba8Srgb:
        out_spec = TranscodeFormatSpec{ basist::transcoder_texture_format::cTFRGBA32, ImageComponentFormats::RGBA8, true, false };
        return true;
    case vy::cook::TranscodeTargetFormat::Rgba8Unorm:
        out_spec = TranscodeFormatSpec{ basist::transcoder_texture_format::cTFRGBA32, ImageComponentFormats::RGBA8, false, false };
        return true;
    default:
        return false;
    }
}

void EnsureTranscoderInitialized() noexcept
{
    static const bool initialized = []() noexcept -> bool
    {
        basist::basisu_transcoder_init();
        return true;
    }();
    (void)initialized;
}

bool HasKtx2Magic(std::span<const std::byte> bytes) noexcept
{
    if (bytes.size() < k_Ktx2HeaderBytes)
    {
        return false;
    }

    foundation::content::BinaryReader reader{ bytes };
    return reader.MatchMagicBytes(k_Ktx2Identifier);
}

vy::cook::Ktx2TranscodeError ParseRawR16Header(const foundation::content::BinaryReader& reader,
                                               R16Ktx2Header& out_header) noexcept
{
    uint32_t levelCountRaw = 0u;

    if (!reader.ReadU32At(20u, out_header.Width) ||
        !reader.ReadU32At(24u, out_header.Height) ||
        !reader.ReadU32At(40u, levelCountRaw) ||
        !reader.ReadU32At(44u, out_header.Supercompression))
    {
        return vy::cook::Ktx2TranscodeError::InvalidKtx2Header;
    }

    out_header.LevelCount = std::max(1u, levelCountRaw);
    const int maxMipLevels = std::bit_width(std::max(out_header.Width, out_header.Height));

    if (out_header.Width == 0u ||
        out_header.Height == 0u ||
        out_header.Width > k_MaxR16Edge ||
        out_header.Height > k_MaxR16Edge ||
        std::cmp_greater(out_header.LevelCount, maxMipLevels))
    {
        return vy::cook::Ktx2TranscodeError::InvalidKtx2Header;
    }

    if (out_header.Supercompression != k_Ktx2SupercompressionNone &&
        out_header.Supercompression != k_Ktx2SupercompressionZstd)
    {
        return vy::cook::Ktx2TranscodeError::UnsupportedFormat;
    }

    const size_t levelIndexEnd =
        k_Ktx2HeaderBytes + (static_cast<size_t>(out_header.LevelCount) * k_Ktx2LevelEntryBytes);

    if (reader.Size() < levelIndexEnd)
    {
        return vy::cook::Ktx2TranscodeError::InvalidKtx2Header;
    }

    return vy::cook::Ktx2TranscodeError::Success;
}

std::expected<vy::cook::TranscodedTexture, vy::cook::Ktx2TranscodeError> DecodeRawR16Ktx2(
    std::span<const std::byte> ktx2_bytes,
    bool byte_planes)
{
    const foundation::content::BinaryReader reader{ ktx2_bytes };
    R16Ktx2Header header{};
    const vy::cook::Ktx2TranscodeError headerErr = ParseRawR16Header(reader, header);

    if (headerErr != vy::cook::Ktx2TranscodeError::Success)
    {
        return std::unexpected(headerErr);
    }

    const uint32_t pixelWidth = header.Width;
    const uint32_t pixelHeight = header.Height;
    const uint32_t levelCount = header.LevelCount;
    const uint32_t supercompression = header.Supercompression;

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
        uint64_t byteOffset = 0u;
        uint64_t byteLength = 0u;
        uint64_t uncompressedLength = 0u;

        if (!reader.ReadU64At(entryOffset, byteOffset) ||
            !reader.ReadU64At(entryOffset + 8u, byteLength) ||
            !reader.ReadU64At(entryOffset + 16u, uncompressedLength))
        {
            return std::unexpected(vy::cook::Ktx2TranscodeError::InvalidKtx2Header);
        }

        if (byteOffset > ktx2_bytes.size() || byteLength > (ktx2_bytes.size() - byteOffset))
        {
            return std::unexpected(vy::cook::Ktx2TranscodeError::InvalidKtx2Header);
        }

        const uint32_t mipW = std::max(1u, pixelWidth >> level);
        const uint32_t mipH = std::max(1u, pixelHeight >> level);
        const size_t expectedBytes = static_cast<size_t>(mipW) * static_cast<size_t>(mipH) * sizeof(uint16_t);

        if (supercompression == k_Ktx2SupercompressionNone)
        {
            if (byteLength != expectedBytes)
            {
                return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
            }
        }
        else if (uncompressedLength != expectedBytes)
        {
            return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
        }

        vy::cook::TranscodedMip mip{};
        mip.Width = static_cast<int32_t>(mipW);
        mip.Height = static_cast<int32_t>(mipH);
        mip.RowPitchBytes = static_cast<int32_t>(static_cast<size_t>(mipW) * sizeof(uint16_t));
        mip.Bytes.resize(expectedBytes);

        std::vector<std::byte> planeBytes;
        std::byte* decodeDst = mip.Bytes.data();

        if (byte_planes)
        {
            planeBytes.resize(expectedBytes);
            decodeDst = planeBytes.data();
        }

        if (supercompression == k_Ktx2SupercompressionNone)
        {
            std::memcpy(decodeDst, ktx2_bytes.data() + byteOffset, expectedBytes);
        }
        else
        {
            const size_t decoded = ZSTD_decompress(decodeDst,
                                                   expectedBytes,
                                                   ktx2_bytes.data() + byteOffset,
                                                   static_cast<size_t>(byteLength));

            if (ZSTD_isError(decoded) != 0u || decoded != expectedBytes)
            {
                return std::unexpected(vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
            }
        }

        if (byte_planes)
        {
            // Verified against BARKBOX vdyoajo_height.ktx2 (4096x2048, 13 mips, Zstd):
            // level-0 mean neighbor diff highThenLow=88.15 vs interleavedLE=147.86, lowThenHigh=20310.71.
            const size_t pixelCount = static_cast<size_t>(mipW) * static_cast<size_t>(mipH);

            for (size_t i = 0u; i < pixelCount; ++i)
            {
                const uint16_t highByte = static_cast<uint16_t>(std::to_integer<uint8_t>(planeBytes[i]));
                const uint16_t lowByte =
                    static_cast<uint16_t>(std::to_integer<uint8_t>(planeBytes[pixelCount + i]));
                const uint16_t texel = static_cast<uint16_t>((highByte << 8u) | lowByte);
                std::memcpy(mip.Bytes.data() + (i * sizeof(uint16_t)), &texel, sizeof(uint16_t));
            }
        }

        output.Mips.push_back(std::move(mip));
    }

    return output;
}
} // namespace
