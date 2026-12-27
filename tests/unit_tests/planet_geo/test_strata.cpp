#include "geo/Strata.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <random>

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

TEST(Strata, HashInLanesMatchesTheScalarHash)
{
    std::mt19937 random(3u);

    for (int32_t i = 0; i < 100000; ++i)
    {
        const std::array<uint32_t, 4> values{ random(), random(), random(), static_cast<uint32_t>(i) };
        math::Int4 lanes{};
        std::memcpy(&lanes, values.data(), sizeof(values));
        geo::StrataHash(math::IntVector4::Load(lanes)).Store(lanes);

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            ASSERT_EQ(static_cast<uint32_t>(lanes[lane]), geo::StrataHash(values[lane]));
        }
    }
}

TEST(Strata, NoiseInLanesHasTheScalarBits)
{
    std::mt19937_64 random(5u);
    uint64_t differences = 0u;

    // cell borders, signed zeros, the ends of the range, and random points at several scales
    const std::array<double, 12> special
    {
        0.0, -0.0, 1.0, -1.0, 2.9999999999999996, -3.0000000000000004, 0.5, -0.5,
        1.0e-300, -1.0e-300, 2147483647.5, -2147483648.0,
    };
    const std::array<double, 4> scales{ 4.0, 1000.0, 1.0e7, 2.0e9 };

    for (int32_t i = 0; i < 100000; ++i)
    {
        math::Double4 x{};
        math::Double4 y{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            std::uniform_real_distribution<double> coordinate(-scales[i % 4], scales[i % 4]);
            x[lane] = (random() % 8u == 0u) ? special[random() % special.size()] : coordinate(random);
            y[lane] = (random() % 8u == 0u) ? special[random() % special.size()] : coordinate(random);
        }

        const uint32_t seed = static_cast<uint32_t>(random());
        math::Double4 noise{};
        geo::StrataNoise4(math::DoubleVector::Load(x), math::DoubleVector::Load(y), seed).Store(noise);

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double expected = geo::StrataNoise(x[lane], y[lane], seed);
            differences += (std::memcmp(&noise[lane], &expected, sizeof(double)) == 0) ? 0u : 1u;
        }
    }

    EXPECT_EQ(differences, 0u);
}

TEST(Strata, PathNoiseIsTheFusedSumOfItsPoints)
{
    std::mt19937_64 random(11u);
    std::uniform_real_distribution<double> place(-1.0e6, 1.0e6);
    std::uniform_real_distribution<double> weight(0.0, 1.0);
    constexpr double k_Scale = 1.0 / 7300.0;
    std::array<std::array<math::DoubleVector, 2>, 17> path{};
    std::array<std::array<math::Double4, 2>, 17> points{};
    std::array<double, 17> weights{};

    for (size_t i = 0u; i < path.size(); ++i)
    {
        weights[i] = weight(random);

        for (size_t axis = 0u; axis < 2u; ++axis)
        {
            points[i][axis] = math::Double4{ place(random), place(random), place(random), place(random) };
            path[i][axis] = math::DoubleVector::Load(points[i][axis]);
        }
    }

    math::Double4 sums{};
    geo::StrataNoisePath4(path, weights, k_Scale, 77u).Store(sums);

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        double expected = 0.0;

        for (size_t i = 0u; i < path.size(); ++i)
        {
            const double noise = geo::StrataNoise(points[i][0][lane] * k_Scale, points[i][1][lane] * k_Scale, 77u);
            expected = math::k_FusesMultiplyAdd ? std::fma(noise, weights[i], expected)
                                                : (noise * weights[i]) + expected;
        }

        EXPECT_EQ(sums[lane], expected);
    }
}

TEST(Strata, BendInLanesHasTheScalarBits)
{
    std::mt19937_64 random(9u);
    std::uniform_real_distribution<double> place(-2.0e7, 2.0e7);
    const std::array<double, 4> coarsest{ std::numeric_limits<double>::infinity(), 60000.0, 4000.0, 0.5 };
    const std::array<double, 4> finest{ 0.0, 800.0, 3125.0, 60000.0 };
    uint64_t differences = 0u;

    for (int32_t i = 0; i < 20000; ++i)
    {
        math::Double4 x{ place(random), place(random), 0.0, -0.0 };
        math::Double4 y{ place(random), -0.0, place(random), 0.0 };
        const double high = coarsest[static_cast<size_t>(i) % 4u];
        const double low = finest[static_cast<size_t>(i / 4) % 4u];
        const std::array<math::DoubleVector, 2> bent =
            geo::BendStrataEdge4({ math::DoubleVector::Load(x), math::DoubleVector::Load(y) }, high, low);
        math::Double4 bentX{};
        math::Double4 bentY{};
        bent[0].Store(bentX);
        bent[1].Store(bentY);

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const std::array<double, 2> expected = geo::BendStrataEdge({ x[lane], y[lane] }, high, low);
            differences += (std::memcmp(&bentX[lane], &expected[0], sizeof(double)) == 0) ? 0u : 1u;
            differences += (std::memcmp(&bentY[lane], &expected[1], sizeof(double)) == 0) ? 0u : 1u;
        }
    }

    EXPECT_EQ(differences, 0u);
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
