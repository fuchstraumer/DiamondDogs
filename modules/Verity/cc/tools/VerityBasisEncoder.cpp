// Standalone child-process Basis Universal UASTC KTX2 encoder invoked by vy::cook::BasisEncodeKind.
// CLI: VerityBasisEncoder <input> <output.ktx2> [--input-format=ddtx|png|jpeg]
//                         [--input-b=<path>:<fmt>] [--input-c=<path>:<fmt>] [--input-d=<path>:<fmt>]
//                         [--pack=A.R,B.R,!C.G,=1.0] [--srgb] [--normal] [--wrap]
//                         [--max-resolution=N] [--pack-level=N] [--threads=N]
#include "verity/cook/BasisChannelPack.hpp"
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif
#include "encoder/basisu_comp.h"
#include "encoder/basisu_enc.h"
#include "transcoder/basisu.h"
#include "transcoder/basisu_containers.h"
#include "transcoder/basisu_file_headers.h"
#include "transcoder/basisu_transcoder.h"
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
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

static_assert(BASISU_LIB_VERSION == 250,
              "Update k_BasisEncoderLibVersionPin in BasisEncodeKind.hpp when upgrading basis_universal");
static_assert(STBI_VERSION == 1,
              "Update k_BasisEncoderLibVersionPin in BasisEncodeKind.hpp when upgrading stb_image");

namespace
{
constexpr size_t k_DdtxHeaderBytes = 16;
constexpr uint32_t k_MinDimension = static_cast<uint32_t>(vy::cook::k_BasisMinDimension);
constexpr uint32_t k_MaxDimension = static_cast<uint32_t>(vy::cook::k_BasisMaxDimension);
constexpr uint32_t k_MaxDecodedInputEdge = 16384u;
constexpr uint32_t k_MaxPackLevel = 4u;
constexpr uint32_t k_MaxThreads = 64u;
constexpr size_t k_MaxInputFileBytes = 256ull * 1024ull * 1024ull;
constexpr std::array<char, 4> k_InputLetters{ 'A', 'B', 'C', 'D' };

enum class InputFormat : uint8_t
{
    Invalid = 0,
    Ddtx = 1,
    Png = 2,
    Jpeg = 3,
};

struct InputSpec
{
    std::string Path;
    InputFormat Format{ InputFormat::Invalid };
};

struct Options
{
    std::array<InputSpec, 4> Inputs{};
    std::string OutputPath;
    std::array<vy::cook::ChannelPick, 4> Picks{ vy::cook::MakeIdentityChannelPicks() };
    bool IsSrgb{ false };
    bool IsNormal{ false };
    bool WrapMips{ false };
    uint32_t MaxResolution{ k_MaxDimension };
    uint32_t PackLevel{ 1u };
    uint32_t Threads{ 1u };
};

[[nodiscard]] bool ParseUint32(std::string_view text, uint32_t& out_value) noexcept;
[[nodiscard]] uint32_t ReadU32LE(const uint8_t* data, size_t offset) noexcept;
[[nodiscard]] bool ParseInputFormat(std::string_view text, InputFormat& out_format) noexcept;
[[nodiscard]] bool ParseExtraInput(std::string_view value, InputSpec& out_spec);
[[nodiscard]] bool ParseInputOrPackFlag(std::string_view arg, Options& out_options, bool& out_matched);
[[nodiscard]] bool ParseNumericFlag(std::string_view arg, Options& out_options, bool& out_matched);
[[nodiscard]] bool ParseFlagArg(std::string_view arg, Options& out_options);
[[nodiscard]] bool ParseArgs(int argc, char** argv, Options& out_options);
[[nodiscard]] bool ValidateWiring(const Options& options);
[[nodiscard]] int LoadInputToUsedPlanes(const InputSpec& spec,
                                        uint32_t used_mask,
                                        uint32_t srgb_mask,
                                        uint32_t max_resolution,
                                        std::array<vy::cook::ChannelPlane, 4>& out_planes);
[[nodiscard]] int EncodeAndWriteKtx2(const Options& options,
                                     uint32_t width,
                                     uint32_t height,
                                     std::vector<uint8_t> rgba);
[[nodiscard]] bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out_bytes);
[[nodiscard]] bool LoadDdtxImageToPlanes(std::span<const uint8_t> bytes,
                                         uint32_t used_mask,
                                         std::array<vy::cook::ChannelPlane, 4>& out_planes);
