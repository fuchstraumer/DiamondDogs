#include "ColorSpaces.hpp"
#include "YCbCr.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>

// BT.709 Y'CbCr and the 8-bit limited range, against the values that BT.709 Table 3 implies.

namespace
{
    constexpr double k_Tolerance = 1.0e-12;

    void ExpectNear(const color::Vec3d& actual, const color::Vec3d& expected)
    {
        EXPECT_NEAR(actual.X, expected.X, k_Tolerance);
        EXPECT_NEAR(actual.Y, expected.Y, k_Tolerance);
        EXPECT_NEAR(actual.Z, expected.Z, k_Tolerance);
    }
}

TEST(YCbCrTest, WhiteAndBlackHaveNoChroma)
{
    ExpectNear(color::RgbToYCbCr(color::Bt709Weights, color::Vec3d{ 1.0, 1.0, 1.0 }), color::Vec3d{ 1.0, 0.0, 0.0 });
    ExpectNear(color::RgbToYCbCr(color::Bt709Weights, color::Vec3d{ 0.0, 0.0, 0.0 }), color::Vec3d{ 0.0, 0.0, 0.0 });
}

TEST(YCbCrTest, PrimariesReachTheChromaExtremes)
{
    // the blue primary has Cb = +0.5, and the red primary Cr = +0.5
    const color::Vec3d red = color::RgbToYCbCr(color::Bt709Weights, color::Vec3d{ 1.0, 0.0, 0.0 });
    const color::Vec3d blue = color::RgbToYCbCr(color::Bt709Weights, color::Vec3d{ 0.0, 0.0, 1.0 });

    EXPECT_NEAR(red.X, 0.2126, k_Tolerance);
    EXPECT_NEAR(red.Z, 0.5, k_Tolerance);
    EXPECT_NEAR(blue.X, 0.0722, k_Tolerance);
    EXPECT_NEAR(blue.Y, 0.5, k_Tolerance);
}

TEST(YCbCrTest, LimitedRangeCodesOfTheEndpoints)
{
    ExpectNear(color::YCbCrToLimitedRange8(color::Vec3d{ 0.0, 0.0, 0.0 }), color::Vec3d{ 16.0, 128.0, 128.0 });
    ExpectNear(color::YCbCrToLimitedRange8(color::Vec3d{ 1.0, 0.5, -0.5 }), color::Vec3d{ 235.0, 240.0, 16.0 });
}

TEST(YCbCrTest, RoundTripsThroughCodes)
{
    const std::array<color::Vec3d, 4> samples
    {
        color::Vec3d{ 0.25, 0.5, 0.75 },
        color::Vec3d{ 1.0, 0.0, 0.5 },
        color::Vec3d{ 0.0, 1.0, 0.0 },
        color::Vec3d{ 0.9, 0.1, 0.3 },
    };

    for (const color::Vec3d& rgb : samples)
    {
        const color::Vec3d codes = color::YCbCrToLimitedRange8(color::RgbToYCbCr(color::Bt709Weights, rgb));
        const color::Vec3d back = color::YCbCrToRgb(color::Bt709Weights, color::LimitedRange8ToYCbCr(codes));
        ExpectNear(back, rgb);
    }

}
