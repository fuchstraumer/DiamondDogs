#include "verity/cook/BasisChannelPack.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
[[nodiscard]] vy::cook::ChannelPickInput ParseInputLetter(char letter) noexcept;
[[nodiscard]] vy::cook::ChannelPickLane ParseLaneLetter(char letter) noexcept;
[[nodiscard]] char InputLetter(vy::cook::ChannelPickInput input) noexcept;
[[nodiscard]] char LaneLetter(vy::cook::ChannelPickLane lane) noexcept;
[[nodiscard]] bool ParseSinglePick(std::string_view token,
                                   vy::cook::ChannelPick& out_pick,
                                   std::string_view& out_error) noexcept;
[[nodiscard]] uint8_t SamplePlaneBilinear(const vy::cook::ChannelPlane& plane,
                                          int32_t dst_x,
                                          int32_t dst_y,
                                          int32_t dst_w,
                                          int32_t dst_h) noexcept;
[[nodiscard]] vy::cook::ChannelPackError ResolvePackOutputSize(
    const std::array<vy::cook::ChannelPick, 4>& picks,
    const std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4>& planes,
    int32_t& out_width,
    int32_t& out_height) noexcept;
void WritePackedChannel(const vy::cook::ChannelPick& pick,
                        size_t out_channel,
                        const std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4>& planes,
                        int32_t out_width,
                        int32_t out_height,
                        std::span<uint8_t> out_rgba) noexcept;
} // namespace

namespace vy::cook
{
std::string_view ToString(ChannelPackError error) noexcept
{
    switch (error)
    {
    case ChannelPackError::Invalid:
        return "Invalid";
    case ChannelPackError::Success:
        return "Success";
    case ChannelPackError::MissingInput:
        return "MissingInput";
    case ChannelPackError::AspectRatioMismatch:
        return "AspectRatioMismatch";
    case ChannelPackError::InvalidDimensions:
        return "InvalidDimensions";
    case ChannelPackError::InvalidPick:
        return "InvalidPick";
    }

    return "Invalid";
}

bool IsIdentityPack(const std::array<ChannelPick, 4>& picks) noexcept
{
    const std::array<ChannelPick, 4> identity = MakeIdentityChannelPicks();

    for (size_t i = 0u; i < 4u; ++i)
    {
        if (picks[i].Input != identity[i].Input ||
            picks[i].Channel != identity[i].Channel ||
            picks[i].Invert != identity[i].Invert)
        {
            return false;
        }
    }

    return true;
}

int32_t ChannelPickInputIndex(ChannelPickInput input) noexcept
{
    switch (input)
    {
    case ChannelPickInput::A:
        return 0;
    case ChannelPickInput::B:
        return 1;
    case ChannelPickInput::C:
        return 2;
    case ChannelPickInput::D:
        return 3;
    default:
        return -1;
    }
}

int32_t ChannelPickLaneIndex(ChannelPickLane lane) noexcept
{
    switch (lane)
    {
    case ChannelPickLane::R:
        return 0;
    case ChannelPickLane::G:
        return 1;
    case ChannelPickLane::B:
        return 2;
    case ChannelPickLane::A:
        return 3;
    default:
        return -1;
    }
}

bool IsInputUsed(const std::array<ChannelPick, 4>& picks, int32_t input_index) noexcept
{
    for (const ChannelPick& pick : picks)
    {
        if (ChannelPickInputIndex(pick.Input) == input_index)
        {
            return true;
        }
    }

    return false;
}

uint32_t InputUsedChannelMask(const std::array<ChannelPick, 4>& picks, int32_t input_index) noexcept
{
    uint32_t mask = 0u;

    for (const ChannelPick& pick : picks)
    {
        if (ChannelPickInputIndex(pick.Input) != input_index)
        {
            continue;
        }

        const int32_t lane = ChannelPickLaneIndex(pick.Channel);

        if (lane >= 0)
        {
            mask |= (1u << static_cast<uint32_t>(lane));
        }
    }

    return mask;
}

uint32_t InputSrgbChannelMask(const std::array<ChannelPick, 4>& picks,
                              int32_t input_index,
                              bool output_srgb) noexcept
{
    if (!output_srgb)
    {
        return 0u;
    }

    uint32_t mask = 0u;

    // Only output R, G, and B are averaged in linear light; output A stays linear.
    for (int32_t outChannel = 0; outChannel < 3; ++outChannel)
    {
        const ChannelPick& pick = picks[static_cast<size_t>(outChannel)];

        if (ChannelPickInputIndex(pick.Input) != input_index)
        {
            continue;
        }

        const int32_t lane = ChannelPickLaneIndex(pick.Channel);

        if (lane >= 0)
        {
            mask |= (1u << static_cast<uint32_t>(lane));
        }
    }

    return mask;
}

bool ParsePackSpec(std::string_view text,
                   std::array<ChannelPick, 4>& out_picks,
                   std::string_view& out_error) noexcept
{
    std::array<ChannelPick, 4> parsed{};
    size_t start = 0u;

    for (size_t i = 0u; i < 4u; ++i)
    {
        const size_t comma = text.find(',', start);

        if (i < 3u && comma == std::string_view::npos)
        {
            out_error = "--pack requires exactly 4 comma-separated channel picks";
            return false;
        }

        if (i == 3u && comma != std::string_view::npos)
        {
            out_error = "--pack requires exactly 4 comma-separated channel picks";
            return false;
        }

        const std::string_view token = (comma == std::string_view::npos)
                                           ? text.substr(start)
                                           : text.substr(start, comma - start);

        if (!ParseSinglePick(token, parsed[i], out_error))
        {
            return false;
        }

        start = (comma == std::string_view::npos) ? text.size() : (comma + 1u);
    }

    out_picks = parsed;
    out_error = {};
    return true;
}

std::string FormatPackSpec(const std::array<ChannelPick, 4>& picks)
{
    std::string result;
    result.reserve(32u);

    for (size_t i = 0u; i < 4u; ++i)
    {
        if (i > 0u)
        {
            result.push_back(',');
        }

        const ChannelPick& pick = picks[i];

        if (pick.Input == ChannelPickInput::Constant)
        {
            std::array<char, 32> buf{};
            const std::to_chars_result conv =
                std::to_chars(buf.data(), buf.data() + buf.size(), pick.Constant);
            result.push_back('=');
            result.append(buf.data(), static_cast<size_t>(conv.ptr - buf.data()));
            continue;
        }

        if (pick.Invert)
        {
            result.push_back('!');
        }

        result.push_back(InputLetter(pick.Input));
        result.push_back('.');
        result.push_back(LaneLetter(pick.Channel));
    }

    return result;
}

uint8_t QuantizeConstantUnorm8(float value) noexcept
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
    return QuantizeConstantUnorm8(encoded);
}

