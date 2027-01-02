// Standalone child-process Basis Universal UASTC KTX2 encoder invoked by vy::cook::BasisEncodeKind.
// CLI: VerityBasisEncoder <input> <output.ktx2> [--input-format=ddtx|png|jpeg] [--srgb] [--normal]
//                         [--wrap] [--flip-normal-y] [--max-resolution=N] [--pack-level=N]
//                         [--threads=N] [--crash]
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

namespace
{
constexpr size_t k_DdtxHeaderBytes = 16;
constexpr uint32_t k_MinDimension = 4u;
constexpr uint32_t k_MaxDimension = 4096u;
constexpr uint32_t k_MaxDecodedInputEdge = 16384u;
constexpr uint32_t k_MaxPackLevel = 4u;
constexpr uint32_t k_MaxThreads = 64u;
constexpr size_t k_MaxInputFileBytes = 256ull * 1024ull * 1024ull;

enum class InputFormat : uint8_t
{
    Invalid = 0,
    Ddtx = 1,
    Png = 2,
    Jpeg = 3,
};

struct Options
{
    std::string InputPath;
    std::string OutputPath;
    InputFormat Format{ InputFormat::Ddtx };
    bool IsSrgb{ false };
    bool IsNormal{ false };
    bool WrapMips{ false };
    bool FlipNormalY{ false };
    bool SimulateCrash{ false };
    uint32_t MaxResolution{ k_MaxDimension };
    uint32_t PackLevel{ 1u };
    uint32_t Threads{ 1u };
};

void TriggerCrash();
[[nodiscard]] bool ParseUint32(std::string_view text, uint32_t& out_value) noexcept;
[[nodiscard]] uint32_t ReadU32LE(const uint8_t* data, size_t offset) noexcept;
[[nodiscard]] bool ParseInputFormat(std::string_view text, InputFormat& out_format) noexcept;
[[nodiscard]] bool ParseFlagArg(std::string_view arg, Options& out_options);
[[nodiscard]] bool ParseArgs(int argc, char** argv, Options& out_options);
[[nodiscard]] int EncodeAndWriteKtx2(const Options& options,
                                     uint32_t width,
                                     uint32_t height,
                                     std::span<const uint8_t> rgba);
[[nodiscard]] bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out_bytes);
[[nodiscard]] bool LoadDdtxImage(std::span<const uint8_t> bytes,
                                 uint32_t& out_width,
                                 uint32_t& out_height,
                                 std::vector<uint8_t>& out_rgba);
[[nodiscard]] int LoadEncodedImage(std::span<const uint8_t> bytes,
                                   uint32_t& out_width,
                                   uint32_t& out_height,
                                   std::vector<uint8_t>& out_rgba);
[[nodiscard]] uint8_t QuantizeUnorm8(float value) noexcept;
[[nodiscard]] float SrgbByteToLinear(uint8_t value) noexcept;
[[nodiscard]] uint8_t LinearToSrgbByte(float value) noexcept;
void FlipNormalGreenChannel(std::span<uint8_t> rgba) noexcept;
void DownsampleRgbaHalfBox(std::span<const uint8_t> src,
                           uint32_t src_w,
                           uint32_t src_h,
                           bool is_srgb,
                           std::vector<uint8_t>& out_dst,
                           uint32_t& out_w,
                           uint32_t& out_h);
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
            "[--srgb] [--normal] [--wrap] [--flip-normal-y] [--max-resolution=N] "
            "[--pack-level=N] [--threads=N] [--crash]\n",
            stderr);
        return 1;
    }

    if (options.SimulateCrash)
    {
        TriggerCrash();
    }

    std::vector<uint8_t> fileBytes;

    if (!ReadFileBytes(options.InputPath, fileBytes))
    {
        return 2;
    }

    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;

    if (options.Format == InputFormat::Ddtx)
    {
        if (!LoadDdtxImage(fileBytes, width, height, rgba))
        {
            return 2;
        }
    }
    else
    {
        const int decodeCode = LoadEncodedImage(fileBytes, width, height, rgba);

        if (decodeCode != 0)
        {
            return decodeCode;
        }
    }

    if (options.FlipNormalY)
    {
        FlipNormalGreenChannel(rgba);
    }

    while ((width > options.MaxResolution || height > options.MaxResolution) &&
           width > k_MinDimension &&
           height > k_MinDimension)
    {
        std::vector<uint8_t> nextRgba;
        uint32_t nextW = 0u;
        uint32_t nextH = 0u;
        DownsampleRgbaHalfBox(rgba, width, height, options.IsSrgb, nextRgba, nextW, nextH);
        rgba = std::move(nextRgba);
        width = nextW;
        height = nextH;
    }

    if (width > k_MaxDimension || height > k_MaxDimension)
    {
        std::fprintf(stderr,
                     "VerityBasisEncoder: image dimensions %ux%u exceed maximum %u\n",
                     width,
                     height,
                     k_MaxDimension);
        return 2;
    }

    return EncodeAndWriteKtx2(options, width, height, rgba);
}

