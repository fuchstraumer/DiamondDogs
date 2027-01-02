#include "verity/cook/Ktx2ValidateKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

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

[[nodiscard]] uint32_t ReadU32LE(std::span<const std::byte> bytes, size_t offset) noexcept;
[[nodiscard]] bool HasKtx2Magic(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] ValidationOutcome ValidateParams(const vy::cook::Ktx2ValidateParams& params);
[[nodiscard]] ValidationOutcome ValidateKtx2Bytes(const vy::cook::Ktx2ValidateParams& params,
                                                  std::span<const std::byte> bytes);
} // namespace

namespace vy::cook
{
uint64_t Ktx2ValidateKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_BaseRamBytes;
    }

    return k_BaseRamBytes + static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
}

foundation::Task<cc::KindResult> Ktx2ValidateKind::Run(const Params& params,
                                                       cc::Inputs inputs,
                                                       cc::Context& context)
{
    ValidationOutcome check = ValidateParams(params);
    const cc::Artifact& source = inputs.Get(0);

    if (check.Valid)
    {
        check = ValidateKtx2Bytes(params, source.ReadBytes());
    }

    if (!check.Valid)
    {
        context.Report(cc::Diagnostic{ .Level = cc::Severity::Error,
                                       .Code = cc::DiagnosticCode::InvalidParams,
                                       .Nodes = {},
                                       .FieldPath = std::move(check.FieldPath),
                                       .Message = std::move(check.Message) });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    // Preserve mapped or owned CpuBytes artifact without copying the payload.
    context.SetOutput(0, source);
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}
} // namespace vy::cook

namespace
{
uint32_t ReadU32LE(std::span<const std::byte> bytes, size_t offset) noexcept
{
    return static_cast<uint32_t>(bytes[offset]) |
           (static_cast<uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<uint32_t>(bytes[offset + 3u]) << 24u);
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

ValidationOutcome ValidateParams(const vy::cook::Ktx2ValidateParams& params)
{
    if (params.SourceFormat != asset::TextureSourceFormat::Ktx2Uastc &&
        params.SourceFormat != asset::TextureSourceFormat::Ktx2R16)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "SourceFormat",
            .Message = "Ktx2ValidateKind requires SourceFormat Ktx2Uastc or Ktx2R16",
        };
    }

    if (params.ColorSpace == asset::TextureColorSpace::Invalid ||
        params.ChannelLayout == asset::TextureChannelLayout::Invalid ||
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

    if (params.NormalY == asset::NormalYConvention::DirectXNegativeY)
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "NormalY",
            .Message = "Pre-encoded KTX2 cannot use DirectXNegativeY; re-encode from PNG/JPEG or provide OpenGlPositiveY KTX2",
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
    if (!HasKtx2Magic(bytes))
    {
        return ValidationOutcome
        {
            .Valid = false,
            .FieldPath = "Source",
            .Message = "Source blob does not have a valid KTX2 header",
        };
    }

    const uint32_t vkFormat = ReadU32LE(bytes, 12u);
    const uint32_t pixelWidth = ReadU32LE(bytes, 20u);
    const uint32_t pixelHeight = ReadU32LE(bytes, 24u);
    const uint32_t levelCountRaw = ReadU32LE(bytes, 40u);
    const uint32_t supercompression = ReadU32LE(bytes, 44u);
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
            .Message = "Ktx2R16 source must have vkFormat=VK_FORMAT_R16_UNORM (70) with None or Zstd supercompression",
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
} // namespace
