#include "YCbCr.hpp"

namespace color
{
    Vec3d RgbToYCbCr(const YCbCrWeights& weights, const Vec3d& rgb_prime) noexcept
    {
        const double kg = 1.0 - weights.Kr - weights.Kb;
        const double luma = weights.Kr * rgb_prime.X + kg * rgb_prime.Y + weights.Kb * rgb_prime.Z;
        const double blueDifference = (rgb_prime.Z - luma) / (2.0 * (1.0 - weights.Kb));
        const double redDifference = (rgb_prime.X - luma) / (2.0 * (1.0 - weights.Kr));

        return Vec3d{ luma, blueDifference, redDifference };
    }

    Vec3d YCbCrToRgb(const YCbCrWeights& weights, const Vec3d& ycbcr) noexcept
    {
        const double kg = 1.0 - weights.Kr - weights.Kb;
        const double red = ycbcr.X + 2.0 * (1.0 - weights.Kr) * ycbcr.Z;
        const double blue = ycbcr.X + 2.0 * (1.0 - weights.Kb) * ycbcr.Y;
        const double green = (ycbcr.X - weights.Kr * red - weights.Kb * blue) / kg;

        return Vec3d{ red, green, blue };
    }

    Vec3d YCbCrToLimitedRange8(const Vec3d& ycbcr) noexcept
    {
        return Vec3d
        {
            LimitedLumaBlack8 + LimitedLumaExcursion8 * ycbcr.X,
            LimitedChromaZero8 + LimitedChromaExcursion8 * ycbcr.Y,
            LimitedChromaZero8 + LimitedChromaExcursion8 * ycbcr.Z,
        };
    }

    Vec3d LimitedRange8ToYCbCr(const Vec3d& codes) noexcept
    {
        return Vec3d
        {
            (codes.X - LimitedLumaBlack8) / LimitedLumaExcursion8,
            (codes.Y - LimitedChromaZero8) / LimitedChromaExcursion8,
            (codes.Z - LimitedChromaZero8) / LimitedChromaExcursion8,
        };
    }
}