[[nodiscard]] int LoadEncodedImageToPlanes(std::span<const uint8_t> bytes,
                                           uint32_t used_mask,
                                           std::array<vy::cook::ChannelPlane, 4>& out_planes);
void EnforceNormalXxxy(basisu::image& img) noexcept;
[[nodiscard]] basisu::vector<basisu::image> BuildNormalMipChain(const basisu::image& level0, bool wrap_mips);
} // namespace

int main(int argc, char** argv)
{
    Options options;

    if (!ParseArgs(argc, argv, options))
    {
        std::fputs(
            "Usage: VerityBasisEncoder <input> <output.ktx2> [--input-format=ddtx|png|jpeg] "
            "[--input-b=<path>:<fmt>] [--input-c=<path>:<fmt>] [--input-d=<path>:<fmt>] "
            "[--pack=A.R,B.R,!C.G,=1.0] [--srgb] [--normal] [--wrap] [--max-resolution=N] "
            "[--pack-level=N] [--threads=N]\n",
            stderr);
        return 1;
    }

    if (!ValidateWiring(options))
    {
        return 1;
    }

    // Load, downsample, and retain only the used single-channel planes from one image at a time.
    std::array<std::array<vy::cook::ChannelPlane, 4>, 4> extractedPlanes{};
    std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4> planePtrs{};

    for (int32_t i = 0; i < vy::cook::k_BasisMaxInputs; ++i)
    {
        const size_t idx = static_cast<size_t>(i);

        if (options.Inputs[idx].Path.empty())
        {
            continue;
        }

        const uint32_t usedMask = vy::cook::InputUsedChannelMask(options.Picks, i);
        const uint32_t srgbMask = vy::cook::InputSrgbChannelMask(options.Picks, i, options.IsSrgb);
        const int loadCode =
            LoadInputToUsedPlanes(options.Inputs[idx], usedMask, srgbMask, options.MaxResolution, extractedPlanes[idx]);

        if (loadCode != 0)
        {
            return loadCode;
        }

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            if ((usedMask & (1u << static_cast<uint32_t>(lane))) != 0u)
            {
                planePtrs[idx][lane] = &extractedPlanes[idx][lane];
            }
        }
    }

    int32_t packedW = 0;
    int32_t packedH = 0;
    std::vector<uint8_t> rgba;
    const vy::cook::ChannelPackError packError =
        vy::cook::PackChannelPlanes(options.Picks, planePtrs, packedW, packedH, rgba);

    if (packError != vy::cook::ChannelPackError::Success)
    {
        const std::string_view errText = vy::cook::ToString(packError);
        std::fprintf(stderr,
                     "VerityBasisEncoder: channel pack failed (%.*s)\n",
                     static_cast<int>(errText.size()),
                     errText.data());
        return 2;
    }

    // Release extracted planes before initializing Basis compressor buffers.
    extractedPlanes = {};
    planePtrs = {};

    const uint32_t width = static_cast<uint32_t>(packedW);
    const uint32_t height = static_cast<uint32_t>(packedH);

    if (width > k_MaxDimension || height > k_MaxDimension)
    {
        std::fprintf(stderr,
                     "VerityBasisEncoder: image dimensions %ux%u exceed maximum %u\n",
                     width,
                     height,
                     k_MaxDimension);
        return 2;
    }

    return EncodeAndWriteKtx2(options, width, height, std::move(rgba));
}

namespace
{
bool ParseUint32(std::string_view text, uint32_t& out_value) noexcept
{
    uint32_t parsed = 0u;
    const std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), parsed);

    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
    {
        return false;
    }

    out_value = parsed;
    return true;
}