namespace
{
void TriggerCrash()
{
    std::fputs("VerityBasisEncoder: simulating unhandled crash\n", stderr);
    std::fflush(stderr);
#if defined(__clang__)
    __builtin_trap();
#else
    volatile int* target = nullptr;
    *target = 1;
#endif
}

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

    if (arg == "--flip-normal-y")
    {
        out_options.FlipNormalY = true;
        return true;
    }

    if (arg == "--crash")
    {
        out_options.SimulateCrash = true;
        return true;
    }

    if (arg.starts_with("--input-format="))
    {
        if (!ParseInputFormat(arg.substr(15), out_options.Format))
        {
            std::fputs("VerityBasisEncoder: --input-format must be ddtx, png, or jpeg\n", stderr);
            return false;
        }

        return true;
    }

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

    std::fprintf(stderr, "VerityBasisEncoder: unknown argument '%.*s'\n", static_cast<int>(arg.size()), arg.data());
    return false;
}

bool ParseArgs(int argc, char** argv, Options& out_options)
{
    if (argc < 3)
    {
        return false;
    }

    out_options.InputPath = argv[1];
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

int EncodeAndWriteKtx2(const Options& options,
                       uint32_t width,
                       uint32_t height,
                       std::span<const uint8_t> rgba)
{
    basisu::image baseImage(width, height);
    std::memcpy(baseImage.get_ptr(), rgba.data(), rgba.size());

    basisu::vector<basisu::image> mipChain;

    if (options.IsNormal)
    {
        EnforceNormalXxxy(baseImage);
        mipChain = BuildNormalMipChain(baseImage, options.WrapMips);
    }
    else
    {
        mipChain.push_back(baseImage);
    }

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
    compParams.m_source_images[0] = mipChain[0];

    if (mipChain.size() > 1u)
    {
        compParams.m_mip_gen = false;
        compParams.m_source_mipmap_images.resize(1);
        compParams.m_source_mipmap_images[0].resize(mipChain.size() - 1u);

        for (uint32_t i = 1u; i < mipChain.size(); ++i)
        {
            compParams.m_source_mipmap_images[0][i - 1u] = mipChain[i];
        }
    }
    else
    {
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

bool LoadDdtxImage(std::span<const uint8_t> bytes,
                   uint32_t& out_width,
                   uint32_t& out_height,
                   std::vector<uint8_t>& out_rgba)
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

    out_width = width;
    out_height = height;
    out_rgba.resize(static_cast<size_t>(expectedBytes));
    std::memcpy(out_rgba.data(), bytes.data() + k_DdtxHeaderBytes, out_rgba.size());
    return true;
}

int LoadEncodedImage(std::span<const uint8_t> bytes,
                     uint32_t& out_width,
                     uint32_t& out_height,
                     std::vector<uint8_t>& out_rgba)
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

    out_width = static_cast<uint32_t>(decodedW);
    out_height = static_cast<uint32_t>(decodedH);
    const size_t pixelBytes = static_cast<size_t>(out_width) * static_cast<size_t>(out_height) * 4u;
    out_rgba.resize(pixelBytes);
    std::memcpy(out_rgba.data(), pixels, pixelBytes);
    stbi_image_free(pixels);
    return 0;
}

uint8_t QuantizeUnorm8(float value) noexcept
{
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

float SrgbByteToLinear(uint8_t value) noexcept
{
    static const std::array<float, 256> lut = []() noexcept -> std::array<float, 256>
    {
        std::array<float, 256> table{};

        for (size_t i = 0u; i < table.size(); ++i)
        {
            const float s = static_cast<float>(i) / 255.0f;

            if (s <= 0.04045f)
            {
                table[i] = s / 12.92f;
            }
            else
            {
                table[i] = std::pow((s + 0.055f) / 1.055f, 2.4f);
            }
        }

        return table;
    }();
    return lut[value];
}

uint8_t LinearToSrgbByte(float value) noexcept
{
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    const float encoded = (clamped <= 0.0031308f)
                              ? (clamped * 12.92f)
                              : ((1.055f * std::pow(clamped, 1.0f / 2.4f)) - 0.055f);
    return QuantizeUnorm8(encoded);
}

void FlipNormalGreenChannel(std::span<uint8_t> rgba) noexcept
{
    for (size_t i = 1u; i < rgba.size(); i += 4u)
    {
        rgba[i] = static_cast<uint8_t>(255u - rgba[i]);
    }
}

void DownsampleRgbaHalfBox(std::span<const uint8_t> src,
                           uint32_t src_w,
                           uint32_t src_h,
                           bool is_srgb,
                           std::vector<uint8_t>& out_dst,
                           uint32_t& out_w,
                           uint32_t& out_h)
{
    out_w = std::max(k_MinDimension, src_w / 2u);
    out_h = std::max(k_MinDimension, src_h / 2u);
    out_dst.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u);

    for (uint32_t y = 0u; y < out_h; ++y)
    {
        const uint32_t sy0 = std::min(y * 2u, src_h - 1u);
        const uint32_t sy1 = std::min((y * 2u) + 1u, src_h - 1u);

        for (uint32_t x = 0u; x < out_w; ++x)
        {
            const uint32_t sx0 = std::min(x * 2u, src_w - 1u);
            const uint32_t sx1 = std::min((x * 2u) + 1u, src_w - 1u);

            const size_t i00 = (static_cast<size_t>((sy0 * src_w) + sx0)) * 4u;
            const size_t i10 = (static_cast<size_t>((sy0 * src_w) + sx1)) * 4u;
            const size_t i01 = (static_cast<size_t>((sy1 * src_w) + sx0)) * 4u;
            const size_t i11 = (static_cast<size_t>((sy1 * src_w) + sx1)) * 4u;
            const size_t dst = (static_cast<size_t>((y * out_w) + x)) * 4u;

            for (size_t c = 0u; c < 3u; ++c)
            {
                if (is_srgb)
                {
                    const float avgLinear =
                        0.25f * (SrgbByteToLinear(src[i00 + c]) +
                                 SrgbByteToLinear(src[i10 + c]) +
                                 SrgbByteToLinear(src[i01 + c]) +
                                 SrgbByteToLinear(src[i11 + c]));
                    out_dst[dst + c] = LinearToSrgbByte(avgLinear);
                }
                else
                {
                    const uint32_t sum = static_cast<uint32_t>(src[i00 + c]) +
                                         static_cast<uint32_t>(src[i10 + c]) +
                                         static_cast<uint32_t>(src[i01 + c]) +
                                         static_cast<uint32_t>(src[i11 + c]) + 2u;
                    out_dst[dst + c] = static_cast<uint8_t>(sum / 4u);
                }
            }

            const uint32_t alphaSum = static_cast<uint32_t>(src[i00 + 3u]) +
                                      static_cast<uint32_t>(src[i10 + 3u]) +
                                      static_cast<uint32_t>(src[i01 + 3u]) +
                                      static_cast<uint32_t>(src[i11 + 3u]) + 2u;
            out_dst[dst + 3u] = static_cast<uint8_t>(alphaSum / 4u);
        }
    }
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

                const uint8_t encX = QuantizeUnorm8((nx * 0.5f) + 0.5f);
                const uint8_t encY = QuantizeUnorm8((ny * 0.5f) + 0.5f);
                dst(x, y) = basisu::color_rgba(encX, encX, encX, encY);
            }
        }

        mips.push_back(dst);
    }

    return mips;
}
} // namespace