bool AspectRatiosMatch(int32_t width_a,
                       int32_t height_a,
                       int32_t width_b,
                       int32_t height_b) noexcept
{
    if (width_a <= 0 || height_a <= 0 || width_b <= 0 || height_b <= 0)
    {
        return false;
    }

    const int64_t lhs = static_cast<int64_t>(width_a) * static_cast<int64_t>(height_b);
    const int64_t rhs = static_cast<int64_t>(width_b) * static_cast<int64_t>(height_a);
    return lhs == rhs;
}

void DownsamplePlaneHalfBox(std::span<const uint8_t> src,
                            int32_t src_w,
                            int32_t src_h,
                            bool is_srgb,
                            std::vector<uint8_t>& out_dst,
                            int32_t& out_w,
                            int32_t& out_h)
{
    out_w = std::max(k_BasisMinDimension, src_w / 2);
    out_h = std::max(k_BasisMinDimension, src_h / 2);
    out_dst.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h));

    for (int32_t y = 0; y < out_h; ++y)
    {
        const int32_t sy0 = std::min(y * 2, src_h - 1);
        const int32_t sy1 = std::min((y * 2) + 1, src_h - 1);

        for (int32_t x = 0; x < out_w; ++x)
        {
            const int32_t sx0 = std::min(x * 2, src_w - 1);
            const int32_t sx1 = std::min((x * 2) + 1, src_w - 1);

            const size_t srcWidth = static_cast<size_t>(src_w);
            const size_t i00 = (static_cast<size_t>(sy0) * srcWidth) + static_cast<size_t>(sx0);
            const size_t i10 = (static_cast<size_t>(sy0) * srcWidth) + static_cast<size_t>(sx1);
            const size_t i01 = (static_cast<size_t>(sy1) * srcWidth) + static_cast<size_t>(sx0);
            const size_t i11 = (static_cast<size_t>(sy1) * srcWidth) + static_cast<size_t>(sx1);
            const size_t dst = (static_cast<size_t>(y) * static_cast<size_t>(out_w)) + static_cast<size_t>(x);

            if (is_srgb)
            {
                const float avgLinear = 0.25f * (SrgbByteToLinear(src[i00]) +
                                                 SrgbByteToLinear(src[i10]) +
                                                 SrgbByteToLinear(src[i01]) +
                                                 SrgbByteToLinear(src[i11]));
                out_dst[dst] = LinearToSrgbByte(avgLinear);
            }
            else
            {
                const uint32_t sum = static_cast<uint32_t>(src[i00]) +
                                     static_cast<uint32_t>(src[i10]) +
                                     static_cast<uint32_t>(src[i01]) +
                                     static_cast<uint32_t>(src[i11]) + 2u;
                out_dst[dst] = static_cast<uint8_t>(sum / 4u);
            }
        }
    }
}