uint32_t ReadU32LE(const uint8_t* data, size_t offset) noexcept
{
    return static_cast<uint32_t>(data[offset]) |
           (static_cast<uint32_t>(data[offset + 1u]) << 8u) |
           (static_cast<uint32_t>(data[offset + 2u]) << 16u) |
           (static_cast<uint32_t>(data[offset + 3u]) << 24u);
}

bool ParseInputFormat(std::string_view text, InputFormat& out_format) noexcept
{
    if (text == "ddtx")
    {
        out_format = InputFormat::Ddtx;
        return true;
    }

    if (text == "png")
    {
        out_format = InputFormat::Png;
        return true;
    }

    if (text == "jpeg")
    {
        out_format = InputFormat::Jpeg;
        return true;
    }

    return false;
}

bool ParseExtraInput(std::string_view value, InputSpec& out_spec)
{
    const size_t colon = value.rfind(':');

    if (colon == std::string_view::npos || colon == 0u || (colon + 1u) >= value.size())
    {
        return false;
    }

    const std::string_view path = value.substr(0u, colon);
    const std::string_view formatText = value.substr(colon + 1u);
    InputFormat format = InputFormat::Invalid;

    if (!ParseInputFormat(formatText, format))
    {
        return false;
    }

    out_spec.Path = std::string{ path };
    out_spec.Format = format;
    return true;
}

bool ParseInputOrPackFlag(std::string_view arg, Options& out_options, bool& out_matched)
{
    out_matched = true;

    if (arg.starts_with("--input-format="))
    {
        if (!ParseInputFormat(arg.substr(15), out_options.Inputs[0].Format))
        {
            std::fputs("VerityBasisEncoder: --input-format must be ddtx, png, or jpeg\n", stderr);
            return false;
        }

        return true;
    }

    if (arg.starts_with("--input-b="))
    {
        if (!ParseExtraInput(arg.substr(10), out_options.Inputs[1]))
        {
            std::fputs("VerityBasisEncoder: --input-b must be <path>:<ddtx|png|jpeg>\n", stderr);
            return false;
        }

        return true;
    }

    if (arg.starts_with("--input-c="))
    {
        if (!ParseExtraInput(arg.substr(10), out_options.Inputs[2]))
        {
            std::fputs("VerityBasisEncoder: --input-c must be <path>:<ddtx|png|jpeg>\n", stderr);
            return false;
        }

        return true;
    }

    if (arg.starts_with("--input-d="))
    {
        if (!ParseExtraInput(arg.substr(10), out_options.Inputs[3]))
        {
            std::fputs("VerityBasisEncoder: --input-d must be <path>:<ddtx|png|jpeg>\n", stderr);
            return false;
        }

        return true;
    }

    if (arg.starts_with("--pack="))
    {
        std::string_view errorText;

        if (!vy::cook::ParsePackSpec(arg.substr(7), out_options.Picks, errorText))
        {
            std::fprintf(stderr,
                         "VerityBasisEncoder: %.*s\n",
                         static_cast<int>(errorText.size()),
                         errorText.data());
            return false;
        }

        return true;
    }

    out_matched = false;
    return true;
}

bool ParseNumericFlag(std::string_view arg, Options& out_options, bool& out_matched)
{
    out_matched = true;

    if (arg.starts_with("--max-resolution="))
    {
        uint32_t maxRes = 0u;

        if (!ParseUint32(arg.substr(17), maxRes) || maxRes < 16u || maxRes > k_MaxDimension)
        {
            std::fputs("VerityBasisEncoder: --max-resolution must be in [16, 4096]\n", stderr);
            return false;
        }

        out_options.MaxResolution = maxRes;
        return true;
    }

    if (arg.starts_with("--pack-level="))
    {
        uint32_t level = 0u;

        if (!ParseUint32(arg.substr(13), level) || level > k_MaxPackLevel)
        {
            std::fputs("VerityBasisEncoder: --pack-level must be in [0, 4]\n", stderr);
            return false;
        }

        out_options.PackLevel = level;
        return true;
    }

    if (arg.starts_with("--threads="))
    {
        uint32_t threads = 0u;

        if (!ParseUint32(arg.substr(10), threads) || threads == 0u || threads > k_MaxThreads)
        {
            std::fputs("VerityBasisEncoder: --threads must be in [1, 64]\n", stderr);
            return false;
        }

        out_options.Threads = threads;
        return true;
    }

    out_matched = false;
    return true;
}

