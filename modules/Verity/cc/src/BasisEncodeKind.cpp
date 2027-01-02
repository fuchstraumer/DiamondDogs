#include "verity/cook/BasisEncodeKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "ToolRun.hpp"
#include "async/Task.hpp"
#include "content/BinaryIo.hpp"
#include "reflect/Describe.hpp"
#include "verity/cook/BasisChannelPack.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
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
static_assert(foundation::reflect::EnumCasesCoverEnumerators<vy::cook::ChannelPickInput>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<vy::cook::ChannelPickLane>());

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
constexpr uint32_t k_MaxDecodedInputEdge = 16384u;
constexpr size_t k_MaxEncodedSourceBytes = 256ull * 1024ull * 1024ull;
constexpr uint64_t k_BaseRamBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t k_MaxRamEstimateBytes = 2048ull * 1024ull * 1024ull;
constexpr std::array<std::string_view, 4> k_InputSlotNames{ "Source", "SourceB", "SourceC", "SourceD" };
constexpr std::array<std::string_view, 4> k_InputFormatFields
{
    "InputFormat",
    "InputFormatB",
    "InputFormatC",
    "InputFormatD",
};
constexpr std::array<std::string_view, 4> k_InputLetters{ "A", "B", "C", "D" };
constexpr std::array<std::string_view, 4> k_PackFieldNames{ "PackR", "PackG", "PackB", "PackA" };

[[nodiscard]] bool ReadPngDimensions(std::span<const std::byte> bytes,
                                     uint32_t& out_width,
                                     uint32_t& out_height) noexcept;
[[nodiscard]] bool IsJpegSofMarker(uint8_t marker) noexcept;
[[nodiscard]] bool ReadJpegSofDimensions(std::span<const std::byte> bytes,
                                         size_t seg_pos,
                                         uint32_t seg_len,
                                         uint32_t& out_width,
                                         uint32_t& out_height) noexcept;
[[nodiscard]] bool ReadJpegDimensions(std::span<const std::byte> bytes,
                                      uint32_t& out_width,
                                      uint32_t& out_height) noexcept;
[[nodiscard]] uint64_t ComputeDownsampledPixels(uint32_t width,
                                                uint32_t height,
                                                uint32_t max_edge) noexcept;
[[nodiscard]] std::array<vy::cook::BasisInputFormat, 4> InputFormatsOf(
    const vy::cook::BasisEncodeParams& params) noexcept;
[[nodiscard]] std::array<vy::cook::ChannelPick, 4> ChannelPicksOf(
    const vy::cook::BasisEncodeParams& params) noexcept;
[[nodiscard]] std::string_view InputFormatName(vy::cook::BasisInputFormat format) noexcept;
[[nodiscard]] std::string_view ExtraInputCliFlag(int32_t input_index) noexcept;
[[nodiscard]] std::string InputFileName(int32_t input_index,
                                        vy::cook::BasisInputFormat format);
[[nodiscard]] bool ReportBasisInvalidParam(cc::Context& context,
                                           std::string field,
                                           std::string message);
[[nodiscard]] bool ValidateChannelPicks(const std::array<vy::cook::ChannelPick, 4>& picks,
                                        const std::array<bool, 4>& wired,
                                        cc::Context& context);
[[nodiscard]] bool ValidateWiredInputs(const std::array<vy::cook::BasisInputFormat, 4>& formats,
                                       const std::array<vy::cook::ChannelPick, 4>& picks,
                                       const std::array<bool, 4>& wired,
                                       const cc::Inputs& inputs,
                                       cc::Context& context);
