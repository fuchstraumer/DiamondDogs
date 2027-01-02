#include "verity/cook/BasisEncodeKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "ToolRun.hpp"
#include "async/Task.hpp"
#include "content/BinaryIo.hpp"
#include "reflect/Describe.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::BasisEncodeKind>);
static_assert(foundation::reflect::EnumCasesCoverEnumerators<vy::cook::BasisLayerMode>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<vy::cook::BasisInputFormat>());

namespace
{
constexpr std::array<std::byte, 4> k_DdtxMagic
{
    static_cast<std::byte>('D'),
    static_cast<std::byte>('D'),
    static_cast<std::byte>('T'),
    static_cast<std::byte>('X'),
};
constexpr size_t k_DdtxHeaderBytes = 16;
constexpr int32_t k_MinDimension = 4;
constexpr int32_t k_MaxDimension = 4096;
constexpr size_t k_MaxEncodedSourceBytes = 256ull * 1024ull * 1024ull;
constexpr uint64_t k_BaseRamBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t k_MaxRamEstimateBytes = 2048ull * 1024ull * 1024ull;

[[nodiscard]] std::string_view InputFormatCliArg(vy::cook::BasisInputFormat format) noexcept;
[[nodiscard]] std::string_view InputFileName(vy::cook::BasisInputFormat format) noexcept;
[[nodiscard]] bool ValidateBasisInputs(const vy::cook::BasisEncodeParams& params,
                                       std::span<const std::byte> source_bytes,
                                       cc::Context& context);
} // namespace

namespace vy::cook
{
std::vector<std::byte> MakeRawRgbaImageBytes(int32_t width,
                                             int32_t height,
                                             std::span<const uint8_t> rgba)
{
    if (width < k_MinDimension || height < k_MinDimension || width > k_MaxDimension || height > k_MaxDimension)
    {
        return {};
    }

    const size_t expectedPixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t expectedBytes = expectedPixels * 4u;

    if (rgba.size() != expectedBytes)
    {
        return {};
    }

    foundation::content::BinaryWriter writer;
    writer.Reserve(k_DdtxHeaderBytes + expectedBytes);
    writer.WriteBytes(k_DdtxMagic);
    writer.WriteU32(static_cast<uint32_t>(width));
    writer.WriteU32(static_cast<uint32_t>(height));
    writer.WriteU32(0u);
    writer.WriteTrivialSpan<uint8_t>(rgba);
    return writer.TakeBytes();
}

bool ReadRawRgbaImageHeader(std::span<const std::byte> bytes,
                            RawRgbaImageHeader& out_header) noexcept
{
    out_header = {};
    foundation::content::BinaryReader reader{ bytes };

    if (bytes.size() < k_DdtxHeaderBytes || !reader.MatchMagic(k_DdtxMagic))
    {
        return false;
    }

    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t reserved = 0u;

    if (!reader.ReadU32(width) || !reader.ReadU32(height) || !reader.ReadU32(reserved))
    {
        return false;
    }

    if (reserved != 0u ||
        width < static_cast<uint32_t>(k_MinDimension) ||
        height < static_cast<uint32_t>(k_MinDimension) ||
        width > static_cast<uint32_t>(k_MaxDimension) ||
        height > static_cast<uint32_t>(k_MaxDimension))
    {
        return false;
    }

    const uint64_t expectedBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ull;

    if (bytes.size() != (k_DdtxHeaderBytes + expectedBytes))
    {
        return false;
    }

    out_header.Width = static_cast<int32_t>(width);
    out_header.Height = static_cast<int32_t>(height);
    return true;
}

uint64_t BasisEncodeKind::RamBytes(const Params& params, const cc::Inputs& inputs)
{
    if (!inputs.Has(1))
    {
        return k_BaseRamBytes;
    }

    const std::span<const std::byte> sourceBytes = inputs.Get(1).ReadBytes();

    if (params.InputFormat == BasisInputFormat::Ddtx)
    {
        RawRgbaImageHeader header{};

        if (!ReadRawRgbaImageHeader(sourceBytes, header))
        {
            return k_BaseRamBytes;
        }

        const uint64_t pixelEstimate =
            static_cast<uint64_t>(header.Width) * static_cast<uint64_t>(header.Height) * 32ull;
        return std::min(k_BaseRamBytes + pixelEstimate, k_MaxRamEstimateBytes);
    }

    const uint64_t maxEdge = static_cast<uint64_t>(std::clamp(params.MaxResolution, 16, k_MaxDimension));
    const uint64_t encodedEstimate = static_cast<uint64_t>(sourceBytes.size()) * 16ull;
    const uint64_t decodeEstimate = maxEdge * maxEdge * 24ull;
    return std::min(k_BaseRamBytes + std::max(encodedEstimate, decodeEstimate), k_MaxRamEstimateBytes);
}

foundation::Task<cc::KindResult> BasisEncodeKind::Run(const Params& params,
                                                      cc::Inputs inputs,
                                                      cc::Context& context)
{
    const std::span<const std::byte> sourceBytes = inputs.Get(1).ReadBytes();

    if (!ValidateBasisInputs(params, sourceBytes, context))
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

#ifdef _WIN32
    const std::string inputName{ InputFileName(params.InputFormat) };

    cc::ToolRun run;
    run.Arguments =
    {
        inputName,
        "out.ktx2",
        std::string{ InputFormatCliArg(params.InputFormat) },
        "--max-resolution=" + std::to_string(params.MaxResolution),
    };

    if (params.Mode == BasisLayerMode::ColorSrgb)
    {
        run.Arguments.emplace_back("--srgb");
    }
    else if (params.Mode == BasisLayerMode::NormalBc5)
    {
        run.Arguments.emplace_back("--normal");
    }

    if (params.WrapMips)
    {
        run.Arguments.emplace_back("--wrap");
    }

    if (params.FlipNormalY)
    {
        run.Arguments.emplace_back("--flip-normal-y");
    }

    run.Arguments.push_back("--pack-level=" + std::to_string(params.PackLevel));
    run.Arguments.emplace_back("--threads=2");

    run.InputFiles.push_back(cc::ToolInputFile{
        .Name = inputName,
        .Bytes = sourceBytes,
    });
    run.OutputFiles.emplace_back("out.ktx2");

    cc::ToolResult result = co_await cc::RunTool(context, inputs.Get(0), std::move(run));

    if (result.Status != cc::KindStatus::Succeeded)
    {
        co_return cc::KindResult{ .Status = result.Status };
    }

    if (result.Outputs.size() != 1u)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::ToolFailed,
                              {},
                              "VerityBasisEncoder did not return the expected KTX2 output file");
    }

    context.SetOutput(0, std::move(result.Outputs[0]));
    co_return cc::SucceedRun();