bool ParseFlagArg(std::string_view arg, Options& out_options)
{
    if (arg == "--srgb")
    {
        out_options.IsSrgb = true;
        return true;
    }

    if (arg == "--normal")
    {
        out_options.IsNormal = true;
        return true;
    }

    if (arg == "--wrap")
    {
        out_options.WrapMips = true;
        return true;
    }

    bool matched = false;
    const bool inputOk = ParseInputOrPackFlag(arg, out_options, matched);

    if (matched)
    {
        return inputOk;
    }

    const bool numericOk = ParseNumericFlag(arg, out_options, matched);

    if (matched)
    {
        return numericOk;
    }

    std::fprintf(stderr, "VerityBasisEncoder: unknown argument '%.*s'\n", static_cast<int>(arg.size()), arg.data());
    return false;
}

bool ParseArgs(int argc, char** argv, Options& out_options)
{
    if (argc < 3)
    {
        return false;
    }

    out_options.Inputs[0].Path = argv[1];
    out_options.Inputs[0].Format = InputFormat::Ddtx;
    out_options.OutputPath = argv[2];

    for (int i = 3; i < argc; ++i)
    {
        if (!ParseFlagArg(std::string_view{ argv[i] }, out_options))
        {
            return false;
        }
    }

    return true;
}

bool ValidateWiring(const Options& options)
{
    for (const vy::cook::ChannelPick& pick : options.Picks)
    {
        const int32_t inputIdx = vy::cook::ChannelPickInputIndex(pick.Input);

        if (inputIdx < 0)
        {
            continue;
        }

        if (options.Inputs[static_cast<size_t>(inputIdx)].Path.empty())
        {
            std::fprintf(stderr,
                         "VerityBasisEncoder: --pack references input %c, which was not provided\n",
                         k_InputLetters[static_cast<size_t>(inputIdx)]);
            return false;
        }
    }

    for (int32_t i = 0; i < vy::cook::k_BasisMaxInputs; ++i)
    {
        if (options.Inputs[static_cast<size_t>(i)].Path.empty())
        {
            continue;
        }

        if (!vy::cook::IsInputUsed(options.Picks, i))
        {
            std::fprintf(stderr,
                         "VerityBasisEncoder: input %c is provided but not used by --pack\n",
                         k_InputLetters[static_cast<size_t>(i)]);
            return false;
        }
    }

    return true;
}

int LoadInputToUsedPlanes(const InputSpec& spec,
                          uint32_t used_mask,
                          uint32_t srgb_mask,
                          uint32_t max_resolution,
                          std::array<vy::cook::ChannelPlane, 4>& out_planes)
{
    {
        std::vector<uint8_t> fileBytes;

        if (!ReadFileBytes(spec.Path, fileBytes))
        {
            return 2;
        }

        if (spec.Format == InputFormat::Ddtx)
        {
            if (!LoadDdtxImageToPlanes(fileBytes, used_mask, out_planes))
            {
                return 2;
            }
        }
        else
        {
            const int decodeCode = LoadEncodedImageToPlanes(fileBytes, used_mask, out_planes);

            if (decodeCode != 0)
            {
                return decodeCode;
            }
        }
    }

    const int32_t maxResSigned = static_cast<int32_t>(max_resolution);

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        const uint32_t laneBit = 1u << static_cast<uint32_t>(lane);

        if ((used_mask & laneBit) == 0u)
        {
            continue;
        }

        vy::cook::ChannelPlane& plane = out_planes[lane];
        const bool isSrgb = (srgb_mask & laneBit) != 0u;

        while ((plane.Width > maxResSigned || plane.Height > maxResSigned) &&
               plane.Width > vy::cook::k_BasisMinDimension &&
               plane.Height > vy::cook::k_BasisMinDimension)
        {
            std::vector<uint8_t> nextPixels;
            int32_t nextW = 0;
            int32_t nextH = 0;
            vy::cook::DownsamplePlaneHalfBox(plane.Pixels,
                                             plane.Width,
                                             plane.Height,
                                             isSrgb,
                                             nextPixels,
                                             nextW,
                                             nextH);
            plane.Pixels = std::move(nextPixels);
            plane.Width = nextW;
            plane.Height = nextH;
        }
    }

    return 0;
}