[[nodiscard]] bool ValidateBasisInputs(const vy::cook::BasisEncodeParams& params,
                                       const cc::Inputs& inputs,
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
    const std::array<BasisInputFormat, 4> formats = InputFormatsOf(params);
    const std::array<ChannelPick, 4> picks = ChannelPicksOf(params);
    const uint32_t maxEdgeU32 = static_cast<uint32_t>(std::clamp(params.MaxResolution, 16, k_MaxDimension));
    const uint64_t maxEdge = static_cast<uint64_t>(maxEdgeU32);

    uint64_t maxSingleDecode = 0ull;
    uint64_t maxExtraPreDownsamplePlane = 0ull;
    uint64_t maxOutputPixels = 0ull;
    uint64_t sumEncodedBytes = 0ull;
    uint64_t sumPlaneBytes = 0ull;
    bool hasAnyInput = false;

    // VerityBasisEncoder decodes one input at a time, extracts only used single-channel planes
    // directly from stbi_uc* before freeing it, downsamples each plane to MaxResolution, and
    // packs into one RGBA8 output.
    for (int32_t i = 0; i < k_BasisMaxInputs; ++i)
    {
        const int32_t slotIdx = i + 1;

        if (!inputs.Has(slotIdx))
        {
            continue;
        }

        hasAnyInput = true;
        const std::span<const std::byte> sourceBytes = inputs.Get(slotIdx).ReadBytes();
        const uint64_t encodedBytes = static_cast<uint64_t>(sourceBytes.size());
        sumEncodedBytes += encodedBytes;

        const uint32_t usedMask = InputUsedChannelMask(picks, i);
        const uint64_t usedLanes = static_cast<uint64_t>(std::max(1, std::popcount(usedMask)));
        uint64_t decodePixels = maxEdge * maxEdge;
        uint64_t outputPixels = decodePixels;
        const BasisInputFormat fmt = formats[static_cast<size_t>(i)];

        if (fmt == BasisInputFormat::Ddtx)
        {
            RawRgbaImageHeader header{};

            if (ReadRawRgbaImageHeader(sourceBytes, header))
            {
                const uint32_t w = static_cast<uint32_t>(header.Width);
                const uint32_t h = static_cast<uint32_t>(header.Height);
                decodePixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
                outputPixels = ComputeDownsampledPixels(w, h, maxEdgeU32);
            }
        }
        else if (fmt == BasisInputFormat::Png)
        {
            uint32_t w = 0u;
            uint32_t h = 0u;

            if (ReadPngDimensions(sourceBytes, w, h))
            {
                decodePixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
                outputPixels = ComputeDownsampledPixels(w, h, maxEdgeU32);
            }
        }
        else if (fmt == BasisInputFormat::Jpeg)
        {
            uint32_t w = 0u;
            uint32_t h = 0u;

            if (ReadJpegDimensions(sourceBytes, w, h))
            {
                decodePixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
                outputPixels = ComputeDownsampledPixels(w, h, maxEdgeU32);
            }
        }

        maxSingleDecode = std::max(maxSingleDecode, decodePixels * 4ull);

        if (decodePixels > outputPixels)
        {
            maxExtraPreDownsamplePlane =
                std::max(maxExtraPreDownsamplePlane, (decodePixels - outputPixels) * usedLanes);
        }

        maxOutputPixels = std::max(maxOutputPixels, outputPixels);
        sumPlaneBytes += outputPixels * usedLanes;
    }

    if (!hasAnyInput)
    {
        return k_BaseRamBytes;
    }

    const uint64_t outputAndEncodeEstimate = maxOutputPixels * 32ull;
    const uint64_t total = k_BaseRamBytes +
                           maxSingleDecode +
                           maxExtraPreDownsamplePlane +
                           sumEncodedBytes +
                           sumPlaneBytes +
                           outputAndEncodeEstimate;
    return std::min(total, k_MaxRamEstimateBytes);
}