#else
    (void)context;
    co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
#endif
}
} // namespace vy::cook

namespace
{
std::string_view InputFormatCliArg(vy::cook::BasisInputFormat format) noexcept
{
    switch (format)
    {
    case vy::cook::BasisInputFormat::Png:
        return "--input-format=png";
    case vy::cook::BasisInputFormat::Jpeg:
        return "--input-format=jpeg";
    default:
        return "--input-format=ddtx";
    }
}

std::string_view InputFileName(vy::cook::BasisInputFormat format) noexcept
{
    switch (format)
    {
    case vy::cook::BasisInputFormat::Png:
        return "in.png";
    case vy::cook::BasisInputFormat::Jpeg:
        return "in.jpg";
    default:
        return "in.ddtx";
    }
}

bool ValidateBasisInputs(const vy::cook::BasisEncodeParams& params,
                         std::span<const std::byte> source_bytes,
                         cc::Context& context)
{
    const auto reportError = [&](std::string field, std::string message) -> bool
    {
        context.Report(cc::Diagnostic{ .Level = cc::Severity::Error,
                                       .Code = cc::DiagnosticCode::InvalidParams,
                                       .Nodes = {},
                                       .FieldPath = std::move(field),
                                       .Message = std::move(message) });
        return false;
    };

    if (params.Mode == vy::cook::BasisLayerMode::Invalid)
    {
        return reportError("Mode", "BasisEncodeKind requires a valid BasisLayerMode");
    }

    if (params.InputFormat == vy::cook::BasisInputFormat::Invalid)
    {
        return reportError("InputFormat", "BasisEncodeKind requires a valid BasisInputFormat");
    }

    if (params.PackLevel > 4u)
    {
        return reportError("PackLevel", "BasisEncodeKind PackLevel must be in [0, 4]");
    }

    if (params.MaxResolution < 16 || params.MaxResolution > k_MaxDimension)
    {
        return reportError("MaxResolution", "BasisEncodeKind MaxResolution must be in [16, 4096]");
    }

    if (params.InputFormat == vy::cook::BasisInputFormat::Ddtx)
    {
        vy::cook::RawRgbaImageHeader header{};

        if (!vy::cook::ReadRawRgbaImageHeader(source_bytes, header))
        {
            return reportError("Source", "BasisEncodeKind source artifact is not a valid DDTX RGBA8 image");
        }
    }
    else if (source_bytes.empty() || source_bytes.size() > k_MaxEncodedSourceBytes)
    {
        return reportError("Source", "BasisEncodeKind PNG/JPEG source image size is invalid");
    }

    return true;
}
} // namespace
