#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_BASIS_CHANNEL_PACK_HPP
#define DIAMOND_DOGS_VERITY_COOK_BASIS_CHANNEL_PACK_HPP
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy::cook
{
inline constexpr int32_t k_BasisMinDimension = 4;
inline constexpr int32_t k_BasisMaxDimension = 4096;
inline constexpr int32_t k_BasisMaxInputs = 4;

/** @brief Selects which source image or constant value feeds one output channel. */
enum class ChannelPickInput : uint8_t
{
    Invalid = 0,
    A,
    B,
    C,
    D,
    Constant,
};

/** @brief Selects which RGBA lane is read from a source image. */
enum class ChannelPickLane : uint8_t
{
    Invalid = 0,
    R,
    G,
    B,
    A,
};

/** @brief Describes how one output RGBA channel is sourced during packing. */
struct ChannelPick
{
    ChannelPickInput Input{ ChannelPickInput::A };
    ChannelPickLane Channel{ ChannelPickLane::R };
    bool Invert{ false };
    float Constant{ 1.0f };
};

/** @brief Single-channel 8-bit image plane extracted from a decoded input. */
struct ChannelPlane
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
    std::vector<uint8_t> Pixels;
};

/** @brief Error codes returned by pure channel-packing operations. */
enum class ChannelPackError : uint8_t
{
    Invalid = 0,
    Success = 1,
    MissingInput,
    AspectRatioMismatch,
    InvalidDimensions,
    InvalidPick,
};

/** @brief Returns a human-readable string for a ChannelPackError value. */
[[nodiscard]] std::string_view ToString(ChannelPackError error) noexcept;

/** @brief Returns the identity A.R,A.G,A.B,A.A channel wiring. */
[[nodiscard]] constexpr std::array<ChannelPick, 4> MakeIdentityChannelPicks() noexcept
{
    return std::array<ChannelPick, 4>
    {
        ChannelPick{ ChannelPickInput::A, ChannelPickLane::R, false, 1.0f },
        ChannelPick{ ChannelPickInput::A, ChannelPickLane::G, false, 1.0f },
        ChannelPick{ ChannelPickInput::A, ChannelPickLane::B, false, 1.0f },
        ChannelPick{ ChannelPickInput::A, ChannelPickLane::A, false, 1.0f },
    };
}

/** @brief Returns true when picks map input A's R,G,B,A unchanged to output R,G,B,A. */
[[nodiscard]] bool IsIdentityPack(const std::array<ChannelPick, 4>& picks) noexcept;

/** @brief Returns the zero-based input index (0..3) for A..D, or -1 for Constant/Invalid. */
[[nodiscard]] int32_t ChannelPickInputIndex(ChannelPickInput input) noexcept;

/** @brief Returns the zero-based lane index (0..3) for R..A, or -1 for Invalid. */
[[nodiscard]] int32_t ChannelPickLaneIndex(ChannelPickLane lane) noexcept;

/** @brief Returns true when at least one output channel references input_index (0..3). */
[[nodiscard]] bool IsInputUsed(const std::array<ChannelPick, 4>& picks, int32_t input_index) noexcept;

/** @brief Returns a 4-bit mask of lanes (R=1, G=2, B=4, A=8) read from input_index. */
[[nodiscard]] uint32_t InputUsedChannelMask(const std::array<ChannelPick, 4>& picks,
                                            int32_t input_index) noexcept;

/** @brief Returns a 4-bit mask of lanes from input_index that must be downsampled in linear light. */
[[nodiscard]] uint32_t InputSrgbChannelMask(const std::array<ChannelPick, 4>& picks,
                                            int32_t input_index,
                                            bool output_srgb) noexcept;

/** @brief Parses a --pack specification such as "A.R,B.R,!C.G,=1.0" into four picks. */
[[nodiscard]] bool ParsePackSpec(std::string_view text,
                                 std::array<ChannelPick, 4>& out_picks,
                                 std::string_view& out_error) noexcept;

/** @brief Formats four ChannelPick entries as a --pack CLI argument value. */
[[nodiscard]] std::string FormatPackSpec(const std::array<ChannelPick, 4>& picks);

/** @brief Converts a normalized [0, 1] constant value to an 8-bit UNORM byte. */
[[nodiscard]] uint8_t QuantizeConstantUnorm8(float value) noexcept;

/** @brief Converts an sRGB-encoded byte to linear light using IEC 61966-2-1. */
[[nodiscard]] float SrgbByteToLinear(uint8_t value) noexcept;

/** @brief Converts a linear-light float in [0, 1] to an sRGB-encoded byte. */
[[nodiscard]] uint8_t LinearToSrgbByte(float value) noexcept;

/** @brief Returns true when two positive dimensions share the exact same aspect ratio. */
[[nodiscard]] bool AspectRatiosMatch(int32_t width_a,
                                     int32_t height_a,
                                     int32_t width_b,
                                     int32_t height_b) noexcept;

/** @brief Downsamples a single-channel plane by 2x using a box filter, clamping at k_BasisMinDimension. */
void DownsamplePlaneHalfBox(std::span<const uint8_t> src,
                            int32_t src_w,
                            int32_t src_h,
                            bool is_srgb,
                            std::vector<uint8_t>& out_dst,
                            int32_t& out_w,
                            int32_t& out_h);

/** @brief Extracts only the lanes flagged in used_mask from an RGBA8 buffer into out_planes. */
void ExtractUsedChannelsFromRgba(std::span<const uint8_t> rgba,
                                 int32_t width,
                                 int32_t height,
                                 uint32_t used_mask,
                                 std::array<ChannelPlane, 4>& out_planes);

/** @brief Packs up to four extracted input plane sets into one RGBA8 level-0 buffer. */
[[nodiscard]] ChannelPackError PackChannelPlanes(
    const std::array<ChannelPick, 4>& picks,
    const std::array<std::array<const ChannelPlane*, 4>, 4>& planes,
    int32_t& out_width,
    int32_t& out_height,
    std::vector<uint8_t>& out_rgba);
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_BASIS_CHANNEL_PACK_HPP