foundation::Task<cc::KindResult> BasisEncodeKind::Run(const Params& params,
                                                      cc::Inputs inputs,
                                                      cc::Context& context)
{
    if (!ValidateBasisInputs(params, inputs, context))
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

#ifdef _WIN32
    const std::array<BasisInputFormat, 4> formats = InputFormatsOf(params);
    const std::array<ChannelPick, 4> picks = ChannelPicksOf(params);
    const std::string primaryInputName = InputFileName(0, formats[0]);

    cc::ToolRun run;
    run.Arguments =
    {
        primaryInputName,
        "out.ktx2",
        "--input-format=" + std::string{ InputFormatName(formats[0]) },
        "--max-resolution=" + std::to_string(params.MaxResolution),
    };

    run.InputFiles.push_back(cc::ToolInputFile{
        .Name = primaryInputName,
        .Bytes = inputs.Get(1).ReadBytes(),
    });

    for (int32_t i = 1; i < k_BasisMaxInputs; ++i)
    {
        const int32_t slotIdx = i + 1;

        if (!inputs.Has(slotIdx))
        {
            continue;
        }

        const BasisInputFormat fmt = formats[static_cast<size_t>(i)];
        const std::string inputName = InputFileName(i, fmt);
        std::string arg{ ExtraInputCliFlag(i) };
        arg.append(inputName);
        arg.push_back(':');
        arg.append(InputFormatName(fmt));
        run.Arguments.push_back(std::move(arg));
        run.InputFiles.push_back(cc::ToolInputFile{
            .Name = inputName,
            .Bytes = inputs.Get(slotIdx).ReadBytes(),
        });
    }

    if (!IsIdentityPack(picks))
    {
        run.Arguments.push_back("--pack=" + FormatPackSpec(picks));
    }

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
bool ReadPngDimensions(std::span<const std::byte> bytes,
                       uint32_t& out_width,
                       uint32_t& out_height) noexcept
{
    constexpr std::array<uint8_t, 8> k_PngSignature
    {
        0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    };

    if (bytes.size() < 24u)
    {
        return false;
    }

    for (size_t i = 0u; i < k_PngSignature.size(); ++i)
    {
        if (std::to_integer<uint8_t>(bytes[i]) != k_PngSignature[i])
        {
            return false;
        }
    }

    if (std::to_integer<uint8_t>(bytes[12]) != static_cast<uint8_t>('I') ||
        std::to_integer<uint8_t>(bytes[13]) != static_cast<uint8_t>('H') ||
        std::to_integer<uint8_t>(bytes[14]) != static_cast<uint8_t>('D') ||
        std::to_integer<uint8_t>(bytes[15]) != static_cast<uint8_t>('R'))
    {
        return false;
    }

    const auto readBeU32 = [&](size_t offset) noexcept -> uint32_t
    {
        return (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset])) << 24u) |
               (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 1u])) << 16u) |
               (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 2u])) << 8u) |
               static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 3u]));
    };

    const uint32_t w = readBeU32(16u);
    const uint32_t h = readBeU32(20u);

    if (w == 0u || h == 0u || w > k_MaxDecodedInputEdge || h > k_MaxDecodedInputEdge)
    {
        return false;
    }

    out_width = w;
    out_height = h;
    return true;
}

bool IsJpegSofMarker(uint8_t marker) noexcept
{
    return (marker >= 0xC0u && marker <= 0xC3u) ||
           (marker >= 0xC5u && marker <= 0xC7u) ||
           (marker >= 0xC9u && marker <= 0xCBu) ||
           (marker >= 0xCDu && marker <= 0xCFu);
}

bool ReadJpegSofDimensions(std::span<const std::byte> bytes,
                           size_t seg_pos,
                           uint32_t seg_len,
                           uint32_t& out_width,
                           uint32_t& out_height) noexcept
{
    if (seg_len < 7u)
    {
        return false;
    }

    const uint32_t h =
        (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[seg_pos + 3u])) << 8u) |
        static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[seg_pos + 4u]));
    const uint32_t w =
        (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[seg_pos + 5u])) << 8u) |
        static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[seg_pos + 6u]));

    if (w == 0u || h == 0u || w > k_MaxDecodedInputEdge || h > k_MaxDecodedInputEdge)
    {
        return false;
    }

    out_width = w;
    out_height = h;
    return true;
}

bool ReadJpegDimensions(std::span<const std::byte> bytes,
                        uint32_t& out_width,
                        uint32_t& out_height) noexcept
{
    if (bytes.size() < 4u ||
        std::to_integer<uint8_t>(bytes[0]) != 0xFFu ||
        std::to_integer<uint8_t>(bytes[1]) != 0xD8u)
    {
        return false;
    }

    size_t pos = 2u;

    while (pos < bytes.size())
    {
        if (std::to_integer<uint8_t>(bytes[pos]) != 0xFFu)
        {
            return false;
        }

        while (pos < bytes.size() && std::to_integer<uint8_t>(bytes[pos]) == 0xFFu)
        {
            ++pos;
        }

        if (pos >= bytes.size())
        {
            return false;
        }

        const uint8_t marker = std::to_integer<uint8_t>(bytes[pos]);
        ++pos;

        if (marker == 0xD9u || marker == 0xDAu)
        {
            return false;
        }

        if ((marker >= 0xD0u && marker <= 0xD8u) || marker == 0x01u || marker == 0x00u)
        {
            continue;
        }

        if ((pos + 2u) > bytes.size())
        {
            return false;
        }

        const uint32_t segLen =
            (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[pos])) << 8u) |
            static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[pos + 1u]));

        if (segLen < 2u || (pos + static_cast<size_t>(segLen)) > bytes.size())
        {
            return false;
        }

        if (IsJpegSofMarker(marker))
        {
            return ReadJpegSofDimensions(bytes, pos, segLen, out_width, out_height);
        }

        pos += static_cast<size_t>(segLen);
    }

    return false;
}

