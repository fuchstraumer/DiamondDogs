#include "verity/cook/Ktx2ValidateKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "content/BinaryIo.hpp"
#include "verity/cook/Ktx2Transcoder.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::Ktx2ValidateKind>);

namespace
{
constexpr std::array<uint8_t, 12> k_Ktx2Identifier
{
    0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
};
constexpr size_t k_Ktx2HeaderBytes = 80;
constexpr size_t k_Ktx2LevelEntryBytes = 24;
constexpr uint32_t k_VkFormatUndefined = 0u;
constexpr uint32_t k_VkFormatR16Unorm = 70u;
constexpr uint32_t k_SupercompressionNone = 0u;
constexpr uint32_t k_SupercompressionZstd = 2u;
constexpr int32_t k_MinResolution = 16;
constexpr int32_t k_MaxResolution = 4096;
constexpr uint64_t k_BaseRamBytes = 4ull * 1024ull * 1024ull;

struct ValidationOutcome
{
    bool Valid{ false };
    std::string FieldPath;
    std::string Message;
};

[[nodiscard]] ValidationOutcome ValidateParams(const vy::cook::Ktx2ValidateParams& params);
[[nodiscard]] ValidationOutcome ValidateKtx2Bytes(const vy::cook::Ktx2ValidateParams& params,
                                                  std::span<const std::byte> bytes);
[[nodiscard]] std::vector<std::byte> WritePlainR16Ktx2(const vy::cook::TranscodedTexture& decoded);
} // namespace

namespace vy::cook
{
uint64_t Ktx2ValidateKind::RamBytes(const Params& params, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_BaseRamBytes;
    }

    const std::span<const std::byte> sourceBytes = inputs.Get(0).ReadBytes();
    uint64_t total = k_BaseRamBytes + static_cast<uint64_t>(sourceBytes.size());

    if (params.SourceFormat == asset::TextureSourceFormat::Ktx2R16BytePlanes &&
        sourceBytes.size() >= k_Ktx2HeaderBytes)
    {
        const foundation::content::BinaryReader reader{ sourceBytes };
        uint32_t width = 0u;
        uint32_t height = 0u;

        if (reader.ReadU32At(20u, width) &&
            reader.ReadU32At(24u, height) &&
            width > 0u &&
            height > 0u &&
            width <= static_cast<uint32_t>(k_MaxResolution) &&
            height <= static_cast<uint32_t>(k_MaxResolution))
        {
            // Account for Zstd plane scratch, decoded mip chain, and normalized output KTX2.
            total += static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 8ull;
        }
    }

    return total;
}

foundation::Task<cc::KindResult> Ktx2ValidateKind::Run(const Params& params,
                                                       cc::Inputs inputs,
                                                       cc::Context& context)
{
    ValidationOutcome check = ValidateParams(params);
    const cc::Artifact& source = inputs.Get(0);
    const std::span<const std::byte> sourceBytes = source.ReadBytes();

    if (check.Valid)
    {
        check = ValidateKtx2Bytes(params, sourceBytes);
    }

    if (!check.Valid)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              std::move(check.FieldPath),
                              std::move(check.Message));
    }

    if (params.SourceFormat == asset::TextureSourceFormat::Ktx2R16BytePlanes)
    {
        struct NormalizeResult
        {
            std::vector<std::byte> Bytes;
            std::string Error;
        };

        const auto normalizeWork = [sourceBytes]() -> NormalizeResult
        {
            const std::expected<TranscodedTexture, Ktx2TranscodeError> decoded =
                DecodeR16BytePlanesKtx2(sourceBytes);

            if (!decoded.has_value())
            {
                return NormalizeResult
                {
                    .Bytes = {},
                    .Error = "Failed to decode Ktx2R16BytePlanes payload (" +
                             std::string{ ToString(decoded.error()) } + ")",
                };
            }

            std::vector<std::byte> normalized = WritePlainR16Ktx2(*decoded);

            if (normalized.empty())
            {
                return NormalizeResult
                {
                    .Bytes = {},
                    .Error = "Failed to serialize normalized uncompressed R16 KTX2 payload",
                };
            }

            return NormalizeResult{ .Bytes = std::move(normalized), .Error = {} };
        };

        NormalizeResult norm = (context.Workers() != nullptr)
                                   ? co_await context.Workers()->Run(normalizeWork)
                                   : normalizeWork();

        if (!norm.Error.empty())
        {
            co_return cc::FailRun(context,
                                  cc::DiagnosticCode::InvalidParams,
                                  "Source",
                                  std::move(norm.Error));
        }

        context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(norm.Bytes) });
        co_return cc::SucceedRun();
    }

    // Preserve mapped or owned CpuBytes artifact without copying the payload.
    context.SetOutput(0, source);
    co_return cc::SucceedRun();
}
} // namespace vy::cook

namespace
{
ValidationOutcome ValidateParams(const vy::cook::Ktx2ValidateParams& params)
{
    if (params.SourceFormat != asset::TextureSourceFormat::Ktx2Uastc &&
        params.SourceFormat != asset::TextureSourceFormat::Ktx2R16 &&
        params.SourceFormat != asset::TextureSourceFormat::Ktx2R16BytePlanes)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "SourceFormat",
            .Message = "Ktx2ValidateKind requires SourceFormat Ktx2Uastc, Ktx2R16, or Ktx2R16BytePlanes",
        };
    }

    if (params.ColorSpace == asset::TextureColorSpace::Invalid ||
        params.AddressMode == asset::TextureAddressMode::Invalid ||
        params.NormalY == asset::NormalYConvention::Invalid)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = {},
            .Message = "Ktx2ValidateKind requires valid texture metadata enums",
        };
    }

    if (params.IsNormal &&
        params.NormalY == asset::NormalYConvention::OpenGlPositiveY)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "NormalY",
            .Message = "Pre-encoded KTX2 normal map cannot use OpenGlPositiveY; re-encode from PNG/JPEG or provide DirectXNegativeY KTX2",
        };
    }

    if (params.MaxResolution < k_MinResolution || params.MaxResolution > k_MaxResolution)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "MaxResolution",
            .Message = "Ktx2ValidateKind MaxResolution must be in [16, 4096]",
        };
    }

    return ValidationOutcome{ .Valid = true };
}

