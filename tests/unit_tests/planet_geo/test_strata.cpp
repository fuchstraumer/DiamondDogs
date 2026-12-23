#include "geo/Strata.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace
{
    constexpr double k_Wavelength_m = 2000.0;
    constexpr double k_DerivativeStep_m = 0.01;

    // no folds, no tilt, no warp, no faults: the datum is flat at 100 m
    [[nodiscard]] geo::StrataParams FlatParams();

    // three layers of 10, 20 and 30 m; a basement 100 m below the datum
    [[nodiscard]] geo::StrataStack ThreeLayers();

    // the slope of the datum across the fold axis at `across` (m), by a central difference
    [[nodiscard]] double SlopeAcross(const geo::StrataParams& params, double across);
}

TEST(Strata, NoiseIsZeroOnTheLatticeAndBounded)
{
    double largest = 0.0;

    for (int32_t i = -20; i <= 20; ++i)
    {
        EXPECT_EQ(geo::StrataNoise(static_cast<double>(i), static_cast<double>(-i), 7u), 0.0);

        for (int32_t j = 0; j < 40; ++j)
        {
            const double value = geo::StrataNoise((static_cast<double>(i) * 0.37) + 0.11, static_cast<double>(j) * 0.29, 7u);
            largest = std::max(largest, std::abs(value));
        }
    }

    EXPECT_LE(largest, 1.0);
    EXPECT_GT(largest, 0.3);
}

TEST(Strata, NoiseIsContinuousAcrossCells)
{
    const double below = geo::StrataNoise(2.9999999, 0.4, 3u);
    const double above = geo::StrataNoise(3.0000001, 0.4, 3u);
    EXPECT_NEAR(below, above, 1.0e-6);
}

TEST(Strata, FlatDatumGivesDepthBelowIt)
{
    const geo::StrataParams params = FlatParams();
    const geo::StrataStack stack = ThreeLayers();
    const geo::StrataSample sample = geo::EvaluateStrata(params, stack, { 1234.0, -5678.0 }, 40.0);

    EXPECT_DOUBLE_EQ(sample.DatumElevation_m, 100.0);
    EXPECT_DOUBLE_EQ(sample.Depth_m, 60.0);
    EXPECT_TRUE(std::isinf(sample.FaultDistance_m));
}

TEST(Strata, DipTiltsTheDatum)
{
    geo::StrataParams params = FlatParams();
    params.Dip = { 0.02, -0.01 };
    const geo::StrataSample sample = geo::EvaluateStrata(params, ThreeLayers(), { 1000.0, 3000.0 }, 0.0);

    EXPECT_NEAR(sample.DatumElevation_m, 100.0 + 20.0 - 30.0, 1.0e-9);
}

TEST(Strata, LayersRepeatAndTheBasementIsBelow)
{
    const geo::StrataParams params = FlatParams();
    const geo::StrataStack stack = ThreeLayers();
    const auto layerAtDepth = [&params, &stack](double depth) { return geo::EvaluateStrata(params, stack, { 0.0, 0.0 }, 100.0 - depth).Layer; };

    EXPECT_EQ(layerAtDepth(5.0), 0u);
    EXPECT_EQ(layerAtDepth(15.0), 1u);
    EXPECT_EQ(layerAtDepth(45.0), 2u);
    EXPECT_EQ(layerAtDepth(65.0), 0u);
    EXPECT_EQ(layerAtDepth(-5.0), 2u);
    EXPECT_EQ(layerAtDepth(120.0), 3u);
    EXPECT_EQ(&geo::StrataLayerAt(stack, 3u), &stack.Basement);

    const geo::StrataSample sample = geo::EvaluateStrata(params, stack, { 0.0, 0.0 }, 100.0 - 14.0);
    EXPECT_NEAR(sample.ContactDistance_m, 4.0, 1.0e-9);
}

TEST(Strata, SineLimbDipIsTheArcCosineOfShortening)
{
    geo::StrataParams params = FlatParams();
    params.Shortening = 0.5;

    // the steepest point of a sine fold is where the angle is 0
    const double expected = std::tan(std::acos(0.5));
    EXPECT_NEAR(SlopeAcross(params, 0.0), expected, 1.0e-6);
}

TEST(Strata, ChevronLimbsAreStraight)
{
    geo::StrataParams params = FlatParams();
    params.Shortening = 0.8;
    params.Sharpness = 1.0;
    const double expected = std::tan(std::acos(0.8));

    // between the hinges, at 1/16 and 3/16 of a wavelength from the zero crossing, the slope is the same
    EXPECT_NEAR(SlopeAcross(params, k_Wavelength_m / 16.0), expected, 1.0e-5);
    EXPECT_NEAR(SlopeAcross(params, 3.0 * k_Wavelength_m / 16.0), expected, 1.0e-5);
}

