#include "verity/cook/BasisEncodeKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "ToolRun.hpp"
#include "async/Task.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::BasisEncodeKind>);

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
constexpr uint64_t k_BaseRamBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t k_MaxRamEstimateBytes = 1024ull * 1024ull * 1024ull;

void WriteU32LE(std::vector<std::byte>& out, uint32_t value)
{
    out.push_back(static_cast<std::byte>(value & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 24u) & 0xFFu));
}

[[nodiscard]] uint32_t ReadU32LE(std::span<const std::byte> bytes, size_t offset) noexcept
{
    return static_cast<uint32_t>(bytes[offset]) |
           (static_cast<uint32_t>(bytes[offset + 1]) << 8u) |
           (static_cast<uint32_t>(bytes[offset + 2]) << 16u) |
           (static_cast<uint32_t>(bytes[offset + 3]) << 24u);
}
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

    std::vector<std::byte> result;
    result.reserve(k_DdtxHeaderBytes + expectedBytes);
    result.insert(result.end(), k_DdtxMagic.begin(), k_DdtxMagic.end());
    WriteU32LE(result, static_cast<uint32_t>(width));
    WriteU32LE(result, static_cast<uint32_t>(height));
    WriteU32LE(result, 0u);

    const size_t headerEnd = result.size();
    result.resize(headerEnd + expectedBytes);
    std::memcpy(result.data() + headerEnd, rgba.data(), expectedBytes);
    return result;
}

bool ReadRawRgbaImageHeader(std::span<const std::byte> bytes,
                            RawRgbaImageHeader& out_header) noexcept
{
    out_header = {};

    if (bytes.size() < k_DdtxHeaderBytes)
    {
        return false;
    }

    for (size_t i = 0; i < k_DdtxMagic.size(); ++i)
    {
        if (bytes[i] != k_DdtxMagic[i])
        {
            return false;
        }
    }

    const uint32_t width = ReadU32LE(bytes, 4);
    const uint32_t height = ReadU32LE(bytes, 8);
    const uint32_t reserved = ReadU32LE(bytes, 12);

    if (reserved != 0u ||
        width < static_cast<uint32_t>(k_MinDimension) ||
        height < static_cast<uint32_t>(k_MinDimension) ||
        width > static_cast<uint32_t>(k_MaxDimension) ||
        height > static_cast<uint32_t>(k_MaxDimension))
    {
        return false;
    }

    const uint64_t expectedBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ull;

    if (bytes.size() != k_DdtxHeaderBytes + expectedBytes)
    {
        return false;
    }

    out_header.Width = static_cast<int32_t>(width);
    out_header.Height = static_cast<int32_t>(height);
    return true;
}

uint64_t BasisEncodeKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(1))
    {
        return k_BaseRamBytes;
    }

    RawRgbaImageHeader header{};

    if (!ReadRawRgbaImageHeader(inputs.Get(1).ReadBytes(), header))
    {
        return k_BaseRamBytes;
    }

    const uint64_t pixelEstimate =
        static_cast<uint64_t>(header.Width) * static_cast<uint64_t>(header.Height) * 32ull;
    return std::min(k_BaseRamBytes + pixelEstimate, k_MaxRamEstimateBytes);
}

foundation::Task<cc::KindResult> BasisEncodeKind::Run(const Params& params,
                                                      cc::Inputs inputs,
                                                      cc::Context& context)
{
    if (params.Mode == BasisLayerMode::Invalid)
    {
        context.Report(cc::Diagnostic{
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::InvalidParams,
            .Nodes = {},
            .FieldPath = "Mode",
            .Message = "BasisEncodeKind requires a valid BasisLayerMode",
        });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (params.PackLevel > 4u)
    {
        context.Report(cc::Diagnostic{
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::InvalidParams,
            .Nodes = {},
            .FieldPath = "PackLevel",
            .Message = "BasisEncodeKind PackLevel must be in [0, 4]",
        });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    const std::span<const std::byte> sourceBytes = inputs.Get(1).ReadBytes();
    RawRgbaImageHeader header{};

    if (!ReadRawRgbaImageHeader(sourceBytes, header))
    {
        context.Report(cc::Diagnostic{
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::InvalidParams,
            .Nodes = {},
            .FieldPath = "Source",
            .Message = "BasisEncodeKind source artifact is not a valid DDTX RGBA8 image",
        });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

#ifdef _WIN32
    cc::ToolRun run;
    run.Arguments = { "in.ddtx", "out.ktx2" };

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

    run.Arguments.push_back("--pack-level=" + std::to_string(params.PackLevel));
    run.Arguments.emplace_back("--threads=2");

    if (params.SimulateCrash)
    {
        run.Arguments.emplace_back("--crash");
    }

    run.InputFiles.push_back(cc::ToolInputFile{
        .Name = "in.ddtx",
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
        context.Report(cc::Diagnostic{
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::ToolFailed,
            .Nodes = {},
            .FieldPath = {},
            .Message = "VerityBasisEncoder did not return the expected KTX2 output file",
        });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, std::move(result.Outputs[0]));
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
#else
    (void)context;
    co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
#endif
}
} // namespace vy::cook