uint64_t ComputeDownsampledPixels(uint32_t width, uint32_t height, uint32_t max_edge) noexcept
{
    uint32_t w = width;
    uint32_t h = height;
    const uint32_t minDim = static_cast<uint32_t>(k_MinDimension);

    while ((w > max_edge || h > max_edge) && w > minDim && h > minDim)
    {
        w = std::max(minDim, w / 2u);
        h = std::max(minDim, h / 2u);
    }

    return static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
}

std::array<vy::cook::BasisInputFormat, 4> InputFormatsOf(
    const vy::cook::BasisEncodeParams& params) noexcept
{
    return std::array<vy::cook::BasisInputFormat, 4>
    {
        params.InputFormat,
        params.InputFormatB,
        params.InputFormatC,
        params.InputFormatD,
    };
}

std::array<vy::cook::ChannelPick, 4> ChannelPicksOf(
    const vy::cook::BasisEncodeParams& params) noexcept
{
    return std::array<vy::cook::ChannelPick, 4>
    {
        params.PackR,
        params.PackG,
        params.PackB,
        params.PackA,
    };
}

std::string_view InputFormatName(vy::cook::BasisInputFormat format) noexcept
{
    switch (format)
    {
    case vy::cook::BasisInputFormat::Png:
        return "png";
    case vy::cook::BasisInputFormat::Jpeg:
        return "jpeg";
    default:
        return "ddtx";
    }
}

std::string_view ExtraInputCliFlag(int32_t input_index) noexcept
{
    switch (input_index)
    {
    case 1:
        return "--input-b=";
    case 2:
        return "--input-c=";
    case 3:
        return "--input-d=";
    default:
        return "";
    }
}

std::string InputFileName(int32_t input_index, vy::cook::BasisInputFormat format)
{
    std::string_view ext = ".ddtx";

    switch (format)
    {
    case vy::cook::BasisInputFormat::Png:
        ext = ".png";
        break;
    case vy::cook::BasisInputFormat::Jpeg:
        ext = ".jpg";
        break;
    default:
        break;
    }

    if (input_index == 0)
    {
        return "in" + std::string{ ext };
    }

    return "in_" + std::string{ k_InputLetters[static_cast<size_t>(input_index)] } + std::string{ ext };
}

bool ReportBasisInvalidParam(cc::Context& context, std::string field, std::string message)
{
    context.Report(cc::Diagnostic{ .Level = cc::Severity::Error,
                                   .Code = cc::DiagnosticCode::InvalidParams,
                                   .Nodes = {},
                                   .FieldPath = std::move(field),
                                   .Message = std::move(message) });
    return false;
}

bool ValidateChannelPicks(const std::array<vy::cook::ChannelPick, 4>& picks,
                          const std::array<bool, 4>& wired,
                          cc::Context& context)
{
    for (int32_t c = 0; c < 4; ++c)
    {
        const vy::cook::ChannelPick& pick = picks[static_cast<size_t>(c)];
        const std::string field{ k_PackFieldNames[static_cast<size_t>(c)] };

        if (pick.Input == vy::cook::ChannelPickInput::Invalid)
        {
            return ReportBasisInvalidParam(context,
                                           field + ".Input",
                                           "BasisEncodeKind channel pick requires a valid Input");
        }

        if (pick.Input == vy::cook::ChannelPickInput::Constant)
        {
            if (!std::isfinite(pick.Constant) || pick.Constant < 0.0f || pick.Constant > 1.0f)
            {
                return ReportBasisInvalidParam(context,
                                               field + ".Constant",
                                               "BasisEncodeKind constant channel pick must be in [0, 1]");
            }

            continue;
        }

        if (pick.Channel == vy::cook::ChannelPickLane::Invalid)
        {
            return ReportBasisInvalidParam(context,
                                           field + ".Channel",
                                           "BasisEncodeKind channel pick requires a valid RGBA lane");
        }

        const int32_t inputIdx = vy::cook::ChannelPickInputIndex(pick.Input);

        if (!wired[static_cast<size_t>(inputIdx)])
        {
            std::string message = "BasisEncodeKind ";
            message.append(field);
            message.append(" references input ");
            message.append(k_InputLetters[static_cast<size_t>(inputIdx)]);
            message.append(" (");
            message.append(k_InputSlotNames[static_cast<size_t>(inputIdx)]);
            message.append("), which is not wired");
            return ReportBasisInvalidParam(context, field + ".Input", std::move(message));
        }
    }

    return true;
}