TEST(Strata, FoldsDoNotChangeAlongTheAxis)
{
    geo::StrataParams params = FlatParams();
    params.Shortening = 0.6;
    params.FoldAxis = { 0.6, 0.8 };
    const geo::StrataStack stack = ThreeLayers();
    const geo::StrataSample start = geo::EvaluateStrata(params, stack, { 100.0, 200.0 }, 0.0);
    const geo::StrataSample along = geo::EvaluateStrata(params, stack, { 100.0 + (0.6 * 5000.0), 200.0 + (0.8 * 5000.0) }, 0.0);

    EXPECT_NEAR(start.DatumElevation_m, along.DatumElevation_m, 1.0e-6);
}

TEST(Strata, FaultBlocksMoveByOneThrowEach)
{
    geo::StrataParams params = FlatParams();
    params.FaultNormal = { 1.0, 0.0 };
    params.FaultSpacing_m = 500.0;
    params.FaultThrow_m = 40.0;
    const geo::StrataStack stack = ThreeLayers();
    bool anyThrow = false;

    for (int32_t block = -10; block < 10; ++block)
    {
        const double x = static_cast<double>(block) * 500.0;
        const geo::StrataSample first = geo::EvaluateStrata(params, stack, { x + 50.0, 0.0 }, 0.0);
        const geo::StrataSample second = geo::EvaluateStrata(params, stack, { x + 400.0, 900.0 }, 0.0);
        const double throw_m = first.DatumElevation_m - 100.0;

        EXPECT_DOUBLE_EQ(first.DatumElevation_m, second.DatumElevation_m);
        EXPECT_LE(std::abs(throw_m), 40.0);
        EXPECT_NEAR(first.FaultDistance_m, 50.0, 1.0e-9);
        EXPECT_NEAR(second.FaultDistance_m, 100.0, 1.0e-9);
        anyThrow = anyThrow || std::abs(throw_m) > 1.0;
    }

    EXPECT_TRUE(anyThrow);
}

TEST(Strata, NoiseGradientMatchesDifferences)
{
    constexpr double k_Step = 1.0e-6;

    for (int32_t i = 0; i < 50; ++i)
    {
        const double x = -3.7 + (static_cast<double>(i) * 0.173);
        const double y = 2.1 - (static_cast<double>(i) * 0.091);
        const std::array<double, 3> gradient = geo::StrataNoiseGradient(x, y, 5u);
        const double dx = (geo::StrataNoise(x + k_Step, y, 5u) - geo::StrataNoise(x - k_Step, y, 5u)) / (2.0 * k_Step);
        const double dy = (geo::StrataNoise(x, y + k_Step, 5u) - geo::StrataNoise(x, y - k_Step, 5u)) / (2.0 * k_Step);

        EXPECT_NEAR(gradient[1], dx, 1.0e-6);
        EXPECT_NEAR(gradient[2], dy, 1.0e-6);
    }
}

TEST(Strata, BeddingNormalIsTheDatumGradient)
{
    // sine folds with warp, plunge and dip; the normal must be (-dD/dx, -dD/dy, 1), normalized
    geo::StrataParams params = FlatParams();
    params.Shortening = 0.4;
    params.Sharpness = 0.3;
    params.FoldAxis = { 0.8, 0.6 };
    params.Dip = { 0.03, -0.01 };
    params.WarpAmplitude_m = 500.0;
    params.WarpWavelength_m = 7000.0;
    params.PlungeVariation = 0.7;
    params.PlungeWavelength_m = 15000.0;
    const geo::StrataStack stack = ThreeLayers();
    double worst = 0.0;

    for (int32_t i = 0; i < 200; ++i)
    {
        const std::array<double, 2> u{ -40000.0 + (static_cast<double>(i) * 397.3), 25000.0 - (static_cast<double>(i) * 211.9) };
        const geo::StrataSample sample = geo::EvaluateStrata(params, stack, u, 0.0);
        const auto datumAt = [&params, &stack](double x, double y) { return geo::EvaluateStrata(params, stack, { x, y }, 0.0).DatumElevation_m; };
        const double slopeX = (datumAt(u[0] + k_DerivativeStep_m, u[1]) - datumAt(u[0] - k_DerivativeStep_m, u[1])) / (2.0 * k_DerivativeStep_m);
        const double slopeY = (datumAt(u[0], u[1] + k_DerivativeStep_m) - datumAt(u[0], u[1] - k_DerivativeStep_m)) / (2.0 * k_DerivativeStep_m);
        const double length = std::sqrt((slopeX * slopeX) + (slopeY * slopeY) + 1.0);
        const std::array<double, 3> expected{ -slopeX / length, -slopeY / length, 1.0 / length };

        for (size_t axis = 0u; axis < 3u; ++axis)
        {
            worst = std::max(worst, std::abs(sample.BeddingNormal[axis] - expected[axis]));
        }
    }

    EXPECT_LT(worst, 1.0e-6);
}