int EncodeAndWriteKtx2(const Options& options,
                       uint32_t width,
                       uint32_t height,
                       std::vector<uint8_t> rgba)
{
    basisu::image baseImage(width, height);
    std::memcpy(baseImage.get_ptr(), rgba.data(), rgba.size());
    rgba.clear();
    rgba.shrink_to_fit();

    basisu::basisu_encoder_init();
    basisu::job_pool jobPool(options.Threads);

    basisu::basis_compressor_params compParams;
    compParams.set_format_mode(basist::basis_tex_format::cUASTC_LDR_4x4);
    compParams.m_pJob_pool = &jobPool;
    compParams.m_multithreading = (options.Threads > 1u);
    compParams.m_write_output_basis_or_ktx2_files = false;
    compParams.m_create_ktx2_file = true;
    compParams.m_ktx2_uastc_supercompression = basist::KTX2_SS_ZSTANDARD;
    compParams.m_pack_uastc_ldr_4x4_flags = options.PackLevel;
    compParams.set_srgb_options(options.IsSrgb);
    compParams.set_ldr_srgb_channel_weights(options.IsSrgb);
    compParams.m_source_images.resize(1);

    if (options.IsNormal)
    {
        EnforceNormalXxxy(baseImage);
        basisu::vector<basisu::image> mipChain = BuildNormalMipChain(baseImage, options.WrapMips);
        baseImage.clear();
        compParams.m_source_images[0].swap(mipChain[0]);

        if (mipChain.size() > 1u)
        {
            compParams.m_mip_gen = false;
            compParams.m_source_mipmap_images.resize(1);
            compParams.m_source_mipmap_images[0].resize(mipChain.size() - 1u);

            for (uint32_t i = 1u; i < mipChain.size(); ++i)
            {
                compParams.m_source_mipmap_images[0][i - 1u].swap(mipChain[i]);
            }
        }
        else
        {
            compParams.m_mip_gen = true;
            compParams.m_mip_wrapping = options.WrapMips;
        }
    }
    else
    {
        compParams.m_source_images[0].swap(baseImage);
        compParams.m_mip_gen = true;
        compParams.m_mip_wrapping = options.WrapMips;
    }

    basisu::basis_compressor compressor;

    if (!compressor.init(compParams))
    {
        std::fputs("VerityBasisEncoder: basis_compressor::init failed\n", stderr);
        return 3;
    }

    const basisu::basis_compressor::error_code status = compressor.process();

    if (status != basisu::basis_compressor::cECSuccess)
    {
        std::fprintf(stderr,
                     "VerityBasisEncoder: compression failed with code %d\n",
                     static_cast<int>(status));
        return 4;
    }

    const basisu::uint8_vec& ktx2 = compressor.get_output_ktx2_file();

    if (ktx2.empty())
    {
        std::fputs("VerityBasisEncoder: encoder produced empty KTX2 output\n", stderr);
        return 5;
    }

    std::ofstream output{ options.OutputPath, std::ios::binary | std::ios::trunc };

    if (!output.is_open())
    {
        std::fprintf(stderr, "VerityBasisEncoder: failed to open output '%s'\n", options.OutputPath.c_str());
        return 6;
    }

    output.write(reinterpret_cast<const char*>(ktx2.data()), static_cast<std::streamsize>(ktx2.size()));
    output.close();

    if (!output)
    {
        std::fprintf(stderr, "VerityBasisEncoder: failed to write output '%s'\n", options.OutputPath.c_str());
        return 7;
    }

    return 0;
}

bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out_bytes)
{
    std::ifstream file{ path, std::ios::binary | std::ios::ate };

    if (!file.is_open())
    {
        std::fprintf(stderr, "VerityBasisEncoder: failed to open input '%s'\n", path.c_str());
        return false;
    }

    const std::streamsize fileSize = file.tellg();

    if (fileSize <= 0 || std::cmp_greater(fileSize, k_MaxInputFileBytes))
    {
        std::fputs("VerityBasisEncoder: input file size is invalid\n", stderr);
        return false;
    }

    file.seekg(0, std::ios::beg);
    out_bytes.resize(static_cast<size_t>(fileSize));

    if (!file.read(reinterpret_cast<char*>(out_bytes.data()), fileSize))
    {
        std::fputs("VerityBasisEncoder: failed to read input bytes\n", stderr);
        return false;
    }

    return true;
}

bool LoadDdtxImageToPlanes(std::span<const uint8_t> bytes,
                           uint32_t used_mask,
                           std::array<vy::cook::ChannelPlane, 4>& out_planes)
{
    if (bytes.size() < k_DdtxHeaderBytes)
    {
        std::fputs("VerityBasisEncoder: input file smaller than DDTX header\n", stderr);
        return false;
    }

    if (std::memcmp(bytes.data(), "DDTX", 4) != 0)
    {
        std::fputs("VerityBasisEncoder: invalid DDTX magic\n", stderr);
        return false;
    }

    const uint32_t width = ReadU32LE(bytes.data(), 4u);
    const uint32_t height = ReadU32LE(bytes.data(), 8u);
    const uint32_t reserved = ReadU32LE(bytes.data(), 12u);

    if (reserved != 0u ||
        width < k_MinDimension ||
        height < k_MinDimension ||
        width > k_MaxDimension ||
        height > k_MaxDimension)
    {
        std::fprintf(stderr,
                     "VerityBasisEncoder: invalid dimensions %ux%u (reserved=%u)\n",
                     width,
                     height,
                     reserved);
        return false;
    }

    const uint64_t expectedPixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const uint64_t expectedBytes = expectedPixels * 4ull;

    if (bytes.size() != (k_DdtxHeaderBytes + expectedBytes))
    {
        std::fputs("VerityBasisEncoder: payload size does not match width*height*4\n", stderr);
        return false;
    }

    vy::cook::ExtractUsedChannelsFromRgba(bytes.subspan(k_DdtxHeaderBytes),
                                          static_cast<int32_t>(width),
                                          static_cast<int32_t>(height),
                                          used_mask,
                                          out_planes);
    return true;
}

int LoadEncodedImageToPlanes(std::span<const uint8_t> bytes,
                             uint32_t used_mask,
                             std::array<vy::cook::ChannelPlane, 4>& out_planes)
{
    const int byteCount = static_cast<int>(bytes.size());

    if (stbi_is_16_bit_from_memory(bytes.data(), byteCount) != 0)
    {
        std::fputs(
            "VerityBasisEncoder: 16-bit PNG images lose precision in 8-bit Basis encoding; use Ktx2R16\n",
            stderr);
        return 8;
    }

    int infoW = 0;
    int infoH = 0;
    int infoChannels = 0;

    if (stbi_info_from_memory(bytes.data(), byteCount, &infoW, &infoH, &infoChannels) == 0)
    {
        std::fputs("VerityBasisEncoder: stb_image failed to parse PNG/JPEG header\n", stderr);
        return 2;
    }

    if (std::cmp_less(infoW, k_MinDimension) ||
        std::cmp_less(infoH, k_MinDimension) ||
        std::cmp_greater(infoW, k_MaxDecodedInputEdge) ||
        std::cmp_greater(infoH, k_MaxDecodedInputEdge))
    {
        std::fprintf(stderr,
                     "VerityBasisEncoder: decoded image dimensions %dx%d out of supported bounds [4, %u]\n",
                     infoW,
                     infoH,
                     k_MaxDecodedInputEdge);
        return 2;
    }

    int decodedW = 0;
    int decodedH = 0;
    int decodedChannels = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes.data(), byteCount, &decodedW, &decodedH, &decodedChannels, 4);

    if (pixels == nullptr)
    {
        std::fputs("VerityBasisEncoder: stb_image failed to decode PNG/JPEG image\n", stderr);
        return 2;
    }

    // Extract only the used channel planes directly from the stb_image buffer before freeing it.
    const size_t pixelBytes = static_cast<size_t>(decodedW) * static_cast<size_t>(decodedH) * 4u;
    vy::cook::ExtractUsedChannelsFromRgba(std::span<const uint8_t>{ pixels, pixelBytes },
                                          decodedW,
                                          decodedH,
                                          used_mask,
                                          out_planes);
    stbi_image_free(pixels);
    return 0;
}

