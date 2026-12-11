#pragma once
#ifndef DIAMOND_DOGS_COLOR_PIPE_YCBCR_HPP
#define DIAMOND_DOGS_COLOR_PIPE_YCBCR_HPP
#include "ColorSpaces.hpp"

namespace color
{
    /** @brief The two luma weights of a Y'CbCr matrix. The green weight is 1 - Kr - Kb. */
    struct YCbCrWeights
    {
        double Kr;
        double Kb;
    };

    /** @brief The weights of ITU-R BT.709, Table 3 item 3.2. sRGB content uses them too. */
    inline constexpr YCbCrWeights Bt709Weights{ 0.2126, 0.0722 };

    /** @brief The 8-bit limited range of ITU-R BT.709, Table 3 item 3.4: black is code 16 and white code 235, and the
     *  chroma zero is code 128 with an excursion of 224 codes. */
    inline constexpr double LimitedLumaBlack8 = 16.0;
    inline constexpr double LimitedLumaExcursion8 = 219.0;
    inline constexpr double LimitedChromaZero8 = 128.0;
    inline constexpr double LimitedChromaExcursion8 = 224.0;

    /** @brief Returns (Y', Cb, Cr) of a non-linear R'G'B' value: Y' in [0, 1] and Cb, Cr in [-0.5, 0.5] for an input in
     *  [0, 1]. The input is the signal after the transfer function, not linear light. */
    [[nodiscard]] Vec3d RgbToYCbCr(const YCbCrWeights& weights, const Vec3d& rgb_prime) noexcept;

    /** @brief Returns the R'G'B' value of (Y', Cb, Cr): the inverse of RgbToYCbCr. */
    [[nodiscard]] Vec3d YCbCrToRgb(const YCbCrWeights& weights, const Vec3d& ycbcr) noexcept;

    /** @brief Returns the 8-bit limited range codes of (Y', Cb, Cr), not rounded and not clamped. */
    [[nodiscard]] Vec3d YCbCrToLimitedRange8(const Vec3d& ycbcr) noexcept;

    /** @brief Returns the (Y', Cb, Cr) of 8-bit limited range codes: the inverse of YCbCrToLimitedRange8. */
    [[nodiscard]] Vec3d LimitedRange8ToYCbCr(const Vec3d& codes) noexcept;
}

#endif // !DIAMOND_DOGS_COLOR_PIPE_YCBCR_HPP
