// Standalone child-process Basis Universal UASTC KTX2 encoder invoked by vy::cook::BasisEncodeKind.
// CLI: VerityBasisEncoder <input.ddtx> <output.ktx2> [--srgb] [--normal] [--wrap] [--pack-level=N] [--threads=N] [--crash]
#include "encoder/basisu_comp.h"
#include "encoder/basisu_enc.h"
#include "transcoder/basisu_transcoder.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
constexpr size_t k_DdtxHeaderBytes = 16;
constexpr uint32_t k_MinDimension = 4u;
constexpr uint32_t k_MaxDimension = 4096u;
constexpr uint32_t k_MaxPackLevel = 4u;
constexpr uint32_t k_MaxThreads = 64u;

struct Options
{
    std::string InputPath;
    std::string OutputPath;
    bool IsSrgb{ false };
    bool IsNormal{ false };
    bool WrapMips{ false };
    bool SimulateCrash{ false };
    uint32_t PackLevel{ 1u };
    uint32_t Threads{ 1u };
};

void TriggerCrash()
{
    std::fputs("VerityBasisEncoder: simulating unhandled crash\n", stderr);
    std::fflush(stderr);
    volatile int* target = nullptr;
    *target = 1;
}

[[nodiscard]] bool ParseUint32(std::string_view text, uint32_t& out_value) noexcept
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

[[nodiscard]] uint32_t ReadU32LE(const uint8_t* data, size_t offset) noexcept
{
    return static_cast<uint32_t>(data[offset]) |
           (static_cast<uint32_t>(data[offset + 1]) << 8u) |
           (static_cast<uint32_t>(data[offset + 2]) << 16u) |
           (static_cast<uint32_t>(data[offset + 3]) << 24u);
}

[[nodiscard]] bool ParseArgs(int argc, char** argv, Options& out_options)
{
    if (argc < 3)
    {
        return false;
    }

    out_options.InputPath = argv[1];
    out_options.OutputPath = argv[2];

    for (int i = 3; i < argc; ++i)
    {
        const std::string_view arg{ argv[i] };

        if (arg == "--srgb")
        {
            out_options.IsSrgb = true;
        }
        else if (arg == "--normal")
        {
            out_options.IsNormal = true;
        }
        else if (arg == "--wrap")
        {
            out_options.WrapMips = true;
        }
        else if (arg == "--crash")
        {
            out_options.SimulateCrash = true;
        }
        else if (arg.starts_with("--pack-level="))
        {
            uint32_t level = 0u;

            if (!ParseUint32(arg.substr(13), level) || level > k_MaxPackLevel)
            {
                std::fputs("VerityBasisEncoder: --pack-level must be in [0, 4]\n", stderr);
                return false;
            }

            out_options.PackLevel = level;
        }
        else if (arg.starts_with("--threads="))
        {
            uint32_t threads = 0u;

            if (!ParseUint32(arg.substr(10), threads) || threads == 0u || threads > k_MaxThreads)
            {
                std::fputs("VerityBasisEncoder: --threads must be in [1, 64]\n", stderr);
                return false;
            }

            out_options.Threads = threads;
        }
        else
        {
            std::fprintf(stderr, "VerityBasisEncoder: unknown argument '%s'\n", argv[i]);
            return false;
        }
    }

    return true;
}

[[nodiscard]] bool LoadDdtxImage(const std::string& path,
                                 uint32_t& out_width,
                                 uint32_t& out_height,
                                 std::vector<uint8_t>& out_rgba)
{
    std::ifstream file{ path, std::ios::binary | std::ios::ate };

    if (!file.is_open())
    {
        std::fprintf(stderr, "VerityBasisEncoder: failed to open input '%s'\n", path.c_str());
        return false;
    }

    const std::streamsize fileSize = file.tellg();

    if (fileSize < static_cast<std::streamsize>(k_DdtxHeaderBytes))
    {
        std::fputs("VerityBasisEncoder: input file smaller than DDTX header\n", stderr);
        return false;
    }

    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(fileSize));

    if (!file.read(reinterpret_cast<char*>(bytes.data()), fileSize))
    {
        std::fputs("VerityBasisEncoder: failed to read input bytes\n", stderr);
        return false;
    }

    if (std::memcmp(bytes.data(), "DDTX", 4) != 0)
    {
        std::fputs("VerityBasisEncoder: invalid DDTX magic\n", stderr);
        return false;
    }

    const uint32_t width = ReadU32LE(bytes.data(), 4);
    const uint32_t height = ReadU32LE(bytes.data(), 8);
    const uint32_t reserved = ReadU32LE(bytes.data(), 12);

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

    if (bytes.size() != k_DdtxHeaderBytes + expectedBytes)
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