bool ValidateWiredInputs(const std::array<vy::cook::BasisInputFormat, 4>& formats,
                         const std::array<vy::cook::ChannelPick, 4>& picks,
                         const std::array<bool, 4>& wired,
                         const cc::Inputs& inputs,
                         cc::Context& context)
{
    for (int32_t i = 0; i < vy::cook::k_BasisMaxInputs; ++i)
    {
        if (!wired[static_cast<size_t>(i)])
        {
            continue;
        }

        const std::string slotName{ k_InputSlotNames[static_cast<size_t>(i)] };
        const std::string fmtField{ k_InputFormatFields[static_cast<size_t>(i)] };

        if (!vy::cook::IsInputUsed(picks, i))
        {
            std::string message = "BasisEncodeKind input ";
            message.append(k_InputLetters[static_cast<size_t>(i)]);
            message.append(" (");
            message.append(slotName);
            message.append(") is wired but not used by any PackR/G/B/A pick");
            return ReportBasisInvalidParam(context, slotName, std::move(message));
        }

        const vy::cook::BasisInputFormat fmt = formats[static_cast<size_t>(i)];

        if (fmt == vy::cook::BasisInputFormat::Invalid)
        {
            std::string message = "BasisEncodeKind requires a valid ";
            message.append(fmtField);
            message.append(" when ");
            message.append(slotName);
            message.append(" is wired");
            return ReportBasisInvalidParam(context, fmtField, std::move(message));
        }

        const std::span<const std::byte> sourceBytes = inputs.Get(i + 1).ReadBytes();

        if (fmt == vy::cook::BasisInputFormat::Ddtx)
        {
            vy::cook::RawRgbaImageHeader header{};

            if (!vy::cook::ReadRawRgbaImageHeader(sourceBytes, header))
            {
                return ReportBasisInvalidParam(context,
                                               slotName,
                                               "BasisEncodeKind " + slotName +
                                                   " artifact is not a valid DDTX RGBA8 image");
            }
        }
        else if (sourceBytes.empty() || sourceBytes.size() > k_MaxEncodedSourceBytes)
        {
            return ReportBasisInvalidParam(context,
                                           slotName,
                                           "BasisEncodeKind " + slotName + " PNG/JPEG image size is invalid");
        }
    }

    return true;
}

bool ValidateBasisInputs(const vy::cook::BasisEncodeParams& params,
                         const cc::Inputs& inputs,
                         cc::Context& context)
{
    if (params.Mode == vy::cook::BasisLayerMode::Invalid)
    {
        return ReportBasisInvalidParam(context, "Mode", "BasisEncodeKind requires a valid BasisLayerMode");
    }

    if (params.PackLevel > 4u)
    {
        return ReportBasisInvalidParam(context, "PackLevel", "BasisEncodeKind PackLevel must be in [0, 4]");
    }

    if (params.MaxResolution < 16 || params.MaxResolution > k_MaxDimension)
    {
        return ReportBasisInvalidParam(context,
                                       "MaxResolution",
                                       "BasisEncodeKind MaxResolution must be in [16, 4096]");
    }

    const std::array<vy::cook::BasisInputFormat, 4> formats = InputFormatsOf(params);
    const std::array<vy::cook::ChannelPick, 4> picks = ChannelPicksOf(params);
    std::array<bool, 4> wired{};

    for (int32_t i = 0; i < vy::cook::k_BasisMaxInputs; ++i)
    {
        wired[static_cast<size_t>(i)] = inputs.Has(i + 1);
    }

    return ValidateChannelPicks(picks, wired, context) &&
           ValidateWiredInputs(formats, picks, wired, inputs, context);
}
} // namespace