ValidationOutcome ValidateKtx2Bytes(const vy::cook::Ktx2ValidateParams& params,
                                    std::span<const std::byte> bytes)
{
    foundation::content::BinaryReader reader{ bytes };

    if (bytes.size() < k_Ktx2HeaderBytes || !reader.MatchMagicBytes(k_Ktx2Identifier))
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "Source blob does not have a valid KTX2 header",
        };
    }

    uint32_t vkFormat = 0u;
    uint32_t pixelWidth = 0u;
    uint32_t pixelHeight = 0u;
    uint32_t levelCountRaw = 0u;
    uint32_t supercompression = 0u;

    if (!reader.ReadU32At(12u, vkFormat) ||
        !reader.ReadU32At(20u, pixelWidth) ||
        !reader.ReadU32At(24u, pixelHeight) ||
        !reader.ReadU32At(40u, levelCountRaw) ||
        !reader.ReadU32At(44u, supercompression))
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "Source blob does not have a complete KTX2 header",
        };
    }

    const uint32_t levelCount = std::max(1u, levelCountRaw);

    if (params.SourceFormat == asset::TextureSourceFormat::Ktx2Uastc)
    {
        if (vkFormat != k_VkFormatUndefined)
        {
            return ValidationOutcome
            {
                .Valid = false,
                .FieldPath = "SourceFormat",
                .Message = "Ktx2Uastc source must have vkFormat=VK_FORMAT_UNDEFINED (0), got " +
                           std::to_string(vkFormat),
            };
        }
    }
    else if (vkFormat != k_VkFormatR16Unorm ||
             (supercompression != k_SupercompressionNone && supercompression != k_SupercompressionZstd))
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "SourceFormat",
            .Message = "Ktx2R16/Ktx2R16BytePlanes source must have vkFormat=VK_FORMAT_R16_UNORM (70) with None or Zstd supercompression",
        };
    }

    if (pixelWidth == 0u || pixelHeight == 0u)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "KTX2 header has zero width or height",
        };
    }

    const uint32_t maxEdge = static_cast<uint32_t>(params.MaxResolution);

    if (pixelWidth > maxEdge || pixelHeight > maxEdge)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "MaxResolution",
            .Message = "KTX2 dimensions " + std::to_string(pixelWidth) + "x" + std::to_string(pixelHeight) +
                       " exceed MaxResolution " + std::to_string(params.MaxResolution),
        };
    }

    const int maxMipLevels = std::bit_width(std::max(pixelWidth, pixelHeight));

    if (std::cmp_greater(levelCount, maxMipLevels))
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "KTX2 levelCount exceeds maximum mip count for dimensions",
        };
    }

    const size_t levelIndexEnd = k_Ktx2HeaderBytes + (static_cast<size_t>(levelCount) * k_Ktx2LevelEntryBytes);

    if (bytes.size() < levelIndexEnd)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "KTX2 payload is truncated inside the mip level index",
        };
    }

    return ValidationOutcome{ .Valid = true };
}

std::vector<std::byte> WritePlainR16Ktx2(const vy::cook::TranscodedTexture& decoded)
{
    if (decoded.Width <= 0 || decoded.Height <= 0 || decoded.Mips.empty())
    {
        return {};
    }

    const uint32_t levelCount = static_cast<uint32_t>(decoded.Mips.size());
    const size_t levelIndexEnd =
        k_Ktx2HeaderBytes + (static_cast<size_t>(levelCount) * k_Ktx2LevelEntryBytes);
    size_t totalDataBytes = 0u;

    for (const vy::cook::TranscodedMip& mip : decoded.Mips)
    {
        totalDataBytes += mip.Bytes.size();
    }

    foundation::content::BinaryWriter writer;
    writer.Reserve(levelIndexEnd + totalDataBytes);

    writer.WriteTrivialSpan<uint8_t>(k_Ktx2Identifier);
    writer.WriteU32(k_VkFormatR16Unorm);
    writer.WriteU32(2u);
    writer.WriteU32(static_cast<uint32_t>(decoded.Width));
    writer.WriteU32(static_cast<uint32_t>(decoded.Height));
    writer.WriteU32(0u);
    writer.WriteU32(0u);
    writer.WriteU32(1u);
    writer.WriteU32(levelCount);
    writer.WriteU32(k_SupercompressionNone);
    writer.WriteU32(0u);
    writer.WriteU32(0u);
    writer.WriteU32(0u);
    writer.WriteU32(0u);
    writer.WriteU64(0u);
    writer.WriteU64(0u);

    uint64_t dataOffset = static_cast<uint64_t>(levelIndexEnd);

    for (const vy::cook::TranscodedMip& mip : decoded.Mips)
    {
        const uint64_t mipBytes = static_cast<uint64_t>(mip.Bytes.size());
        writer.WriteU64(dataOffset);
        writer.WriteU64(mipBytes);
        writer.WriteU64(mipBytes);
        dataOffset += mipBytes;
    }

    for (const vy::cook::TranscodedMip& mip : decoded.Mips)
    {
        writer.WriteBytes(mip.Bytes);
    }

    return writer.TakeBytes();
}
} // namespace