[[nodiscard]] uint8_t QuantizeUnorm8(float value) noexcept
{
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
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

[[nodiscard]] basisu::vector<basisu::image> BuildNormalMipChain(const basisu::image& level0, bool wrap_mips)
{
    basisu::vector<basisu::image> mips;
    mips.push_back(level0);

    while (mips.back().get_width() > 1u || mips.back().get_height() > 1u)
    {
        const basisu::image& src = mips.back();
        const uint32_t srcW = src.get_width();
        const uint32_t srcH = src.get_height();
        const uint32_t dstW = std::max(1u, srcW / 2u);
        const uint32_t dstH = std::max(1u, srcH / 2u);
        basisu::image dst(dstW, dstH);

        auto sampleCoord = [](uint32_t coord, uint32_t size, bool wrap) noexcept -> uint32_t
        {
            if (wrap)
            {
                return coord % size;
            }

            return std::min(coord, size - 1u);
        };

        for (uint32_t y = 0u; y < dstH; ++y)
        {
            for (uint32_t x = 0u; x < dstW; ++x)
            {
                float sumX = 0.0f;
                float sumY = 0.0f;
                float sumZ = 0.0f;

                for (uint32_t dy = 0u; dy < 2u; ++dy)
                {
                    const uint32_t sy = sampleCoord(y * 2u + dy, srcH, wrap_mips);

                    for (uint32_t dx = 0u; dx < 2u; ++dx)
                    {
                        const uint32_t sx = sampleCoord(x * 2u + dx, srcW, wrap_mips);
                        const basisu::color_rgba& p = src(sx, sy);
                        const float nx = (static_cast<float>(p.r) / 255.0f) * 2.0f - 1.0f;
                        const float ny = (static_cast<float>(p.a) / 255.0f) * 2.0f - 1.0f;
                        const float nzSq = std::max(0.0f, 1.0f - nx * nx - ny * ny);
                        sumX += nx;
                        sumY += ny;
                        sumZ += std::sqrt(nzSq);
                    }
                }

                const float lenSq = sumX * sumX + sumY * sumY + sumZ * sumZ;
                float nx = 0.0f;
                float ny = 0.0f;

                if (lenSq > 1e-8f)
                {
                    const float invLen = 1.0f / std::sqrt(lenSq);
                    nx = sumX * invLen;
                    ny = sumY * invLen;
                }

                const uint8_t encX = QuantizeUnorm8(nx * 0.5f + 0.5f);
                const uint8_t encY = QuantizeUnorm8(ny * 0.5f + 0.5f);
                dst(x, y) = basisu::color_rgba(encX, encX, encX, encY);
            }
        }

        mips.push_back(std::move(dst));
    }

    return mips;
}
} // namespace

int main(int argc, char** argv)
{
    Options options;

    if (!ParseArgs(argc, argv, options))
    {
        std::fputs(
            "Usage: VerityBasisEncoder <input.ddtx> <output.ktx2> [--srgb] [--normal] [--wrap] [--pack-level=N] [--threads=N] [--crash]\n",
            stderr);
        return 1;
    }

    if (options.SimulateCrash)
    {
        TriggerCrash();
    }

    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;

    if (!LoadDdtxImage(options.InputPath, width, height, rgba))
    {
        return 2;
    }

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
        mipChain.push_back(std::move(baseImage));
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
        std::fprintf(stderr, "VerityBasisEncoder: compression failed with code %d\n", static_cast<int>(status));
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