void ExtractUsedChannelsFromRgba(std::span<const uint8_t> rgba,
                                 int32_t width,
                                 int32_t height,
                                 uint32_t used_mask,
                                 std::array<ChannelPlane, 4>& out_planes)
{
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);

    for (size_t c = 0u; c < 4u; ++c)
    {
        if ((used_mask & (1u << static_cast<uint32_t>(c))) == 0u)
        {
            out_planes[c] = {};
            continue;
        }

        out_planes[c].Width = width;
        out_planes[c].Height = height;
        out_planes[c].Pixels.resize(pixelCount);
    }

    for (size_t p = 0u; p < pixelCount; ++p)
    {
        const size_t base = p * 4u;

        for (size_t c = 0u; c < 4u; ++c)
        {
            if ((used_mask & (1u << static_cast<uint32_t>(c))) != 0u)
            {
                out_planes[c].Pixels[p] = rgba[base + c];
            }
        }
    }
}

ChannelPackError PackChannelPlanes(
    const std::array<ChannelPick, 4>& picks,
    const std::array<std::array<const ChannelPlane*, 4>, 4>& planes,
    int32_t& out_width,
    int32_t& out_height,
    std::vector<uint8_t>& out_rgba)
{
    out_width = 0;
    out_height = 0;
    out_rgba.clear();

    const ChannelPackError sizeError = ResolvePackOutputSize(picks, planes, out_width, out_height);

    if (sizeError != ChannelPackError::Success)
    {
        return sizeError;
    }

    const size_t pixelCount = static_cast<size_t>(out_width) * static_cast<size_t>(out_height);
    out_rgba.resize(pixelCount * 4u);

    for (size_t outChannel = 0u; outChannel < 4u; ++outChannel)
    {
        WritePackedChannel(picks[outChannel], outChannel, planes, out_width, out_height, out_rgba);
    }

    return ChannelPackError::Success;
}
} // namespace vy::cook