TEST(Strata, PackKeepsTheBasementAfterTheLayers)
{
    const geo::StrataStack stack = ThreeLayers();
    const geo::StrataGpuModel model = geo::PackStrataGpu(FlatParams(), stack);

    EXPECT_EQ(model.Counts[1], 3u);
    EXPECT_EQ(model.Counts[2], 1u);
    EXPECT_EQ(model.Layers[1].Rock[0], 20.0f);
    EXPECT_EQ(model.Layers[3].Info[0], static_cast<uint32_t>(geo::RockFamily::Granitic));
}

TEST(Strata, BendsOfTwoLevelsAddUpToTheWhole)
{
    const std::array<double, 2> u{ 123456.0, -654321.0 };
    const std::array<double, 2> whole = geo::BendStrataEdge(u, 1.0e9, 800.0);
    const std::array<double, 2> coarse = geo::BendStrataEdge(u, 1.0e9, 3125.0);
    const std::array<double, 2> fine = geo::BendStrataEdge(u, 3125.0, 800.0);

    for (size_t axis = 0u; axis < 2u; ++axis)
    {
        EXPECT_NEAR(whole[axis] - u[axis], (coarse[axis] - u[axis]) + (fine[axis] - u[axis]), 1.0e-6);
    }

    EXPECT_NE(coarse[0], whole[0]);
}

namespace
{
    geo::StrataParams FlatParams()
    {
        return geo::StrataParams
        {
            .FoldAxis = { 1.0, 0.0 },
            .Dip = { 0.0, 0.0 },
            .Datum_m = 100.0,
            .Shortening = 1.0,
            .Wavelength_m = k_Wavelength_m,
            .Sharpness = 0.0,
            .Phase_rad = 0.0,
            .WarpAmplitude_m = 0.0,
            .WarpWavelength_m = 0.0,
            .PlungeVariation = 0.0,
            .PlungeWavelength_m = 0.0,
            .FaultNormal = { 1.0, 0.0 },
            .FaultSpacing_m = 0.0,
            .FaultThrow_m = 0.0,
            .Seed = 11u,
        };
    }

    geo::StrataStack ThreeLayers()
    {
        geo::StrataStack stack{};
        stack.Layers[0] = { .Thickness_m = 10.0, .Erodibility = 0.5, .TalusAngle_deg = 38.0, .Family = geo::RockFamily::Sandstone, .Color = { 0.8f, 0.6f, 0.4f } };
        stack.Layers[1] = { .Thickness_m = 20.0, .Erodibility = 2.0, .TalusAngle_deg = 30.0, .Family = geo::RockFamily::ShaleSlate, .Color = { 0.3f, 0.3f, 0.3f } };
        stack.Layers[2] = { .Thickness_m = 30.0, .Erodibility = 0.8, .TalusAngle_deg = 35.0, .Family = geo::RockFamily::Limestone, .Color = { 0.9f, 0.9f, 0.8f } };
        stack.LayerCount = 3u;
        stack.HasBasement = true;
        stack.BasementDepth_m = 100.0;
        stack.Basement = { .Thickness_m = 0.0, .Erodibility = 0.3, .TalusAngle_deg = 40.0, .Family = geo::RockFamily::Granitic, .Color = { 0.6f, 0.5f, 0.5f } };
        return stack;
    }

    double SlopeAcross(const geo::StrataParams& params, double across)
    {
        // with the axis along +x, "across" is +y
        const geo::StrataStack stack = ThreeLayers();
        const double above = geo::EvaluateStrata(params, stack, { 0.0, across + k_DerivativeStep_m }, 0.0).DatumElevation_m;
        const double below = geo::EvaluateStrata(params, stack, { 0.0, across - k_DerivativeStep_m }, 0.0).DatumElevation_m;
        return (above - below) / (2.0 * k_DerivativeStep_m);
    }
}