void EnforceNormalXxxy(basisu::image& img) noexcept
{
    const uint32_t width = img.get_width();
    const uint32_t height = img.get_height();

    for (uint32_t y = 0u; y < height; ++y)
    {
        for (uint32_t x = 0u; x < width; ++x)
        {
            basisu::color_rgba& pixel = img(x, y);
            const uint8_t nx = pixel.r;
            const uint8_t ny = pixel.g;
            pixel.r = nx;
            pixel.g = nx;
            pixel.b = nx;
            pixel.a = ny;
        }
    }
}

basisu::vector<basisu::image> BuildNormalMipChain(const basisu::image& level0, bool wrap_mips)
{
    basisu::vector<basisu::image> mips;
    mips.push_back(level0);

    const auto sampleCoord = [](uint32_t coord, uint32_t size, bool wrap) noexcept -> uint32_t
    {
        if (wrap)
        {
            return coord % size;
        }

        return std::min(coord, size - 1u);
    };

    while (mips.back().get_width() > 1u || mips.back().get_height() > 1u)
    {
        const basisu::image& src = mips.back();
        const uint32_t srcW = src.get_width();
        const uint32_t srcH = src.get_height();
        const uint32_t dstW = std::max(1u, srcW / 2u);
        const uint32_t dstH = std::max(1u, srcH / 2u);
        basisu::image dst(dstW, dstH);

        for (uint32_t y = 0u; y < dstH; ++y)
        {
            for (uint32_t x = 0u; x < dstW; ++x)
            {
                float sumX = 0.0f;
                float sumY = 0.0f;
                float sumZ = 0.0f;

                for (uint32_t dy = 0u; dy < 2u; ++dy)
                {
                    const uint32_t sy = sampleCoord((y * 2u) + dy, srcH, wrap_mips);

                    for (uint32_t dx = 0u; dx < 2u; ++dx)
                    {
                        const uint32_t sx = sampleCoord((x * 2u) + dx, srcW, wrap_mips);
                        const basisu::color_rgba& p = src(sx, sy);
                        const float nx = ((static_cast<float>(p.r) / 255.0f) * 2.0f) - 1.0f;
                        const float ny = ((static_cast<float>(p.a) / 255.0f) * 2.0f) - 1.0f;
                        const float nzSq = std::max(0.0f, 1.0f - (nx * nx) - (ny * ny));
                        sumX += nx;
                        sumY += ny;
                        sumZ += std::sqrt(nzSq);
                    }
                }

                const float lenSq = (sumX * sumX) + (sumY * sumY) + (sumZ * sumZ);
                float nx = 0.0f;
                float ny = 0.0f;

                if (lenSq > 1e-8f)
                {
                    const float invLen = 1.0f / std::sqrt(lenSq);
                    nx = sumX * invLen;
                    ny = sumY * invLen;
                }

                const uint8_t encX = vy::cook::QuantizeConstantUnorm8((nx * 0.5f) + 0.5f);
                const uint8_t encY = vy::cook::QuantizeConstantUnorm8((ny * 0.5f) + 0.5f);
                dst(x, y) = basisu::color_rgba(encX, encX, encX, encY);
            }
        }

        mips.push_back(dst);
    }

    return mips;
}
} // namespace