namespace
{
vy::cook::ChannelPickInput ParseInputLetter(char letter) noexcept
{
    switch (letter)
    {
    case 'A':
        return vy::cook::ChannelPickInput::A;
    case 'B':
        return vy::cook::ChannelPickInput::B;
    case 'C':
        return vy::cook::ChannelPickInput::C;
    case 'D':
        return vy::cook::ChannelPickInput::D;
    default:
        return vy::cook::ChannelPickInput::Invalid;
    }
}

vy::cook::ChannelPickLane ParseLaneLetter(char letter) noexcept
{
    switch (letter)
    {
    case 'R':
        return vy::cook::ChannelPickLane::R;
    case 'G':
        return vy::cook::ChannelPickLane::G;
    case 'B':
        return vy::cook::ChannelPickLane::B;
    case 'A':
        return vy::cook::ChannelPickLane::A;
    default:
        return vy::cook::ChannelPickLane::Invalid;
    }
}

char InputLetter(vy::cook::ChannelPickInput input) noexcept
{
    switch (input)
    {
    case vy::cook::ChannelPickInput::A:
        return 'A';
    case vy::cook::ChannelPickInput::B:
        return 'B';
    case vy::cook::ChannelPickInput::C:
        return 'C';
    case vy::cook::ChannelPickInput::D:
        return 'D';
    default:
        return '?';
    }
}

char LaneLetter(vy::cook::ChannelPickLane lane) noexcept
{
    switch (lane)
    {
    case vy::cook::ChannelPickLane::R:
        return 'R';
    case vy::cook::ChannelPickLane::G:
        return 'G';
    case vy::cook::ChannelPickLane::B:
        return 'B';
    case vy::cook::ChannelPickLane::A:
        return 'A';
    default:
        return '?';
    }
}

bool ParseSinglePick(std::string_view token,
                     vy::cook::ChannelPick& out_pick,
                     std::string_view& out_error) noexcept
{
    if (token.empty())
    {
        out_error = "--pack contains an empty channel pick";
        return false;
    }

    if (token.front() == '=')
    {
        const std::string_view numText = token.substr(1u);

        if (numText.empty())
        {
            out_error = "--pack constant pick is missing a numeric value";
            return false;
        }

        float parsed = 0.0f;
        const std::from_chars_result conv =
            std::from_chars(numText.data(), numText.data() + numText.size(), parsed);

        if (conv.ec != std::errc{} ||
            conv.ptr != (numText.data() + numText.size()) ||
            !std::isfinite(parsed) ||
            parsed < 0.0f ||
            parsed > 1.0f)
        {
            out_error = "--pack constant value must be a finite number in [0, 1]";
            return false;
        }

        out_pick = vy::cook::ChannelPick
        {
            .Input = vy::cook::ChannelPickInput::Constant,
            .Channel = vy::cook::ChannelPickLane::Invalid,
            .Invert = false,
            .Constant = parsed,
        };
        return true;
    }

    bool invert = false;

    if (token.front() == '!')
    {
        invert = true;
        token.remove_prefix(1u);
    }

    if (token.size() != 3u || token[1u] != '.')
    {
        out_error = "--pack entry must have the form [!]A.R or =<0..1>";
        return false;
    }

    const vy::cook::ChannelPickInput input = ParseInputLetter(token[0u]);
    const vy::cook::ChannelPickLane lane = ParseLaneLetter(token[2u]);

    if (input == vy::cook::ChannelPickInput::Invalid || lane == vy::cook::ChannelPickLane::Invalid)
    {
        out_error = "--pack entry must use input A/B/C/D and channel R/G/B/A";
        return false;
    }

    out_pick = vy::cook::ChannelPick
    {
        .Input = input,
        .Channel = lane,
        .Invert = invert,
        .Constant = 1.0f,
    };
    return true;
}

uint8_t SamplePlaneBilinear(const vy::cook::ChannelPlane& plane,
                            int32_t dst_x,
                            int32_t dst_y,
                            int32_t dst_w,
                            int32_t dst_h) noexcept
{
    const float srcW = static_cast<float>(plane.Width);
    const float srcH = static_cast<float>(plane.Height);
    const float u = ((static_cast<float>(dst_x) + 0.5f) * (srcW / static_cast<float>(dst_w))) - 0.5f;
    const float v = ((static_cast<float>(dst_y) + 0.5f) * (srcH / static_cast<float>(dst_h))) - 0.5f;

    const float clampedU = std::clamp(u, 0.0f, srcW - 1.0f);
    const float clampedV = std::clamp(v, 0.0f, srcH - 1.0f);

    const int32_t x0 = static_cast<int32_t>(std::floor(clampedU));
    const int32_t y0 = static_cast<int32_t>(std::floor(clampedV));
    const int32_t x1 = std::min(x0 + 1, plane.Width - 1);
    const int32_t y1 = std::min(y0 + 1, plane.Height - 1);

    const float fx = clampedU - static_cast<float>(x0);
    const float fy = clampedV - static_cast<float>(y0);

    const size_t planeWidth = static_cast<size_t>(plane.Width);
    const float p00 = static_cast<float>(plane.Pixels[(static_cast<size_t>(y0) * planeWidth) + static_cast<size_t>(x0)]);
    const float p10 = static_cast<float>(plane.Pixels[(static_cast<size_t>(y0) * planeWidth) + static_cast<size_t>(x1)]);
    const float p01 = static_cast<float>(plane.Pixels[(static_cast<size_t>(y1) * planeWidth) + static_cast<size_t>(x0)]);
    const float p11 = static_cast<float>(plane.Pixels[(static_cast<size_t>(y1) * planeWidth) + static_cast<size_t>(x1)]);

    const float top = p00 + ((p10 - p00) * fx);
    const float bot = p01 + ((p11 - p01) * fx);
    const float value = top + ((bot - top) * fy);
    return static_cast<uint8_t>(std::clamp(std::lround(value), 0l, 255l));
}

vy::cook::ChannelPackError ResolvePackOutputSize(
    const std::array<vy::cook::ChannelPick, 4>& picks,
    const std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4>& planes,
    int32_t& out_width,
    int32_t& out_height) noexcept
{
    for (const vy::cook::ChannelPick& pick : picks)
    {
        if (pick.Input == vy::cook::ChannelPickInput::Constant)
        {
            if (!std::isfinite(pick.Constant) || pick.Constant < 0.0f || pick.Constant > 1.0f)
            {
                return vy::cook::ChannelPackError::InvalidPick;
            }

            continue;
        }

        const int32_t inputIdx = vy::cook::ChannelPickInputIndex(pick.Input);
        const int32_t laneIdx = vy::cook::ChannelPickLaneIndex(pick.Channel);

        if (inputIdx < 0 || laneIdx < 0)
        {
            return vy::cook::ChannelPackError::InvalidPick;
        }

        const vy::cook::ChannelPlane* plane =
            planes[static_cast<size_t>(inputIdx)][static_cast<size_t>(laneIdx)];

        if (plane == nullptr)
        {
            return vy::cook::ChannelPackError::MissingInput;
        }

        const size_t expectedPixels =
            static_cast<size_t>(plane->Width) * static_cast<size_t>(plane->Height);

        if (plane->Width <= 0 || plane->Height <= 0 || plane->Pixels.size() != expectedPixels)
        {
            return vy::cook::ChannelPackError::InvalidDimensions;
        }

        if (out_width > 0 && !vy::cook::AspectRatiosMatch(out_width, out_height, plane->Width, plane->Height))
        {
            return vy::cook::ChannelPackError::AspectRatioMismatch;
        }

        if (plane->Width > out_width || plane->Height > out_height)
        {
            out_width = plane->Width;
            out_height = plane->Height;
        }
    }

    return (out_width > 0 && out_height > 0)
               ? vy::cook::ChannelPackError::Success
               : vy::cook::ChannelPackError::MissingInput;
}

void WritePackedChannel(const vy::cook::ChannelPick& pick,
                        size_t out_channel,
                        const std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4>& planes,
                        int32_t out_width,
                        int32_t out_height,
                        std::span<uint8_t> out_rgba) noexcept
{
    const size_t pixelCount = static_cast<size_t>(out_width) * static_cast<size_t>(out_height);

    if (pick.Input == vy::cook::ChannelPickInput::Constant)
    {
        const uint8_t value = vy::cook::QuantizeConstantUnorm8(pick.Constant);

        for (size_t p = 0u; p < pixelCount; ++p)
        {
            out_rgba[(p * 4u) + out_channel] = value;
        }

        return;
    }

    const int32_t inputIdx = vy::cook::ChannelPickInputIndex(pick.Input);
    const int32_t laneIdx = vy::cook::ChannelPickLaneIndex(pick.Channel);
    const vy::cook::ChannelPlane& plane =
        *planes[static_cast<size_t>(inputIdx)][static_cast<size_t>(laneIdx)];

    if (plane.Width == out_width && plane.Height == out_height)
    {
        for (size_t p = 0u; p < pixelCount; ++p)
        {
            const uint8_t raw = plane.Pixels[p];
            out_rgba[(p * 4u) + out_channel] = pick.Invert ? static_cast<uint8_t>(255u - raw) : raw;
        }

        return;
    }

    for (int32_t y = 0; y < out_height; ++y)
    {
        const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(out_width);

        for (int32_t x = 0; x < out_width; ++x)
        {
            const uint8_t sampled = SamplePlaneBilinear(plane, x, y, out_width, out_height);
            out_rgba[((rowBase + static_cast<size_t>(x)) * 4u) + out_channel] =
                pick.Invert ? static_cast<uint8_t>(255u - sampled) : sampled;
        }
    }
}
} // namespace
