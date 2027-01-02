#include "verity/cook/ImageDecodeKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#define STB_IMAGE_STATIC
#define STBI_NO_SIMD
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wall"
    #pragma clang diagnostic ignored "-Wextra"
    #pragma clang diagnostic ignored "-Wunused-function"
#elif defined(_MSC_VER)
    #pragma warning(push, 0)
#endif
#include "stb_image.h"
#if defined(__clang__)
    #pragma clang diagnostic pop
#elif defined(_MSC_VER)
    #pragma warning(pop)
#endif

static_assert(cc::Kind<vy::cook::ImageDecodeKind>);

namespace
{
constexpr int32_t k_MinDecodedEdge = 4;
constexpr int32_t k_MaxDecodedEdge = 4096;

void DownsampleRgbaHalfBox(std::span<const uint8_t> src,
                           int32_t src_w,
                           int32_t src_h,
                           std::vector<uint8_t>& out_dst,
                           int32_t& out_w,
                           int32_t& out_h);

void FlipNormalGreenChannel(std::span<uint8_t> rgba) noexcept;
} // namespace

namespace vy::cook
{
foundation::Task<cc::KindResult> ImageDecodeKind::Run(const Params& params,
                                                      cc::Inputs inputs,
                                                      cc::Context& context)
{
    if (params.NormalY == asset::NormalYConvention::Invalid)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "NormalY",
                           .Message = "ImageDecodeKind requires a valid NormalYConvention",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (params.ChannelLayout == asset::TextureChannelLayout::Invalid)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "ChannelLayout",
                           .Message = "ImageDecodeKind requires a valid TextureChannelLayout",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (params.MaxResolution < 16 || params.MaxResolution > k_MaxDecodedEdge)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "MaxResolution",
                           .Message = "ImageDecodeKind MaxResolution must be in [16, 4096]",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    const std::span<const std::byte> sourceBytes = inputs.Get(0).ReadBytes();

    if (sourceBytes.empty() || sourceBytes.size() > static_cast<size_t>(256 * 1024 * 1024))
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "Source",
                           .Message = "ImageDecodeKind source image size is invalid",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    int decodedW = 0;
    int decodedH = 0;
    int decodedChannels = 0;
    stbi_uc* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(sourceBytes.data()),
                                            static_cast<int>(sourceBytes.size()),
                                            &decodedW,
                                            &decodedH,
                                            &decodedChannels,
                                            4);

    if (pixels == nullptr)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::ToolFailed,
                           .Nodes = {},
                           .FieldPath = "Source",
                           .Message = "stb_image failed to decode PNG/JPEG source bytes",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    int32_t width = static_cast<int32_t>(decodedW);
    int32_t height = static_cast<int32_t>(decodedH);
    const size_t pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    std::vector<uint8_t> rgba(pixelBytes);
    std::memcpy(rgba.data(), pixels, pixelBytes);
    stbi_image_free(pixels);

    if (width < k_MinDecodedEdge || height < k_MinDecodedEdge)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "Source",
                           .Message = "ImageDecodeKind requires source dimensions >= 4x4",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    while ((width > params.MaxResolution || height > params.MaxResolution) &&
           width > k_MinDecodedEdge &&
           height > k_MinDecodedEdge)
    {
        std::vector<uint8_t> nextRgba;
        int32_t nextW = 0;
        int32_t nextH = 0;
        DownsampleRgbaHalfBox(rgba, width, height, nextRgba, nextW, nextH);
        rgba = std::move(nextRgba);
        width = nextW;
        height = nextH;
    }

    if (params.ChannelLayout == asset::TextureChannelLayout::NormalXxxY &&
        params.NormalY == asset::NormalYConvention::DirectXNegativeY)
    {
        FlipNormalGreenChannel(rgba);
    }

    std::vector<std::byte> ddtx = MakeRawRgbaImageBytes(width, height, rgba);

    if (ddtx.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::ToolFailed,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "ImageDecodeKind failed to build DDTX RGBA8 output",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(ddtx) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}
} // namespace vy::cook

namespace
{
void DownsampleRgbaHalfBox(std::span<const uint8_t> src,
                           int32_t src_w,
                           int32_t src_h,
                           std::vector<uint8_t>& out_dst,
                           int32_t& out_w,
                           int32_t& out_h)
{
    out_w = std::max(k_MinDecodedEdge, src_w / 2);
    out_h = std::max(k_MinDecodedEdge, src_h / 2);
    out_dst.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u);

    for (int32_t y = 0; y < out_h; ++y)
    {
        const int32_t sy0 = std::min(y * 2, src_h - 1);
        const int32_t sy1 = std::min((y * 2) + 1, src_h - 1);

        for (int32_t x = 0; x < out_w; ++x)
        {
            const int32_t sx0 = std::min(x * 2, src_w - 1);
            const int32_t sx1 = std::min((x * 2) + 1, src_w - 1);

            const size_t i00 = (static_cast<size_t>((sy0 * src_w) + sx0)) * 4u;
            const size_t i10 = (static_cast<size_t>((sy0 * src_w) + sx1)) * 4u;
            const size_t i01 = (static_cast<size_t>((sy1 * src_w) + sx0)) * 4u;
            const size_t i11 = (static_cast<size_t>((sy1 * src_w) + sx1)) * 4u;
            const size_t dst = (static_cast<size_t>((y * out_w) + x)) * 4u;

            for (size_t c = 0u; c < 4u; ++c)
            {
                const uint32_t sum = static_cast<uint32_t>(src[i00 + c]) +
                                     static_cast<uint32_t>(src[i10 + c]) +
                                     static_cast<uint32_t>(src[i01 + c]) +
                                     static_cast<uint32_t>(src[i11 + c]) + 2u;
                out_dst[dst + c] = static_cast<uint8_t>(sum / 4u);
            }
        }
    }
}

void FlipNormalGreenChannel(std::span<uint8_t> rgba) noexcept
{
    for (size_t i = 1u; i < rgba.size(); i += 4u)
    {
        rgba[i] = static_cast<uint8_t>(255u - rgba[i]);
    }
}
} // namespace
