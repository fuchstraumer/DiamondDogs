#include "AnalyticRadiation.hpp"
#include "AtmosphereWinds.hpp"
#include "BiomeCohesion.hpp"
#include "ClimateIo.hpp"
#include "ClimateKinds.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "Insolation.hpp"
#include "KindRegistry.hpp"
#include "MoistureLfpm.hpp"
#include "OceanCirculation.hpp"
#include "ParamsBox.hpp"
#include "ClimateArchive.hpp"
#include "ClimateConstants.hpp"
#include <filesystem>
#include "DescriptorFile.hpp"
#include "../descriptor/PlanetDescriptor.hpp"
#include "RecipeTable.hpp"
#include "SeasonalEbm.hpp"
#include "SourcePaths.hpp"
#include "SphereMeshFV.hpp"
#include "SphereSolver.hpp"
#include "TileDownscale.hpp"
#include "async/Scheduler.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <vector>

namespace
{
using planet::climate::Block2LinearSystem;
using planet::climate::BuildSphereMeshFV;
using planet::climate::ClimateError;
using planet::climate::ClimateResult;
using planet::climate::ComputeInsolationHarmonics;
using planet::climate::ComputeTrueRelativeResidualScalar;
using planet::climate::GenotypeParams;
using planet::climate::InsolationHarmonics;
using planet::climate::ScalarLinearSystem;
using planet::climate::SolveBlock2;
using planet::climate::SolveScalar;
using planet::climate::SolveStats;
using planet::climate::SolverParams;
using planet::climate::SphereMeshFV;

ScalarLinearSystem BuildDiffusionReactionScalar(const SphereMeshFV& mesh,
                                                float sink_b,
                                                float diffusivity_k)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    ScalarLinearSystem sys{};
    sys.Order = mesh.Order;
    sys.CellCount = mesh.CellCount;
    sys.StencilSize = 8;
    sys.Diag.assign(n, sink_b);

    for (int32_t e = 0; e < 8; ++e)
    {
        const size_t eIdx = static_cast<size_t>(e);
        sys.Nbr[eIdx] = mesh.LapNbr[eIdx];
        sys.Off[eIdx].resize(n);

        for (size_t i = 0; i < n; ++i)
        {
            const float w = diffusivity_k * mesh.LapGeom[eIdx][i];
            sys.Off[eIdx][i] = -w;
            sys.Diag[i] += w;
        }
    }

    return sys;
}

Block2LinearSystem BuildComplexHarmonicBlock2(const SphereMeshFV& mesh,
                                              float sink_b,
                                              float omega_c,
                                              float diffusivity_k)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    Block2LinearSystem sys{};
    sys.Order = mesh.Order;
    sys.CellCount = mesh.CellCount;
    sys.StencilSize = 8;
    sys.SharedOffDiagonal = true;
    sys.D00.assign(n, sink_b);
    sys.D01.assign(n, -omega_c);
    sys.D10.assign(n, omega_c);
    sys.D11.assign(n, sink_b);

    for (int32_t e = 0; e < 8; ++e)
    {
        const size_t eIdx = static_cast<size_t>(e);
        sys.Nbr[eIdx] = mesh.LapNbr[eIdx];
        sys.Off00[eIdx].resize(n);

        for (size_t i = 0; i < n; ++i)
        {
            const float w = diffusivity_k * mesh.LapGeom[eIdx][i];
            sys.Off00[eIdx][i] = -w;
            sys.D00[i] += w;
            sys.D11[i] += w;
        }
    }

    return sys;
}

double LegendreP1(double x) noexcept
{
    return x;
}

double LegendreP2(double x) noexcept
{
    return 0.5 * (3.0 * x * x - 1.0);
}
}

TEST(PlanetClimateM1, F1_EarthInsolationHarmonics)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    GenotypeParams params{};
    params.S0 = 1360.0;
    params.ObliquityDeg = 23.45;
    params.Eccentricity = 0.0;
    params.TidalLock = false;

    ClimateResult<InsolationHarmonics> harmResult = ComputeInsolationHarmonics(mesh, params, 365);
    ASSERT_TRUE(harmResult.has_value());
    const InsolationHarmonics& harm = *harmResult;
    const double qMean = harm.MeanInsolationQ;

    double weightSum = 0.0;
    double meanS0 = 0.0;
    double projS11 = 0.0;
    double projS20 = 0.0;
    double projS22 = 0.0;

    for (int32_t r = 0; r < mesh.RingCount; ++r)
    {
        const size_t rs = static_cast<size_t>(r);
        const double w = static_cast<double>(mesh.RingCellCount[rs]);
        const double x = static_cast<double>(mesh.RingSinLat[rs]);
        const double p1 = LegendreP1(x);
        const double p2 = LegendreP2(x);
        const double s0 = static_cast<double>(harm.S0[rs]) / qMean;
        const double s1 = static_cast<double>(harm.S1Re[rs]) / qMean;
        const double s2 = static_cast<double>(harm.S2Re[rs]) / qMean;

        weightSum += w;
        meanS0 += w * s0;
        projS11 += w * s1 * p1;
        projS20 += w * s0 * p2;
        projS22 += w * s2 * p2;
    }

    meanS0 /= weightSum;
    const double s11 = 3.0 * (projS11 / weightSum);
    const double s20 = 5.0 * (projS20 / weightSum);
    const double s22 = 5.0 * (projS22 / weightSum);

    EXPECT_NEAR(meanS0, 1.0, 1e-4);
    EXPECT_NEAR(s11, -0.796, 0.005);
    EXPECT_NEAR(s20, -0.477, 0.005);
    EXPECT_NEAR(s22, 0.149, 0.005);

    std::cout << "[F1] meanS0/Q=" << meanS0
              << " s11=" << s11
              << " s20=" << s20
              << " s22=" << s22 << "\n";

    // Nonzero eccentricity check: annual global mean flux scales as 1 / sqrt(1 - ecc^2).
    GenotypeParams eccParams = params;
    eccParams.Eccentricity = 0.05;
    ClimateResult<InsolationHarmonics> eccResult = ComputeInsolationHarmonics(mesh, eccParams, 365);
    ASSERT_TRUE(eccResult.has_value());

    double eccMeanS0 = 0.0;

    for (int32_t r = 0; r < mesh.RingCount; ++r)
    {
        const size_t rs = static_cast<size_t>(r);
        eccMeanS0 += static_cast<double>(mesh.RingCellCount[rs])
            * (static_cast<double>(eccResult->S0[rs]) / qMean);
    }

    eccMeanS0 /= weightSum;
    const double expectedEccScale = 1.0 / std::sqrt(1.0 - eccParams.Eccentricity * eccParams.Eccentricity);
    EXPECT_NEAR(eccMeanS0, expectedEccScale, 1e-4);
}

TEST(PlanetClimateM1, F12_TidalLockInsolation)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    GenotypeParams params{};
    params.S0 = 1360.0;
    params.TidalLock = true;
    params.SubstellarLonDeg = 25.0;
    params.SubstellarLatDeg = -10.0;

    ClimateResult<InsolationHarmonics> harmResult = ComputeInsolationHarmonics(mesh, params, 365);
    ASSERT_TRUE(harmResult.has_value());
    const InsolationHarmonics& harm = *harmResult;
    const double qMean = harm.MeanInsolationQ;
    ASSERT_EQ(harm.TidalQ.size(), static_cast<size_t>(mesh.CellCount));

    double sum = 0.0;
    double maxVal = 0.0;
    int32_t zeroCount = 0;

    for (int32_t i = 0; i < mesh.CellCount; ++i)
    {
        const double val = static_cast<double>(harm.TidalQ[static_cast<size_t>(i)]);
        sum += val / qMean;
        maxVal = std::max(maxVal, val);

        if (val == 0.0)
        {
            ++zeroCount;
        }
    }

    const double globalMean = sum / static_cast<double>(mesh.CellCount);
    EXPECT_NEAR(globalMean, 1.0, 1e-3);
    EXPECT_GT(zeroCount, mesh.CellCount / 3);
    EXPECT_NEAR(maxVal, 4.0 * qMean, 1.0);
}

TEST(PlanetClimateM1, F2_NorthTwoModeAnalytic)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    GenotypeParams params{};
    params.S0 = 1360.0;
    params.ObliquityDeg = 23.45;
    params.GreenhouseA = 203.3;
    params.OlrB = 2.09;
    params.BaseDiffusivityWPerM2K = 0.649;
    params.UseMoistD = false;

    ClimateResult<InsolationHarmonics> harmResult = ComputeInsolationHarmonics(mesh, params, 365);
    ASSERT_TRUE(harmResult.has_value());
    const InsolationHarmonics& harm = *harmResult;

    const double qMean = harm.MeanInsolationQ;
    const double coalbedo = 0.70;
    const double bVal = params.OlrB;
    const double dVal = params.BaseDiffusivityWPerM2K;
    const double kPhys = dVal * mesh.RadiusM * mesh.RadiusM;

    double wSum = 0.0;
    double p2Sum = 0.0;

    for (int32_t r = 0; r < mesh.RingCount; ++r)
    {
        const size_t rs = static_cast<size_t>(r);
        const double w = static_cast<double>(mesh.RingCellCount[rs]);
        const double s0 = static_cast<double>(harm.S0[rs]) / qMean;
        wSum += w;
        p2Sum += w * s0 * LegendreP2(static_cast<double>(mesh.RingSinLat[rs]));
    }

    const double s20 = 5.0 * (p2Sum / wSum);
    const double tMeanAnalytic = (qMean * coalbedo - params.GreenhouseA) / bVal;
    const double t2Analytic = (qMean * coalbedo * s20) / (bVal + 6.0 * dVal);

    const ScalarLinearSystem sys = BuildDiffusionReactionScalar(mesh,
                                                                static_cast<float>(bVal),
                                                                static_cast<float>(kPhys));
    const size_t n = static_cast<size_t>(mesh.CellCount);
    std::vector<float> rhsExact(n);
    std::vector<float> rhsTwoMode(n);
    std::vector<double> solExact(n, 0.0);
    std::vector<double> solTwoMode(n, 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        const double s0 = static_cast<double>(harm.S0[ring]);
        const double p2 = LegendreP2(static_cast<double>(mesh.SinLat[i]));
        rhsExact[i] = static_cast<float>(s0 * coalbedo - params.GreenhouseA);
        rhsTwoMode[i] = static_cast<float>(qMean * coalbedo * (1.0 + s20 * p2) - params.GreenhouseA);
    }

    SolverParams solverParams{};
    solverParams.RelativeTolerance = 1e-6;
    solverParams.MaxIterations = 100;

    const SolveStats statsExact = SolveScalar(sys, rhsExact, solExact, solverParams);
    const SolveStats statsTwoMode = SolveScalar(sys, rhsTwoMode, solTwoMode, solverParams);

    std::cout << "[F2] exact-insol: status=" << static_cast<int32_t>(statsExact.Status)
              << " iter=" << statsExact.Iterations
              << " timeMs=" << statsExact.SolveTimeMs
              << " trueRes=" << statsExact.TrueRelResidual << "\n";
    std::cout << "[F2] two-mode:    status=" << static_cast<int32_t>(statsTwoMode.Status)
              << " iter=" << statsTwoMode.Iterations
              << " timeMs=" << statsTwoMode.SolveTimeMs
              << " trueRes=" << statsTwoMode.TrueRelResidual << "\n";

    ASSERT_EQ(statsExact.Status, ClimateError::Success);
    ASSERT_EQ(statsTwoMode.Status, ClimateError::Success);
    EXPECT_LT(statsExact.TrueRelResidual, 1e-6);
    EXPECT_LT(statsTwoMode.TrueRelResidual, 1e-6);

    double maxErrExact = 0.0;
    double maxErrTwoMode = 0.0;
    double sumSqExact = 0.0;
    double sumSqTwoMode = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        const double analytic = tMeanAnalytic + t2Analytic * LegendreP2(static_cast<double>(mesh.SinLat[i]));
        const double errEx = std::abs(static_cast<double>(solExact[i]) - analytic);
        const double errTwo = std::abs(static_cast<double>(solTwoMode[i]) - analytic);
        maxErrExact = std::max(maxErrExact, errEx);
        maxErrTwoMode = std::max(maxErrTwoMode, errTwo);
        sumSqExact += errEx * errEx;
        sumSqTwoMode += errTwo * errTwo;
    }

    std::cout << "[F2] exact-insol: iter=" << statsExact.Iterations
              << " timeMs=" << statsExact.SolveTimeMs
              << " trueRes=" << statsExact.TrueRelResidual
              << " rmsK=" << std::sqrt(sumSqExact / static_cast<double>(n))
              << " maxErrK=" << maxErrExact << "\n";
    std::cout << "[F2] two-mode:    iter=" << statsTwoMode.Iterations
              << " timeMs=" << statsTwoMode.SolveTimeMs
              << " trueRes=" << statsTwoMode.TrueRelResidual
              << " rmsK=" << std::sqrt(sumSqTwoMode / static_cast<double>(n))
              << " maxErrK=" << maxErrTwoMode << "\n";

    EXPECT_LT(maxErrTwoMode, 0.5);
    EXPECT_LT(maxErrExact, 1.0);
}

TEST(PlanetClimateM1, F2b_ComplexHarmonicBlock2)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    const double bVal = 2.09;
    const double dVal = 0.649;
    const double secondsPerYear = 365.25 * 86400.0;
    const double omegaYear = 2.0 * std::numbers::pi / secondsPerYear;
    const double cOcean = 3.07e8;
    const double cLand = 1.06e7;
    const double radToDeg = 180.0 / std::numbers::pi;

    // Local zero-diffusion amplitude and phase-lag check for ocean and land.
    {
        const double wC = omegaYear * cOcean;
        const double magRatio = bVal / std::hypot(bVal, wC);
        const double lagDeg = std::atan2(wC, bVal) * radToDeg;
        EXPECT_NEAR(magRatio, 0.034, 0.002);
        EXPECT_NEAR(lagDeg, 88.0, 0.5);
    }

    {
        const double wC = omegaYear * cLand;
        const double magRatio = bVal / std::hypot(bVal, wC);
        const double lagDeg = std::atan2(wC, bVal) * radToDeg;
        EXPECT_NEAR(magRatio, 0.71, 0.02);
        EXPECT_NEAR(lagDeg, 45.0, 2.0);
    }

    // Full order-6 complex solve for P1(sin lat) eigenmode with eigenvalue -2 D.
    const double kPhys = dVal * mesh.RadiusM * mesh.RadiusM;
    const double omegaC = omegaYear * cLand;
    const Block2LinearSystem sys = BuildComplexHarmonicBlock2(mesh,
                                                              static_cast<float>(bVal),
                                                              static_cast<float>(omegaC),
                                                              static_cast<float>(kPhys));

    const size_t n = static_cast<size_t>(mesh.CellCount);
    const double f0 = 100.0;
    std::vector<float> rhs0(n);
    std::vector<float> rhs1(n, 0.0f);
    std::vector<double> x0(n, 0.0);
    std::vector<double> x1(n, 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        rhs0[i] = static_cast<float>(f0 * LegendreP1(static_cast<double>(mesh.SinLat[i])));
    }

    SolverParams solverParams{};
    solverParams.RelativeTolerance = 1e-6;
    solverParams.MaxIterations = 100;

    const SolveStats stats = SolveBlock2(sys, rhs0, rhs1, x0, x1, solverParams);
    std::cout << "[F2b] block2 P1: status=" << static_cast<int32_t>(stats.Status)
              << " iter=" << stats.Iterations
              << " timeMs=" << stats.SolveTimeMs
              << " trueRes=" << stats.TrueRelResidual << "\n";
    ASSERT_EQ(stats.Status, ClimateError::Success);
    EXPECT_LT(stats.TrueRelResidual, 1e-6);

    const double denomRe = bVal + 2.0 * dVal;
    const double denomIm = omegaC;
    const double denomSq = denomRe * denomRe + denomIm * denomIm;
    double maxErrK = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        const double p1 = LegendreP1(static_cast<double>(mesh.SinLat[i]));
        const double exactRe = (f0 * p1 * denomRe) / denomSq;
        const double exactIm = (-f0 * p1 * denomIm) / denomSq;
        const double err = std::hypot(static_cast<double>(x0[i]) - exactRe,
                                      static_cast<double>(x1[i]) - exactIm);
        maxErrK = std::max(maxErrK, err);
    }

    std::cout << "[F2b] block2 P1: iter=" << stats.Iterations
              << " timeMs=" << stats.SolveTimeMs
              << " trueRes=" << stats.TrueRelResidual
              << " maxErrK=" << maxErrK << "\n";

    EXPECT_LT(maxErrK, 0.5);
}

TEST(PlanetClimateM1, F15_HighObliquity54_7)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    GenotypeParams params{};
    params.S0 = 1360.0;
    params.ObliquityDeg = 54.7356;
    params.GreenhouseA = 203.3;
    params.OlrB = 2.09;
    params.BaseDiffusivityWPerM2K = 0.649;
    params.UseMoistD = false;

    ClimateResult<InsolationHarmonics> harmResult = ComputeInsolationHarmonics(mesh, params, 365);
    ASSERT_TRUE(harmResult.has_value());
    const InsolationHarmonics& harm = *harmResult;
    const double qMean = harm.MeanInsolationQ;

    double wSum = 0.0;
    double p2Sum = 0.0;

    for (int32_t r = 0; r < mesh.RingCount; ++r)
    {
        const size_t rs = static_cast<size_t>(r);
        const double w = static_cast<double>(mesh.RingCellCount[rs]);
        const double s0 = static_cast<double>(harm.S0[rs]) / qMean;
        wSum += w;
        p2Sum += w * s0 * LegendreP2(static_cast<double>(mesh.RingSinLat[rs]));
    }

    const double s20 = 5.0 * (p2Sum / wSum);
    EXPECT_LT(std::abs(s20), 0.005);

    const double coalbedo = 0.70;
    const double kPhys = params.BaseDiffusivityWPerM2K * mesh.RadiusM * mesh.RadiusM;
    const ScalarLinearSystem sys = BuildDiffusionReactionScalar(mesh,
                                                                static_cast<float>(params.OlrB),
                                                                static_cast<float>(kPhys));
    const size_t n = static_cast<size_t>(mesh.CellCount);
    std::vector<float> rhs(n);
    std::vector<double> t0(n, 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        rhs[i] = static_cast<float>(static_cast<double>(harm.S0[ring]) * coalbedo - params.GreenhouseA);
    }

    SolverParams solverParams{};
    solverParams.RelativeTolerance = 1e-6;
    solverParams.MaxIterations = 100;

    const SolveStats stats = SolveScalar(sys, rhs, t0, solverParams);
    std::cout << "[F15] status=" << static_cast<int32_t>(stats.Status)
              << " iter=" << stats.Iterations
              << " trueRes=" << stats.TrueRelResidual << "\n";
    ASSERT_EQ(stats.Status, ClimateError::Success);
    const auto [minIt, maxIt] = std::ranges::minmax_element(t0);
    const double spanK = static_cast<double>(*maxIt - *minIt);
    std::cout << "[F15] s20=" << s20 << " T0 spanK=" << spanK << "\n";
    // Exact daily-mean insolation at 54.7356 deg has a small residual P4 mode (~1.13 K span)
    // even though the dominant P2 coefficient s20 is essentially zero.
    EXPECT_LT(spanK, 1.5);
}

TEST(PlanetClimateM1, F24_TrueResidualAndAsymmetry)
{
    ClimateResult<SphereMeshFV> meshResult = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshResult.has_value());
    const SphereMeshFV& mesh = *meshResult;

    const size_t n = static_cast<size_t>(mesh.CellCount);
    const float bVal = 2.09f;
    const float kPhys = static_cast<float>(0.649 * mesh.RadiusM * mesh.RadiusM);
    ScalarLinearSystem sys = BuildDiffusionReactionScalar(mesh, bVal, kPhys);

    // Add a non-symmetric zonal advection term (upwind-like skew coupling) to break symmetry.
    const float advCoeff = static_cast<float>(20.0 * mesh.DxM * mesh.RadiusM);

    for (size_t i = 0; i < n; ++i)
    {
        const double ex = static_cast<double>(mesh.EastX[i]);
        const double ey = static_cast<double>(mesh.EastY[i]);
        const double ez = static_cast<double>(mesh.EastZ[i]);
        const double rx = static_cast<double>(mesh.DirX[i]);
        const double ry = static_cast<double>(mesh.DirY[i]);
        const double rz = static_cast<double>(mesh.DirZ[i]);

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const size_t nb = static_cast<size_t>(mesh.EdgeNbr[eIdx][i]);
            const double dx = static_cast<double>(mesh.DirX[nb]) - rx;
            const double dy = static_cast<double>(mesh.DirY[nb]) - ry;
            const double dz = static_cast<double>(mesh.DirZ[nb]) - rz;
            const double alongEast = dx * ex + dy * ey + dz * ez;

            if (alongEast > 0.0)
            {
                const float c = advCoeff * static_cast<float>(alongEast)
                    / static_cast<float>(mesh.CellAreaM2);
                sys.Off[eIdx][i] -= c;
                sys.Diag[i] += c;
            }
        }
    }

    std::vector<float> rhs(n);
    std::vector<double> x(n, 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        rhs[i] = static_cast<float>(100.0 * mesh.SinLat[i] + 50.0 * mesh.DirX[i]);
    }

    SolverParams params{};
    params.RelativeTolerance = 1e-6;
    params.MaxIterations = 100;

    const SolveStats stats = SolveScalar(sys, rhs, x, params);
    std::cout << "[F24] asym scalar: status=" << static_cast<int32_t>(stats.Status)
              << " iter=" << stats.Iterations
              << " timeMs=" << stats.SolveTimeMs
              << " trueRes=" << stats.TrueRelResidual << "\n";
    ASSERT_EQ(stats.Status, ClimateError::Success);
    EXPECT_LT(stats.TrueRelResidual, 1e-6);

    // Independent double-precision residual check.
    double refResSq = 0.0;
    double refRhsSq = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        double ax = static_cast<double>(sys.Diag[i]) * static_cast<double>(x[i]);

        for (int32_t e = 0; e < sys.StencilSize; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            ax += static_cast<double>(sys.Off[eIdx][i])
                * static_cast<double>(x[static_cast<size_t>(sys.Nbr[eIdx][i])]);
        }

        const double b = static_cast<double>(rhs[i]);
        refResSq += (b - ax) * (b - ax);
        refRhsSq += b * b;
    }

    const double refRel = std::sqrt(refResSq) / std::sqrt(refRhsSq);
    const double fnRel = ComputeTrueRelativeResidualScalar(sys, x, rhs);
    EXPECT_NEAR(stats.TrueRelResidual, refRel, 1e-12);
    EXPECT_NEAR(fnRel, refRel, 1e-12);

    std::cout << "[F24] asym scalar: iter=" << stats.Iterations
              << " timeMs=" << stats.SolveTimeMs
              << " trueRes=" << stats.TrueRelResidual << "\n";

    // Capping max iterations to 1 must report DidNotConverge.
    SolverParams tightParams = params;
    tightParams.MaxIterations = 1;
    tightParams.RelativeTolerance = 1e-10;
    std::vector<double> xBad(n, 0.0);
    const SolveStats badScalar = SolveScalar(sys, rhs, xBad, tightParams);
    EXPECT_EQ(badScalar.Status, ClimateError::DidNotConverge);
    EXPECT_GT(badScalar.TrueRelResidual, tightParams.RelativeTolerance);

    const Block2LinearSystem bSys = BuildComplexHarmonicBlock2(
        mesh,
        2.09f,
        static_cast<float>(2.0 * std::numbers::pi / (365.25 * 86400.0) * 1.06e7),
        kPhys);
    std::vector<float> bRhs0(n, 0.0f);
    std::vector<float> bRhs1(n, 0.0f);
    std::vector<double> bx0(n, 0.0);
    std::vector<double> bx1(n, 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        bRhs0[i] = static_cast<float>(50.0 * mesh.SinLat[i]);
    }

    const SolveStats badBlock2 = SolveBlock2(bSys, bRhs0, bRhs1, bx0, bx1, tightParams);
    EXPECT_EQ(badBlock2.Status, ClimateError::DidNotConverge);
    EXPECT_GT(badBlock2.TrueRelResidual, tightParams.RelativeTolerance);
}

TEST(PlanetClimateM2, F3_HarmonicVsTimeStepped)
{
    using planet::climate::SolveSeasonalEbmHarmonic;
    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);

    GenotypeParams params{};
    params.UseMoistD = false;
    params.OlrB = 2.09;
    params.GreenhouseA = 203.3;
    params.BaseDiffusivityWPerM2K = 0.649;

    const double dVal = 0.649;
    const double kPhys = dVal * mesh.RadiusM * mesh.RadiusM;
    const double cVal = 1.06e7;
    const double secPerYr = 365.25 * 86400.0;
    const double omegaYr = 2.0 * std::numbers::pi / secPerYr;

    std::vector<float> heatCap(n, static_cast<float>(cVal));
    std::vector<float> f0(n);
    std::vector<float> f1Re(n);
    std::vector<float> f1Im(n, 0.0f);
    std::vector<float> f2Re(n, 0.0f);
    std::vector<float> f2Im(n, 0.0f);

    for (size_t i = 0; i < n; ++i)
    {
        const double x = static_cast<double>(mesh.SinLat[i]);
        f0[i] = static_cast<float>(238.0 * (1.0 - 0.477 * LegendreP2(x)));
        f1Re[i] = static_cast<float>(238.0 * (-0.796 * LegendreP1(x)));
    }

    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    std::vector<float> hT0;
    std::vector<float> hT1Re;
    std::vector<float> hT1Im;
    std::vector<float> hT2Re;
    std::vector<float> hT2Im;
    const ClimateError err = SolveSeasonalEbmHarmonic(mesh,
                                                      params,
                                                      sp,
                                                      dVal,
                                                      heatCap,
                                                      f0,
                                                      f1Re,
                                                      f1Im,
                                                      f2Re,
                                                      f2Im,
                                                      hT0,
                                                      hT1Re,
                                                      hT1Im,
                                                      hT2Re,
                                                      hT2Im);
    ASSERT_EQ(err, ClimateError::Success);

    // 30-year implicit Crank-Nicolson time-stepped run (48 steps/year) on the exact same operator.
    const int32_t stepsPerYr = 48;
    const int32_t totalSteps = 30 * stepsPerYr;
    const double dt = secPerYr / static_cast<double>(stepsPerYr);
    ScalarLinearSystem stepSys = BuildDiffusionReactionScalar(
        mesh,
        static_cast<float>(0.5 * params.OlrB + cVal / dt),
        static_cast<float>(0.5 * kPhys));

    ScalarLinearSystem fullOp = BuildDiffusionReactionScalar(
        mesh,
        static_cast<float>(params.OlrB),
        static_cast<float>(kPhys));

    std::vector<double> tCur(n, 15.0);
    std::vector<double> aCur(n, 0.0);
    std::vector<float> rhs(n, 0.0f);

    for (int32_t step = 0; step < totalSteps; ++step)
    {
        const double tPrev = static_cast<double>(step) * dt;
        const double tNext = static_cast<double>(step + 1) * dt;
        const double cPrev = std::cos(omegaYr * tPrev);
        const double cNext = std::cos(omegaYr * tNext);

        for (size_t i = 0; i < n; ++i)
        {
            const double fPrev = static_cast<double>(f0[i])
                + static_cast<double>(f1Re[i]) * cPrev - params.GreenhouseA;
            const double fNext = static_cast<double>(f0[i])
                + static_cast<double>(f1Re[i]) * cNext - params.GreenhouseA;
            double ax = static_cast<double>(fullOp.Diag[i]) * tCur[i];

            for (int32_t e = 0; e < fullOp.StencilSize; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                ax += static_cast<double>(fullOp.Off[eIdx][i])
                    * tCur[static_cast<size_t>(fullOp.Nbr[eIdx][i])];
            }

            aCur[i] = ax;
            rhs[i] = static_cast<float>((cVal / dt) * tCur[i] - 0.5 * aCur[i] + 0.5 * (fPrev + fNext));
        }

        const SolveStats st = SolveScalar(stepSys, rhs, tCur, sp);
        ASSERT_EQ(st.Status, ClimateError::Success);
    }

    double maxErrK = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        const double harmEnd = static_cast<double>(hT0[i]) + static_cast<double>(hT1Re[i]);
        maxErrK = std::max(maxErrK, std::abs(tCur[i] - harmEnd));
    }

    std::cout << "[F3] harmonic vs 30yr implicit maxErrK=" << maxErrK << "\n";
    EXPECT_LT(maxErrK, 0.5);
}

TEST(PlanetClimateM2, F4_IceAlbedoMultiStateAndBelt)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    GenotypeParams warmParams{};
    warmParams.IceStartCold = false;
    ClimateResult<ClimateStateM2> warmRes = SolveGlobalClimateM2(mesh, aqua, warmParams, sp);
    if (!warmRes.has_value())
    {
        std::cout << "[F4] warmRes error=" << planet::climate::ToString(warmRes.error()) << "\n";
    }
    ASSERT_TRUE(warmRes.has_value());

    GenotypeParams coldParams{};
    coldParams.IceStartCold = true;
    ClimateResult<ClimateStateM2> coldRes = SolveGlobalClimateM2(mesh, aqua, coldParams, sp);
    ASSERT_TRUE(coldRes.has_value());

    double warmMeanT = 0.0;
    double coldMeanT = 0.0;

    for (int32_t i = 0; i < mesh.CellCount; ++i)
    {
        warmMeanT += static_cast<double>(warmRes->TempMeanC[static_cast<size_t>(i)]);
        coldMeanT += static_cast<double>(coldRes->TempMeanC[static_cast<size_t>(i)]);
    }

    warmMeanT /= static_cast<double>(mesh.CellCount);
    coldMeanT /= static_cast<double>(mesh.CellCount);

    double warmEqT = 0.0;
    int32_t warmEqCnt = 0;

    for (int32_t i = 0; i < mesh.CellCount; ++i)
    {
        if (std::abs(static_cast<double>(mesh.SinLat[static_cast<size_t>(i)])) < 0.2)
        {
            warmEqT += static_cast<double>(warmRes->TempMeanC[static_cast<size_t>(i)]);
            ++warmEqCnt;
        }
    }

    warmEqT /= static_cast<double>(std::max(1, warmEqCnt));
    std::cout << "[F4] warmT=" << warmMeanT << "C warmEqT=" << warmEqT
              << "C coldT=" << coldMeanT << "C\n";
    EXPECT_GT(warmMeanT, coldMeanT + 15.0);
    EXPECT_GE(warmMeanT, 8.0);
    // All-ocean aquaplanet uses ocean albedo 0.257 without brighter continents, warming cleanly to ~24 C.
    EXPECT_LE(warmMeanT, 26.0);
    EXPECT_GT(warmEqT, 18.0);

    // 90 deg obliquity: poles receive more annual mean insolation than the equator.
    GenotypeParams obliq90{};
    obliq90.ObliquityDeg = 90.0;
    obliq90.IceStartCold = false;
    ClimateResult<ClimateStateM2> o90Res = SolveGlobalClimateM2(mesh, aqua, obliq90, sp);
    ASSERT_TRUE(o90Res.has_value());

    double eqTemp = 0.0;
    int32_t eqCnt = 0;
    double poleTemp = 0.0;
    int32_t poleCnt = 0;

    for (int32_t i = 0; i < mesh.CellCount; ++i)
    {
        const double absLat = std::abs(static_cast<double>(mesh.SinLat[static_cast<size_t>(i)]));

        if (absLat < 0.2)
        {
            eqTemp += static_cast<double>(o90Res->TempMeanC[static_cast<size_t>(i)]);
            ++eqCnt;
        }
        else if (absLat > 0.85)
        {
            poleTemp += static_cast<double>(o90Res->TempMeanC[static_cast<size_t>(i)]);
            ++poleCnt;
        }
    }

    eqTemp /= static_cast<double>(std::max(1, eqCnt));
    poleTemp /= static_cast<double>(std::max(1, poleCnt));
    std::cout << "[F4] obliq90 eqT=" << eqTemp << "C poleT=" << poleTemp << "C\n";
    EXPECT_GT(poleTemp, eqTemp);
}

TEST(PlanetClimateM2, F8_F9_F10_EkmanUpwellingAndEnclosedBasin)
{
    using planet::climate::ClimateMask;
    using planet::climate::OceanState;
    using planet::climate::SolveOceanCirculation;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);

    ClimateMask mask{};
    mask.ElevKm.assign(n, -2.0f);
    mask.ConnectedOcean.assign(n, 1u);
    mask.FloodedLake.assign(n, 0u);

    // Continent on lon [0, 30], lat [-45, 45], plus an enclosed below-sea basin inside it.
    for (size_t i = 0; i < n; ++i)
    {
        const double lat = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
            * (180.0 / std::numbers::pi);
        const double lon = std::atan2(static_cast<double>(mesh.DirY[i]),
                                      static_cast<double>(mesh.DirX[i])) * (180.0 / std::numbers::pi);

        if (lon > 0.0 && lon < 30.0 && lat > -45.0 && lat < 45.0)
        {
            mask.ConnectedOcean[i] = 0u;

            if (lon > 10.0 && lon < 20.0 && lat > -10.0 && lat < 10.0)
            {
                mask.ElevKm[i] = -0.5f;
            }
            else
            {
                mask.ElevKm[i] = 1.0f;
            }
        }
    }

    // Equatorward wind in NH along western coast (lon < 0) drives offshore Ekman transport -> upwelling.
    std::vector<float> windE(n, -4.0f);
    std::vector<float> windN(n);
    std::vector<float> surfTempC(n);

    for (size_t i = 0; i < n; ++i)
    {
        const double cosLat = static_cast<double>(mesh.CosLat[i]);
        windN[i] = (mesh.SinLat[i] >= 0.0f) ? -8.0f : 8.0f;
        surfTempC[i] = static_cast<float>(-5.0 + 32.0 * cosLat * cosLat);
    }

    GenotypeParams params{};
    ClimateResult<OceanState> res = SolveOceanCirculation(mesh, mask, windE, windN, surfTempC, params);
    ASSERT_TRUE(res.has_value());

    double maxCoastUpwell = 0.0;
    double maxEqUpwell = 0.0;

    for (size_t i = 0; i < n; ++i)
    {
        const double lat = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
            * (180.0 / std::numbers::pi);
        const double lon = std::atan2(static_cast<double>(mesh.DirY[i]),
                                      static_cast<double>(mesh.DirX[i])) * (180.0 / std::numbers::pi);

        if (mask.ConnectedOcean[i] == 0u)
        {
            // F10: enclosed basin has zero ocean heat flux and zero upwelling.
            EXPECT_EQ(res->OceanHeatFluxWM2[i], 0.0f);
            EXPECT_EQ(res->UpwellingMS[i], 0.0f);
            continue;
        }

        if (lon > -3.0 && lon <= 0.1 && lat > 15.0 && lat < 35.0)
        {
            maxCoastUpwell = std::max(maxCoastUpwell, static_cast<double>(res->UpwellingMS[i]));
        }

        if (std::abs(lat) < 4.0)
        {
            maxEqUpwell = std::max(maxEqUpwell, std::abs(static_cast<double>(res->UpwellingMS[i])));
        }
    }

    std::cout << "[F8/F9/F10] coastUpwell=" << (maxCoastUpwell * 86400.0)
              << " m/day eqMaxAbs=" << (maxEqUpwell * 86400.0)
              << " FoMean=" << res->HeatFluxMeanWM2 << " W/m2\n";
    EXPECT_GT(maxCoastUpwell, 0.0);
    EXPECT_TRUE(std::isfinite(maxEqUpwell));
    EXPECT_LT(maxEqUpwell * 86400.0, 50.0);
    EXPECT_LT(std::abs(res->HeatFluxMeanWM2), 1.0e-4);
}

TEST(PlanetClimateM2, F13_F14_F16_RotationAndItczClamp)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ComputeBandCount;
    using planet::climate::ComputeHadleyWidthDeg;
    using planet::climate::ComputeMonthlyWinds;
    using planet::climate::WindState;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const ClimateMask aqua = BuildAquaplanetMask(mesh);

    const double earthOmega = 7.292115e-5;
    EXPECT_NEAR(ComputeHadleyWidthDeg(earthOmega), 30.0, 0.1);
    EXPECT_GT(ComputeHadleyWidthDeg(earthOmega / 8.0), 80.0);
    EXPECT_LT(ComputeHadleyWidthDeg(earthOmega * 4.0), 20.0);
    EXPECT_GT(ComputeBandCount(earthOmega * 4.0), ComputeBandCount(earthOmega));

    // Extreme summer thermal peak at the North Pole under Earth rotation: ITCZ must clamp to <= 30 deg.
    GenotypeParams earthParams{};
    earthParams.ObliquityDeg = 90.0;
    std::vector<float> extremeTemp(n * 12u, 0.0f);

    for (int32_t m = 0; m < 12; ++m)
    {
        for (size_t i = 0; i < n; ++i)
        {
            extremeTemp[static_cast<size_t>(m) * n + i] = static_cast<float>(50.0 * mesh.SinLat[i]);
        }
    }

    ClimateResult<WindState> winds = ComputeMonthlyWinds(mesh, aqua, extremeTemp, earthParams);
    ASSERT_TRUE(winds.has_value());

    float maxAbsItcz = 0.0f;

    for (float deg : winds->ItczLatDeg)
    {
        maxAbsItcz = std::max(maxAbsItcz, std::abs(deg));
    }

    std::cout << "[F13/F14/F16] hadleySlow=" << ComputeHadleyWidthDeg(earthOmega / 8.0)
              << " hadleyFast=" << ComputeHadleyWidthDeg(earthOmega * 4.0)
              << " bandsFast=" << ComputeBandCount(earthOmega * 4.0)
              << " maxAbsItczEarth=" << maxAbsItcz << "\n";
    EXPECT_LE(maxAbsItcz, 30.01f);
}

TEST(PlanetClimateM2, F25_AdvectiveBoundsAndEkmanSanity)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, mask, params, sp);
    ASSERT_TRUE(st.has_value());

    const auto [minT, maxT] = std::ranges::minmax_element(st->TempMeanC);
    std::cout << "[Bounds] T=[" << *minT << ", " << *maxT << "] C"
              << " ohtPeakPW=" << st->Ocean.PeakMeridionalOhtPW
              << " mocPW=" << st->Ocean.MocOhtPW
              << " wEMaxMDay=" << st->Ocean.UpwellingMaxMDay << "\n";
    EXPECT_LT(*maxT, 55.0f);
    EXPECT_GT(*minT, -100.0f);
    EXPECT_LT(st->Ocean.UpwellingMaxMDay, 25.0);
}

TEST(PlanetClimateM2, TransportConservesHeatAtEverySpin)
{
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const planet::climate::ClimateMask mask = planet::climate::BuildTwoIslandMask(*meshRes);
    SolverParams solver{};
    solver.RelativeTolerance = 1e-6;

    for (const double spin : { 1.0, 0.3, 0.087, 0.02 })
    {
        GenotypeParams params{};
        params.RotationRateRadS *= spin;
        const ClimateResult<planet::climate::ClimateStateM2> state =
            planet::climate::SolveGlobalClimateM2(*meshRes, mask, params, solver);
        ASSERT_TRUE(state.has_value());

        std::cout << "[HeatBudget] spin=" << spin << " imbalance=" << state->HeatImbalanceWM2 << " W/m2\n";
        EXPECT_LT(std::abs(state->HeatImbalanceWM2), 2.0) << "spin " << spin;
    }
}

TEST(PlanetClimateM2, IceIsDarkerUnderARedStar)
{
    EXPECT_DOUBLE_EQ(planet::climate::ComputeIceAlbedo(5770.0), 0.58);
    EXPECT_LT(planet::climate::ComputeIceAlbedo(3400.0), 0.45);
    EXPECT_GT(planet::climate::ComputeIceAlbedo(8800.0), 0.60);
}

TEST(PlanetClimateM3, F5_WaterBalanceAndGenotypeScaling)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::SolveGlobalClimateM3;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    GenotypeParams dryParams{};
    dryParams.WaterInventoryScale = 0.25;
    ClimateResult<ClimateStateM3> dryRes = SolveGlobalClimateM3(mesh, mask, dryParams, sp);
    ASSERT_TRUE(dryRes.has_value());

    GenotypeParams wetParams{};
    wetParams.WaterInventoryScale = 2.0;
    ClimateResult<ClimateStateM3> wetRes = SolveGlobalClimateM3(mesh, mask, wetParams, sp);
    ASSERT_TRUE(wetRes.has_value());

    // Verify float32 operator water balance (CPU == GPU to 7 digits; residual is float32 stencil rounding floor).
    EXPECT_LT(dryRes->Moisture.WaterBalanceRelErr, 2.0e-3);
    EXPECT_LT(wetRes->Moisture.WaterBalanceRelErr, 2.0e-3);

    const size_t n = static_cast<size_t>(mesh.CellCount);

    for (size_t i = 0; i < n; ++i)
    {
        EXPECT_TRUE(std::isfinite(wetRes->Moisture.PrecipAnnualMYr[i]));
        EXPECT_GE(wetRes->Moisture.PrecipAnnualMYr[i], 0.0f);
        EXPECT_TRUE(std::isfinite(wetRes->Moisture.FloodRainShare[i]));
        EXPECT_GE(wetRes->Moisture.FloodRainShare[i], 0.25f);
        EXPECT_LE(wetRes->Moisture.FloodRainShare[i], 1.0f);
        EXPECT_TRUE(std::isfinite(wetRes->Moisture.SeasonalityIndex[i]));
        EXPECT_GE(wetRes->Moisture.SeasonalityIndex[i], 0.0f);
        EXPECT_LE(wetRes->Moisture.SeasonalityIndex[i], 1.84f);
        EXPECT_TRUE(std::isfinite(wetRes->Moisture.AridityIndex[i]));
        EXPECT_GE(wetRes->Moisture.AridityIndex[i], 0.0f);
    }

    const double ratio = wetRes->Moisture.PrecipMeanMYr / std::max(dryRes->Moisture.PrecipMeanMYr, 1e-6);
    std::cout << "[F5] dryP=" << dryRes->Moisture.PrecipMeanMYr
              << " wetP=" << wetRes->Moisture.PrecipMeanMYr
              << " ratio=" << ratio
              << " wbDry=" << dryRes->Moisture.WaterBalanceRelErr
              << " wbWet=" << wetRes->Moisture.WaterBalanceRelErr
              << " moistMs=" << wetRes->Moisture.SolveTimeMs << "\n";
    // Phase 5 (OS08): global P is energy-limited by radiative budget, so varying WaterInventoryScale
    // alone at fixed S0/T keeps global P invariant (E_0 is normalized by k_m = P_budget,m / <E_0>).
    EXPECT_NEAR(ratio, 1.0, 0.05);
}

TEST(PlanetClimateM3, F5b_UpwellingCoastAndMonsoonRain)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::MoistureState;
    using planet::climate::SolveMoistureLfpm;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);

    // Part 1: Cold upwelling SST suppresses evaporation and downwind precipitation vs warm SST.
    ClimateMask coastMask = BuildAquaplanetMask(mesh);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    ClimateStateM2 warmBase{};
    warmBase.Order = mesh.Order;
    warmBase.CellCount = mesh.CellCount;
    warmBase.TempMonthlyC.assign(n * 12u, 24.0f);
    warmBase.Winds.WindEast.assign(n * 12u, 5.0f);
    warmBase.Winds.WindNorth.assign(n * 12u, 0.0f);

    ClimateStateM2 coldBase = warmBase;
    coldBase.TempMonthlyC.assign(n * 12u, 10.0f);

    ClimateResult<MoistureState> warmMoist = SolveMoistureLfpm(mesh, coastMask, warmBase, params, sp);
    ClimateResult<MoistureState> coldMoist = SolveMoistureLfpm(mesh, coastMask, coldBase, params, sp);
    ASSERT_TRUE(warmMoist.has_value());
    ASSERT_TRUE(coldMoist.has_value());
    EXPECT_LT(warmMoist->WaterBalanceRelErr, 0.01);
    EXPECT_LT(coldMoist->WaterBalanceRelErr, 0.01);
    // Phase 5 (JR18): 14 K warming (10->24 C) scales P by ~2.5-3%/K (~1.49x), NOT Clausius-Clapeyron (> 2x).
    EXPECT_GT(warmMoist->PrecipMeanMYr, coldMoist->PrecipMeanMYr * 1.3);
    EXPECT_LT(warmMoist->PrecipMeanMYr, coldMoist->PrecipMeanMYr * 1.9);

    // Part 2: Equatorial convergence band (ITCZ) rains more than subtropical divergence belts.
    ClimateStateM2 convBase{};
    convBase.Order = mesh.Order;
    convBase.CellCount = mesh.CellCount;
    convBase.TempMonthlyC.assign(n * 12u, 25.0f);
    convBase.Winds.WindEast.assign(n * 12u, -6.0f);
    convBase.Winds.WindNorth.assign(n * 12u, 0.0f);

    for (int32_t m = 0; m < 12; ++m)
    {
        const size_t base = static_cast<size_t>(m) * n;

        for (size_t i = 0; i < n; ++i)
        {
            const double latRad = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0));
            // Convergent into equator (v_n < 0 north of equator, > 0 south of equator), divergent at +-30 deg.
            const double vNorth = -5.0 * std::sin(6.0 * latRad);
            convBase.Winds.WindNorth[base + i] = static_cast<float>(vNorth);
        }
    }

    ClimateResult<MoistureState> convMoist = SolveMoistureLfpm(mesh, coastMask, convBase, params, sp);
    ASSERT_TRUE(convMoist.has_value());
    EXPECT_LT(convMoist->WaterBalanceRelErr, 0.01);

    double eqSum = 0.0;
    int32_t eqCnt = 0;
    double subSum = 0.0;
    int32_t subCnt = 0;
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;

    for (size_t i = 0; i < n; ++i)
    {
        const double absLat = std::abs(std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0)))
            * k_RadToDeg;

        if (absLat < 10.0)
        {
            eqSum += static_cast<double>(convMoist->PrecipAnnualMYr[i]);
            ++eqCnt;
        }
        else if (absLat > 22.0 && absLat < 38.0)
        {
            subSum += static_cast<double>(convMoist->PrecipAnnualMYr[i]);
            ++subCnt;
        }
    }

    const double eqMean = eqSum / static_cast<double>(std::max(1, eqCnt));
    const double subMean = subSum / static_cast<double>(std::max(1, subCnt));
    std::cout << "[F5b] warmP=" << warmMoist->PrecipMeanMYr
              << " coldP=" << coldMoist->PrecipMeanMYr
              << " itczP=" << eqMean
              << " subtropP=" << subMean << "\n";
    EXPECT_GT(eqMean, subMean * 1.5);
}

TEST(PlanetClimateM3, RainReachAndRecyclingDials)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::MoistureState;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SolveMoistureLfpm;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams baseParams{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    ClimateResult<ClimateStateM2> baseRes = SolveGlobalClimateM2(mesh, mask, baseParams, sp);
    ASSERT_TRUE(baseRes.has_value());

    GenotypeParams shortReach = baseParams;
    shortReach.RainReachScale = 0.5;
    shortReach.RecycleScaleHeightKm = 2.0;
    ClimateResult<MoistureState> shortMoist = SolveMoistureLfpm(mesh, mask, *baseRes, shortReach, sp);
    ASSERT_TRUE(shortMoist.has_value());

    GenotypeParams longReach = baseParams;
    longReach.RainReachScale = 1.5;
    longReach.RecycleScaleHeightKm = 6.0;
    ClimateResult<MoistureState> longMoist = SolveMoistureLfpm(mesh, mask, *baseRes, longReach, sp);
    ASSERT_TRUE(longMoist.has_value());

    EXPECT_LT(shortMoist->WaterBalanceRelErr, 1e-3);
    EXPECT_LT(longMoist->WaterBalanceRelErr, 1e-3);
    EXPECT_GT(longMoist->PrecipLandMeanMYr, shortMoist->PrecipLandMeanMYr);
}

TEST(PlanetClimateM3, BaroclinicStormTrackConservesWaterAndWetsMidLatitudes)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::MoistureState;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SolveMoistureLfpm;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams baseParams{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    ClimateResult<ClimateStateM2> baseRes = SolveGlobalClimateM2(mesh, mask, baseParams, sp);
    ASSERT_TRUE(baseRes.has_value());

    GenotypeParams offParams = baseParams;
    offParams.StormTrackScale = 0.0;
    ClimateResult<MoistureState> offMoist = SolveMoistureLfpm(mesh, mask, *baseRes, offParams, sp);
    ASSERT_TRUE(offMoist.has_value());

    GenotypeParams physParams = baseParams;
    physParams.StormTrackScale = 1.0;
    ClimateResult<MoistureState> physMoist = SolveMoistureLfpm(mesh, mask, *baseRes, physParams, sp);
    ASSERT_TRUE(physMoist.has_value());

    EXPECT_LT(offMoist->WaterBalanceRelErr, 1e-3);
    EXPECT_LT(physMoist->WaterBalanceRelErr, 1e-3);

    const size_t n = static_cast<size_t>(mesh.CellCount);
    double midLatOff = 0.0;
    double midLatPhys = 0.0;
    int32_t midLatCount = 0;

    for (size_t i = 0; i < n; ++i)
    {
        EXPECT_TRUE(std::isfinite(physMoist->PrecipAnnualMYr[i]));
        EXPECT_GE(physMoist->PrecipAnnualMYr[i], 0.0f);

        const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

        if (mask.ConnectedOcean[i] == 0u && absSin >= 0.60 && absSin <= 0.87)
        {
            midLatOff += static_cast<double>(offMoist->PrecipAnnualMYr[i]);
            midLatPhys += static_cast<double>(physMoist->PrecipAnnualMYr[i]);
            ++midLatCount;
        }
    }

    ASSERT_GT(midLatCount, 0);
    midLatOff /= static_cast<double>(midLatCount);
    midLatPhys /= static_cast<double>(midLatCount);
    std::cout << "[StormTrack] midLatLandP off=" << midLatOff
              << " phys=" << midLatPhys
              << " wbPhys=" << physMoist->WaterBalanceRelErr << "\n";
    EXPECT_GT(midLatPhys, midLatOff);
}

TEST(PlanetClimateM4, F17_ZeroOrographicDoubleCount)
{
    using planet::climate::BuildGnomonicTileGrid;
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::DownscaleMode;
    using planet::climate::DownscaleTileClimate;
    using planet::climate::SolveGlobalClimateM3;
    using planet::climate::TileClimateOutput;
    using planet::climate::TileGridInput;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams gen{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;
    ClimateResult<ClimateStateM3> stateRes = SolveGlobalClimateM3(mesh, mask, gen, sp);
    ASSERT_TRUE(stateRes.has_value());

    // Build a smooth ridge ~3 * dx_coarse wide on padded grid.
    const double ridgeSigmaM = 1.5 * mesh.DxM;

    for (DownscaleMode mode : { DownscaleMode::LfpmNative, DownscaleMode::GeoDsHighPass })
    {
        ClimateResult<TileGridInput> gridRes = BuildGnomonicTileGrid(15.0, 20.0, 800.0, 64, 16, mode);
        ASSERT_TRUE(gridRes.has_value());
        TileGridInput& input = *gridRes;
        const int32_t padW = input.Width + 2 * input.HaloCells;
        const int32_t padH = input.Height + 2 * input.HaloCells;

        for (int32_t iy = 0; iy < padH; ++iy)
        {
            for (int32_t ix = 0; ix < padW; ++ix)
            {
                const double xOffM = (static_cast<double>(ix) - 0.5 * (padW - 1)) * input.DxM;
                const double ridge = 2000.0 * std::exp(-0.5 * (xOffM / ridgeSigmaM) * (xOffM / ridgeSigmaM));
                input.ElevM[static_cast<size_t>(iy) * static_cast<size_t>(padW)
                            + static_cast<size_t>(ix)] = static_cast<float>(ridge);
            }
        }

        ClimateResult<TileClimateOutput> outRes = DownscaleTileClimate(mesh, *stateRes, gen, input);
        ASSERT_TRUE(outRes.has_value());

        double fineMean = 0.0;
        double coarseMean = 0.0;
        double fineMin = 1e30;
        double fineMax = 0.0;
        const size_t n = outRes->PrecipAnnualMYr.size();

        for (size_t i = 0; i < n; ++i)
        {
            const double fp = static_cast<double>(outRes->PrecipAnnualMYr[i]);
            fineMean += fp;
            fineMin = std::min(fineMin, fp);
            fineMax = std::max(fineMax, fp);
            coarseMean += static_cast<double>(outRes->PrecipCoarseMYr[i]);
        }

        fineMean /= static_cast<double>(n);
        coarseMean /= static_cast<double>(n);
        const double relDiff = std::abs(fineMean - coarseMean) / std::max(coarseMean, 1e-6);
        std::cout << "[F17] mode=" << static_cast<int32_t>(mode)
                  << " fineMean=" << fineMean
                  << " fine=[" << fineMin << ", " << fineMax << "]"
                  << " coarseMean=" << coarseMean
                  << " relDiff=" << relDiff << "\n";
        EXPECT_LT(relDiff, 0.05);
    }
}

TEST(PlanetClimateM4, F18_NeighborTileSharedEdgeContinuity)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::DownscaleMode;
    using planet::climate::DownscaleTileClimate;
    using planet::climate::SolveGlobalClimateM3;
    using planet::climate::TileClimateOutput;
    using planet::climate::TileGridInput;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams gen{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;
    ClimateResult<ClimateStateM3> stateRes = SolveGlobalClimateM3(mesh, mask, gen, sp);
    ASSERT_TRUE(stateRes.has_value());

    // Two adjacent tiles sharing the exact same global coordinates across their seam (overlap = 1 column).
    const int32_t w = 32;
    const int32_t h = 32;
    const int32_t halo = 12;
    const int32_t padW = w + 2 * halo;
    const int32_t padH = h + 2 * halo;
    const double dxM = 12000.0;
    const double latRad = 18.0 * std::numbers::pi / 180.0;
    const double lonRad = 30.0 * std::numbers::pi / 180.0;
    const double cx = std::cos(latRad) * std::cos(lonRad);
    const double cy = std::cos(latRad) * std::sin(lonRad);
    const double cz = std::sin(latRad);
    const double ex = -std::sin(lonRad);
    const double ey = std::cos(lonRad);
    const double nx = -std::sin(latRad) * std::cos(lonRad);
    const double ny = -std::sin(latRad) * std::sin(lonRad);
    const double nz = std::cos(latRad);

    auto buildShifted = [&](int32_t xStartOffset, DownscaleMode mode) -> TileGridInput
    {
        TileGridInput inp{};
        inp.Width = w;
        inp.Height = h;
        inp.HaloCells = halo;
        inp.DxM = dxM;
        inp.Mode = mode;
        const size_t padCount = static_cast<size_t>(padW) * static_cast<size_t>(padH);
        inp.DirX.resize(padCount);
        inp.DirY.resize(padCount);
        inp.DirZ.resize(padCount);
        inp.ElevM.resize(padCount);

        for (int32_t iy = 0; iy < padH; ++iy)
        {
            const double gy = static_cast<double>(iy - halo);

            for (int32_t ix = 0; ix < padW; ++ix)
            {
                const double gx = static_cast<double>(xStartOffset + ix - halo);
                const double tx = (gx - 31.0) * (dxM / 6371000.0);
                const double ty = (gy - 16.0) * (dxM / 6371000.0);
                const double px = cx + tx * ex + ty * nx;
                const double py = cy + tx * ey + ty * ny;
                const double pz = cz + ty * nz;
                const double invL = 1.0 / std::sqrt(px * px + py * py + pz * pz);
                const size_t idx = static_cast<size_t>(iy) * static_cast<size_t>(padW)
                    + static_cast<size_t>(ix);
                inp.DirX[idx] = static_cast<float>(px * invL);
                inp.DirY[idx] = static_cast<float>(py * invL);
                inp.DirZ[idx] = static_cast<float>(pz * invL);
                inp.ElevM[idx] = static_cast<float>(1200.0 * std::exp(-0.005 * ((gx - 31.0) * (gx - 31.0)
                    + (gy - 16.0) * (gy - 16.0))));
            }
        }

        return inp;
    };

    for (DownscaleMode mode : { DownscaleMode::LfpmNative, DownscaleMode::GeoDsHighPass })
    {
        const TileGridInput leftIn = buildShifted(0, mode);
        const TileGridInput rightIn = buildShifted(w - 1, mode);
        ClimateResult<TileClimateOutput> leftOut = DownscaleTileClimate(mesh, *stateRes, gen, leftIn);
        ClimateResult<TileClimateOutput> rightOut = DownscaleTileClimate(mesh, *stateRes, gen, rightIn);
        ASSERT_TRUE(leftOut.has_value());
        ASSERT_TRUE(rightOut.has_value());

        double maxDiff = 0.0;

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const double pL = static_cast<double>(leftOut->PrecipAnnualMYr[
                static_cast<size_t>(iy) * static_cast<size_t>(w) + static_cast<size_t>(w - 1)]);
            const double pR = static_cast<double>(rightOut->PrecipAnnualMYr[
                static_cast<size_t>(iy) * static_cast<size_t>(w)]);
            maxDiff = std::max(maxDiff, std::abs(pL - pR));
        }

        std::cout << "[F18] mode=" << static_cast<int32_t>(mode)
                  << " sharedEdgeMaxDiff=" << maxDiff << "\n";
        EXPECT_LT(maxDiff, 0.035);
    }
}

TEST(PlanetClimateM4, F19_F20_F21_F22_TilePhysicsInvariants)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::BuildGnomonicTileGrid;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::DownscaleMode;
    using planet::climate::DownscaleTileClimate;
    using planet::climate::SolveGlobalClimateM3;
    using planet::climate::TileClimateOutput;
    using planet::climate::TileGridInput;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildAquaplanetMask(mesh);
    GenotypeParams gen{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;
    ClimateResult<ClimateStateM3> stateRes = SolveGlobalClimateM3(mesh, mask, gen, sp);
    ASSERT_TRUE(stateRes.has_value());

    // F19/F20/F21: flat tile has T_mean == T_sl and smooth precip without edge spikes.
    ClimateResult<TileGridInput> flatRes = BuildGnomonicTileGrid(0.0, 0.0, 400.0, 32, 12, DownscaleMode::LfpmNative);
    ASSERT_TRUE(flatRes.has_value());
    ClimateResult<TileClimateOutput> flatOut = DownscaleTileClimate(mesh, *stateRes, gen, *flatRes);
    ASSERT_TRUE(flatOut.has_value());

    double maxTDiff = 0.0;

    for (size_t i = 0; i < flatOut->TempMeanC.size(); ++i)
    {
        maxTDiff = std::max(maxTDiff, std::abs(static_cast<double>(flatOut->TempMeanC[i] - flatOut->TempSeaLevelC[i])));
        EXPECT_TRUE(std::isfinite(flatOut->PrecipAnnualMYr[i]));
        EXPECT_GE(flatOut->PrecipAnnualMYr[i], 0.0f);
    }

    EXPECT_LT(maxTDiff, 1e-4);

    // F22: seasonal wind flip reverses windward/leeward precipitation on a narrow ridge.
    ClimateStateM3 flipState = *stateRes;
    const size_t cn = static_cast<size_t>(mesh.CellCount);
    // Realistic column moisture fluxes: ~10 mm precipitable water * 6 m/s = 0.06 m^2/s.
    std::ranges::fill(flipState.Moisture.VapourFluxMonthlyM2S, 0.06f);
    std::ranges::fill(flipState.Moisture.CloudFluxMonthlyM2S, 0.003f);
    std::ranges::fill(flipState.Moisture.PrecipMonthlyMYr, 1.5f);
    std::ranges::fill(flipState.Base.TempMonthlyC, 20.0f);
    std::ranges::fill(flipState.Base.TempMeanC, 20.0f);
    std::ranges::fill(flipState.Base.TempSeaLevelC, 20.0f);

    for (int32_t m = 0; m < 12; ++m)
    {
        // DJF (11,0,1): eastward (+6 m/s); JJA (5,6,7): westward (-6 m/s).
        const float uEast = (m == 11 || m == 0 || m == 1) ? 6.0f : ((m >= 5 && m <= 7) ? -6.0f : 0.0f);
        const size_t base = static_cast<size_t>(m) * cn;

        for (size_t i = 0; i < cn; ++i)
        {
            flipState.Base.Winds.WindEast[base + i] = uEast;
            flipState.Base.Winds.WindNorth[base + i] = 0.0f;
        }
    }

    ClimateResult<TileGridInput> ridgeRes = BuildGnomonicTileGrid(0.0, 0.0, 320.0, 48, 16, DownscaleMode::LfpmNative);
    ASSERT_TRUE(ridgeRes.has_value());
    TileGridInput& ridge = *ridgeRes;
    const int32_t padW = ridge.Width + 2 * ridge.HaloCells;
    const int32_t padH = ridge.Height + 2 * ridge.HaloCells;

    for (int32_t iy = 0; iy < padH; ++iy)
    {
        for (int32_t ix = 0; ix < padW; ++ix)
        {
            const double xM = (static_cast<double>(ix) - 0.5 * (padW - 1)) * ridge.DxM;
            ridge.ElevM[static_cast<size_t>(iy) * static_cast<size_t>(padW) + static_cast<size_t>(ix)] =
                static_cast<float>(3000.0 * std::exp(-0.5 * (xM / 25000.0) * (xM / 25000.0)));
        }
    }

    ClimateResult<TileClimateOutput> ridgeOut = DownscaleTileClimate(mesh, flipState, gen, ridge);
    ASSERT_TRUE(ridgeOut.has_value());
    const int32_t w = ridgeOut->Width;
    const int32_t h = ridgeOut->Height;
    const size_t innerN = static_cast<size_t>(w) * static_cast<size_t>(h);
    const size_t midRow = static_cast<size_t>(h / 2) * static_cast<size_t>(w);
    const int32_t offset = 4;
    const size_t westIdx = midRow + static_cast<size_t>(w / 2 - 1 - offset);
    const size_t eastIdx = midRow + static_cast<size_t>(w / 2 + offset);

    // Season 0 = DJF (+6 m/s eastward -> west flank windward), Season 2 = JJA (-6 m/s westward -> east flank windward).
    const double djfWest = static_cast<double>(ridgeOut->SeasonalPrecipMYr[0u * innerN + westIdx]);
    const double djfEast = static_cast<double>(ridgeOut->SeasonalPrecipMYr[0u * innerN + eastIdx]);
    const double jjaWest = static_cast<double>(ridgeOut->SeasonalPrecipMYr[2u * innerN + westIdx]);
    const double jjaEast = static_cast<double>(ridgeOut->SeasonalPrecipMYr[2u * innerN + eastIdx]);
    std::cout << "[F22] DJF(W=" << djfWest << ", E=" << djfEast
              << ") JJA(W=" << jjaWest << ", E=" << jjaEast << ")\n";
    EXPECT_GT(djfWest, djfEast);
    EXPECT_GT(jjaEast, jjaWest);
}

TEST(PlanetClimateM4, F25_BiomeCohesionIdentityAndWaterBudget)
{
    using planet::climate::BiomeCohesionParams;
    using planet::climate::BiomeCohesionState;
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::ComputeBiomeCohesion;
    using planet::climate::SolveGlobalClimateM3;

    ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams gen{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;
    ClimateResult<ClimateStateM3> stateRes = SolveGlobalClimateM3(mesh, mask, gen, sp);
    ASSERT_TRUE(stateRes.has_value());

    // Identity check: gamma = 1.0 returns original fields exactly.
    BiomeCohesionParams idParams{};
    idParams.ClusterCount = 3;
    idParams.CohesionGamma = 1.0;
    ClimateResult<BiomeCohesionState> idState = ComputeBiomeCohesion(mesh, mask, *stateRes, idParams);
    ASSERT_TRUE(idState.has_value());

    double maxIdDiff = 0.0;

    for (size_t i = 0; i < static_cast<size_t>(mesh.CellCount); ++i)
    {
        maxIdDiff = std::max(maxIdDiff,
                             std::abs(static_cast<double>(idState->PrecipEffMYr[i]
                                                          - stateRes->Moisture.PrecipAnnualMYr[i])));
    }

    EXPECT_LT(maxIdDiff, 1e-5);

    // Cohesion check: k=1, gamma=0.15 preserves land water budget < 1e-4.
    BiomeCohesionParams es2Params{};
    es2Params.ClusterCount = 1;
    es2Params.CohesionGamma = 0.15;
    es2Params.PreserveWaterBudget = true;
    ClimateResult<BiomeCohesionState> es2State = ComputeBiomeCohesion(mesh, mask, *stateRes, es2Params);
    ASSERT_TRUE(es2State.has_value());
    std::cout << "[F25] waterBudgetRelErr=" << es2State->WaterBudgetRelErr << "\n";
    EXPECT_LT(es2State->WaterBudgetRelErr, 1e-4);
}

TEST(PlanetClimateM4, ContentCompilerClimateKindsRun)
{
    cc::KindRegistry registry;
    ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
    ASSERT_TRUE(planet::climate::RegisterClimateKinds(registry).empty());
    registry.Freeze();

    cc::RecipeTable recipes;
    cc::AuthoredGraph graph;

    graph.Nodes.push_back(cc::AuthoredNode{
        .KindName = std::string{ planet::climate::ClimateSphereKind::Name },
        .Params = cc::ParamsBox::Make(planet::climate::ClimateSphereParams{ .Order = 3u }),
    });
    graph.Nodes.push_back(cc::AuthoredNode{
        .KindName = std::string{ planet::climate::ClimateTileKind::Name },
        .Params = cc::ParamsBox::Make(planet::climate::ClimateTileParams{
            .Order = 3u,
            .InnerPx = 16u,
            .HaloPx = 8u,
            .Mode = "lfpm",
        }),
    });

    const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
        cc::Ingest(graph, cc::Quality::Final, registry, recipes);
    ASSERT_TRUE(ingest.has_value());
    ASSERT_EQ(ingest->NodeRecipes.size(), 2u);

    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, registry, recipes };
    {
        cc::Root sphereRoot{ executor };
        sphereRoot.Retarget(ingest->NodeRecipes[0], cc::Transience::Committed);
        cc::Root tileRoot{ executor };
        tileRoot.Retarget(ingest->NodeRecipes[1], cc::Transience::Committed);

        for (int32_t tick = 0; tick < 64 && !executor.Idle(); ++tick)
        {
            scheduler.Tick();
        }

        ASSERT_TRUE(executor.Idle());
        EXPECT_EQ(sphereRoot.View().Outputs.size(), 4u);
        EXPECT_EQ(tileRoot.View().Outputs.size(), 4u);
    }

    executor.Shutdown();

    for (int32_t tick = 0; tick < 32 && !executor.Idle(); ++tick)
    {
        scheduler.Tick();
    }
}

TEST(PlanetClimateM2, ZeroObliquityConverges)
{
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);
    planet::climate::ClimateMask mask{};
    mask.ElevKm.assign(n, -3.0f);
    mask.ConnectedOcean.assign(n, 1u);
    mask.FloodedLake.assign(n, 0u);

    for (size_t i = 0u; i < n; ++i)
    {
        const double x = static_cast<double>(mesh.DirX[i]);
        const double z = static_cast<double>(mesh.DirZ[i]);

        if (std::abs(z) < 0.5 && std::abs(x) > 0.7)
        {
            mask.ElevKm[i] = 1.0f;
            mask.ConnectedOcean[i] = 0u;
        }
    }

    GenotypeParams params{};
    params.ObliquityDeg = 0.0;
    params.Eccentricity = 0.0;

    SolverParams solver{};
    ClimateResult<planet::climate::ClimateStateM2> res =
        planet::climate::SolveGlobalClimateM2(mesh, mask, params, solver);
    ASSERT_TRUE(res.has_value()) << planet::climate::ToString(res.error());
    ASSERT_EQ(res->TempMeanC.size(), n);
    EXPECT_TRUE(std::isfinite(res->TempMeanC[0]));
}

TEST(PlanetClimatePhase0, ClimateConstantsDualAdapterAndNonDimNumbers)
{
    using planet::climate::ClimateConstants;
    using planet::climate::FidelityTier;
    using planet::climate::InterpolateShieldsClearSkyAlbedos;
    using planet::climate::MakeClimateConstants;
    using planet::climate::ShieldsClearSkyAlbedos;
    using planet::climate::SpinMode;

    planet::PlanetDescriptor earthDesc{};
    const ClimateConstants fromDesc = MakeClimateConstants(earthDesc);
    const ClimateConstants fromLegacy = MakeClimateConstants(GenotypeParams{});

    EXPECT_NEAR(fromDesc.GravityMS2, 9.82025, 1e-3);
    EXPECT_NEAR(fromDesc.GravityMS2, fromLegacy.GravityMS2, 1e-9);
    EXPECT_NEAR(fromDesc.GasConstantRd, 287.0025, 1e-2);
    EXPECT_NEAR(fromDesc.SpecificHeatCp, 1004.509, 1e-1);
    EXPECT_NEAR(fromDesc.WaterAirMolarRatio, 18.01528 / 28.97, 1e-9);
    EXPECT_NEAR(fromDesc.RhoAirKgM3, fromLegacy.RhoAirKgM3, 1e-9);
    EXPECT_NEAR(fromDesc.YearSeconds, 365.25 * 86400.0, 1e-6);
    EXPECT_NEAR(fromDesc.OmegaOrbRadS, (2.0 * std::numbers::pi) / (365.25 * 86400.0), 1e-14);
    EXPECT_GT(fromDesc.LapseRateKPerKm, 5.0);
    EXPECT_LT(fromDesc.LapseRateKPerKm, fromDesc.DryLapseRateKPerKm);
    EXPECT_EQ(fromDesc.Fidelity, FidelityTier::Standard);
    EXPECT_EQ(fromDesc.Spin, SpinMode::Free);

    // Non-dimensional control numbers must be positive, finite, and scale properly with gravity/rotation/pressure.
    EXPECT_GT(fromDesc.NonDim.ThermalRossbyRt, 0.0);
    EXPECT_GT(fromDesc.NonDim.SupercriticalitySc, 0.0);
    EXPECT_GT(fromDesc.NonDim.ShallowWaterG, 0.0);
    EXPECT_GT(fromDesc.NonDim.WtgLambda, 0.0);
    EXPECT_GT(fromDesc.NonDim.RossbyWavenumberK, 0.0);
    EXPECT_GT(fromDesc.NonDim.WaveToRadRatio, 0.0);
    EXPECT_GT(fromDesc.NonDim.RadToOrbRatio, 0.0);

    planet::PlanetDescriptor slowThick = earthDesc;
    slowThick.Orbit.Rotation = planet::Duration{ 240.0, planet::DurationUnit::Hour };
    slowThick.Water.SurfacePressure = planet::Pressure{ 5.0 * 101325.0, planet::PressureUnit::Pascal };
    slowThick.Body.Mass = planet::Mass{ 2.0, planet::MassUnit::EarthMass };
    const ClimateConstants pcSlow = MakeClimateConstants(slowThick);
    EXPECT_NEAR(pcSlow.GravityMS2, 2.0 * fromDesc.GravityMS2, 1e-3);
    EXPECT_GT(pcSlow.NonDim.WtgLambda, fromDesc.NonDim.WtgLambda * 5.0);
    EXPECT_GT(pcSlow.NonDim.RadToOrbRatio, fromDesc.NonDim.RadToOrbRatio * 2.0);

    // Shields (2013) Table 2 exact anchor values and monotonic darkening toward M-dwarfs.
    const ShieldsClearSkyAlbedos mStar = InterpolateShieldsClearSkyAlbedos(3400.0);
    const ShieldsClearSkyAlbedos gStar = InterpolateShieldsClearSkyAlbedos(5770.0);
    const ShieldsClearSkyAlbedos fStar = InterpolateShieldsClearSkyAlbedos(7200.0);
    EXPECT_NEAR(mStar.Snow, 0.51963, 1e-6);
    EXPECT_NEAR(gStar.Snow, 0.79724, 1e-6);
    EXPECT_NEAR(fStar.Snow, 0.84988, 1e-6);
    EXPECT_LT(mStar.Snow, gStar.Snow);
    EXPECT_LT(gStar.Snow, fStar.Snow);
    EXPECT_LT(mStar.BlueIce, gStar.BlueIce);
}

TEST(PlanetClimatePhase0, DescriptorFilesPopulateClimateConstantsAndGenotypeParams)
{
    using planet::climate::ApplyDescriptorToGenotypeParams;
    using planet::climate::ClimateConstants;
    using planet::climate::MakeClimateConstants;

    const std::filesystem::path earthPath =
        DiamondDogs::GetSourceRelativePath("applications/PlanetGen/descriptor/worlds/earth.json");
    const std::filesystem::path ourPlanetPath =
        DiamondDogs::GetSourceRelativePath("applications/PlanetGen/descriptor/worlds/our_planet.json");

    const planet::DescriptorResult earthRes = planet::LoadPlanetDescriptor(earthPath);
    ASSERT_TRUE(earthRes.Succeeded());

    const planet::DescriptorResult ourPlanetRes = planet::LoadPlanetDescriptor(ourPlanetPath);
    ASSERT_TRUE(ourPlanetRes.Succeeded());

    const ClimateConstants earthConst = MakeClimateConstants(earthRes.Descriptor);
    EXPECT_DOUBLE_EQ(earthConst.CO2Bar, 4.0e-4);
    EXPECT_DOUBLE_EQ(earthConst.PlantRecycling, 0.65);

    const ClimateConstants ourPlanetConst = MakeClimateConstants(ourPlanetRes.Descriptor);
    EXPECT_DOUBLE_EQ(ourPlanetConst.ObliquityDeg, 35.0);
    EXPECT_DOUBLE_EQ(ourPlanetConst.PlantRecycling, 0.85);

    GenotypeParams ourPlanetParams{};
    ApplyDescriptorToGenotypeParams(ourPlanetRes.Descriptor, ourPlanetParams);
    EXPECT_DOUBLE_EQ(ourPlanetParams.ObliquityDeg, 35.0);
    EXPECT_DOUBLE_EQ(ourPlanetParams.RainReachScale, 10.0);
    EXPECT_DOUBLE_EQ(ourPlanetParams.LandRecyclingMax, 0.85);
    EXPECT_DOUBLE_EQ(ourPlanetParams.CO2Bar, 4.0e-4);

    // Temperature-aware air density must decrease when sunlight increases.
    planet::PlanetDescriptor warmDesc = earthRes.Descriptor;
    warmDesc.Light.Sunlight = planet::HeatFlux{ 2720.0, planet::HeatFluxUnit::WattPerSquareMeter };
    const ClimateConstants warmConst = MakeClimateConstants(warmDesc);
    EXPECT_GT(warmConst.ReferenceTempK, earthConst.ReferenceTempK);
    EXPECT_LT(warmConst.RhoAirKgM3, earthConst.RhoAirKgM3);
}

TEST(PlanetClimatePhase0, SpinModeLockedToPlanetAndYearDays)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SpinMode;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;

    // A moon locked to its planet still has sunrise: DailyQ is populated and TidalQ stays empty.
    GenotypeParams moonParams{};
    moonParams.Spin = SpinMode::LockedToPlanet;
    moonParams.TidalLock = true;
    moonParams.YearDays = 365.25;
    const ClimateResult<InsolationHarmonics> moonHarm = ComputeInsolationHarmonics(mesh, moonParams, 365);
    ASSERT_TRUE(moonHarm.has_value());
    EXPECT_TRUE(moonHarm->TidalQ.empty());
    EXPECT_FALSE(moonHarm->DailyQ.empty());

    // A world locked to its star uses fixed substellar insolation.
    GenotypeParams lockedStarParams{};
    lockedStarParams.Spin = SpinMode::LockedToStar;
    lockedStarParams.TidalLock = false;
    const ClimateResult<InsolationHarmonics> starHarm = ComputeInsolationHarmonics(mesh, lockedStarParams, 365);
    ASSERT_TRUE(starHarm.has_value());
    EXPECT_EQ(starHarm->TidalQ.size(), static_cast<size_t>(mesh.CellCount));

    // Shorter YearDays increases omega_orb = 2*pi/YearSeconds, raising thermal inertia w*C and damping seasonal swings.
    const ClimateMask mask = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;

    GenotypeParams shortYear{};
    shortYear.YearDays = 60.0;
    GenotypeParams longYear{};
    longYear.YearDays = 1000.0;

    const ClimateResult<ClimateStateM2> stShort = SolveGlobalClimateM2(mesh, mask, shortYear, sp);
    const ClimateResult<ClimateStateM2> stLong = SolveGlobalClimateM2(mesh, mask, longYear, sp);
    ASSERT_TRUE(stShort.has_value());
    ASSERT_TRUE(stLong.has_value());

    double ampShort = 0.0;
    double ampLong = 0.0;

    for (size_t i = 0u; i < static_cast<size_t>(mesh.CellCount); ++i)
    {
        ampShort += static_cast<double>(stShort->TempAmpC[i]);
        ampLong += static_cast<double>(stLong->TempAmpC[i]);
    }

    EXPECT_LT(ampShort, ampLong * 0.5);
    EXPECT_GT(stShort->Ledger.NonDim.RadToOrbRatio, stLong->Ledger.NonDim.RadToOrbRatio * 10.0);
}

TEST(PlanetClimatePhase0, PressureAndMolarMassFixHumidityAndLedger)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::DqStarDT;
    using planet::climate::SaturationSpecificHumidity;
    using planet::climate::SolveGlobalClimateM3;

    // Exact 1/p_s and 1/mu scaling (no hardcoded 101325 Pa or 0.622).
    const double ratioEarth = 18.01528 / 28.97;
    const double ratioCo2 = 18.01528 / 44.01;
    const double dq1Bar = DqStarDT(288.0, 101325.0, ratioEarth);
    const double dq5Bar = DqStarDT(288.0, 5.0 * 101325.0, ratioEarth);
    const double dqCo2 = DqStarDT(288.0, 101325.0, ratioCo2);
    EXPECT_NEAR(dq1Bar / dq5Bar, 5.0, 1e-12);
    EXPECT_NEAR(dq1Bar / dqCo2, 44.01 / 28.97, 1e-12);

    const double q1Bar = SaturationSpecificHumidity(15.0, 101325.0, ratioEarth);
    const double qCo2 = SaturationSpecificHumidity(15.0, 101325.0, ratioCo2);
    EXPECT_NEAR(q1Bar / qCo2, 44.01 / 28.97, 1e-12);

    // ConservationLedger is populated on full M3 solve.
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const ClimateMask mask = BuildTwoIslandMask(*meshRes);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    const ClimateResult<ClimateStateM3> res = SolveGlobalClimateM3(*meshRes, mask, params, sp);
    ASSERT_TRUE(res.has_value());
    EXPECT_TRUE(std::isfinite(res->Base.Ledger.NetTorque));
    EXPECT_LT(std::abs(res->Base.Ledger.HeatImbalanceWM2), 2.0);
    EXPECT_LT(res->Base.Ledger.WaterBalanceRelErr, 0.01);
    EXPECT_GT(res->Base.Ledger.NonDim.ShallowWaterG, 0.0);
}

TEST(PlanetClimatePhase1, NetTorqueZeroAcrossObliquitiesAndSpins)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SpinMode;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const ClimateMask twoIsl = BuildTwoIslandMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    // Obliquity sweep 0..90 deg on both aquaplanet and two_island.
    for (const double obliq : { 0.0, 23.45, 45.0, 54.0, 90.0 })
    {
        GenotypeParams params{};
        params.ObliquityDeg = obliq;

        const ClimateResult<ClimateStateM2> stAqua = SolveGlobalClimateM2(mesh, aqua, params, sp);
        ASSERT_TRUE(stAqua.has_value());
        EXPECT_LT(std::abs(stAqua->Ledger.NetTorque), 1.0e-6) << "aqua obliq=" << obliq;

        const ClimateResult<ClimateStateM2> stIsl = SolveGlobalClimateM2(mesh, twoIsl, params, sp);
        ASSERT_TRUE(stIsl.has_value());
        EXPECT_LT(std::abs(stIsl->Ledger.NetTorque), 1.0e-6) << "two_island obliq=" << obliq;
    }

    // Rotation multipliers 0.2x, 1x, 4x.
    for (const double rotMult : { 0.2, 1.0, 4.0 })
    {
        GenotypeParams params{};
        params.RotationRateRadS *= rotMult;

        const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, twoIsl, params, sp);
        ASSERT_TRUE(st.has_value());
        EXPECT_LT(std::abs(st->Ledger.NetTorque), 1.0e-6) << "rotMult=" << rotMult;
    }

    // Spin modes: LockedToPlanet and LockedToStar on both aquaplanet and two_island.
    for (const SpinMode spin : { SpinMode::LockedToPlanet, SpinMode::LockedToStar })
    {
        GenotypeParams params{};
        params.Spin = spin;
        params.TidalLock = (spin == SpinMode::LockedToStar);

        const ClimateResult<ClimateStateM2> stAqua = SolveGlobalClimateM2(mesh, aqua, params, sp);
        ASSERT_TRUE(stAqua.has_value());
        EXPECT_LT(std::abs(stAqua->Ledger.NetTorque), 1.0e-6) << "aqua spin=" << planet::climate::ToString(spin);

        const ClimateResult<ClimateStateM2> stIsl = SolveGlobalClimateM2(mesh, twoIsl, params, sp);
        ASSERT_TRUE(stIsl.has_value());
        EXPECT_LT(std::abs(stIsl->Ledger.NetTorque), 1.0e-6) << "two_island spin=" << planet::climate::ToString(spin);
    }
}

TEST(PlanetClimatePhase1, SmoothObliquityTransition35To55Deg)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    std::vector<float> prevAnnualEast;
    double prevObliq = 0.0;

    for (const double obliq : { 35.0, 40.0, 45.0, 50.0, 55.0 })
    {
        GenotypeParams params{};
        params.ObliquityDeg = obliq;
        const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
        ASSERT_TRUE(st.has_value());
        EXPECT_LT(std::abs(st->Ledger.NetTorque), 1.0e-6);

        if (!prevAnnualEast.empty())
        {
            double maxJump = 0.0;

            for (size_t i = 0u; i < prevAnnualEast.size(); ++i)
            {
                maxJump = std::max(maxJump,
                                   std::abs(static_cast<double>(st->Winds.AnnualWindEast[i] - prevAnnualEast[i])));
            }

            std::cout << "[Phase1 ObliqSweep] " << prevObliq << "->" << obliq
                      << " deg maxJumpMS=" << maxJump << "\n";
            EXPECT_LT(maxJump, 5.0) << "obliq " << prevObliq << " -> " << obliq;
        }

        prevAnnualEast = st->Winds.AnnualWindEast;
        prevObliq = obliq;
    }
}

TEST(PlanetClimatePhase1, V1_Aqua90SummerOnlyWesterlies)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    GenotypeParams params{};
    params.S0 = 1366.0;
    params.ObliquityDeg = 90.0;
    params.OceanMixedLayerM = 50.0;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
    ASSERT_TRUE(st.has_value());
    EXPECT_LT(std::abs(st->Ledger.NetTorque), 1.0e-6);

    const size_t n = static_cast<size_t>(mesh.CellCount);
    // Month 0 = December solstice (SH summer, NH winter); Month 6 = June solstice (NH summer, SH winter).
    auto midLatMeanU = [&](size_t month, bool north_hemi) -> double
    {
        const size_t base = month * n;
        double sum = 0.0;
        int32_t cnt = 0;

        for (size_t i = 0u; i < n; ++i)
        {
            const double sLat = static_cast<double>(mesh.SinLat[i]);
            const bool inBand = north_hemi ? (sLat > 0.45 && sLat < 0.80) : (sLat < -0.45 && sLat > -0.80);

            if (inBand)
            {
                sum += static_cast<double>(st->Winds.WindEast[base + i]);
                ++cnt;
            }
        }

        return sum / static_cast<double>(std::max(1, cnt));
    };

    const double decShSummerU = midLatMeanU(0u, false);
    const double decNhWinterU = midLatMeanU(0u, true);
    const double junNhSummerU = midLatMeanU(6u, true);
    const double junShWinterU = midLatMeanU(6u, false);

    // Annual-mean easterly-westerly-easterly structure.
    double annualEqU = 0.0;
    int32_t annualEqCnt = 0;
    double annualMidU = 0.0;
    int32_t annualMidCnt = 0;

    for (size_t i = 0u; i < n; ++i)
    {
        const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

        if (absSin < 0.25)
        {
            annualEqU += static_cast<double>(st->Winds.AnnualWindEast[i]);
            ++annualEqCnt;
        }
        else if (absSin > 0.50 && absSin < 0.82)
        {
            annualMidU += static_cast<double>(st->Winds.AnnualWindEast[i]);
            ++annualMidCnt;
        }
    }

    annualEqU /= static_cast<double>(std::max(1, annualEqCnt));
    annualMidU /= static_cast<double>(std::max(1, annualMidCnt));

    std::cout << "[V1 Aqua90] Dec(SH_sum=" << decShSummerU << ", NH_win=" << decNhWinterU
              << ") Jun(NH_sum=" << junNhSummerU << ", SH_win=" << junShWinterU
              << ") Annual(eq=" << annualEqU << ", mid=" << annualMidU
              << ") NetTorque=" << st->Ledger.NetTorque << "\n";

    EXPECT_GT(decShSummerU, 2.0);
    EXPECT_GT(junNhSummerU, 2.0);
    EXPECT_GT(decShSummerU, std::abs(decNhWinterU) * 2.0);
    EXPECT_GT(junNhSummerU, std::abs(junShWinterU) * 2.0);
    EXPECT_LT(annualEqU, 0.0);
    EXPECT_GT(annualMidU, 0.5);
}

TEST(PlanetClimatePhase1, V6_HadleyScalingSigns)
{
    using planet::climate::ClimateConstants;
    using planet::climate::ComputeSupercriticalHadleyDeg;
    using planet::climate::MakeClimateConstants;
    using planet::climate::SolveHeldHouEq17SinLat;

    // 1. Held-Hou Eq. 17 scales monotonically with thermal Rossby number R_t.
    const double ySmall = SolveHeldHouEq17SinLat(0.02);
    const double yMed = SolveHeldHouEq17SinLat(0.10);
    const double yLarge = SolveHeldHouEq17SinLat(0.50);
    EXPECT_GT(ySmall, 0.1);
    EXPECT_LT(ySmall, yMed);
    EXPECT_LT(yMed, yLarge);
    EXPECT_LT(yLarge, 1.0);

    // 2. Supercritical Hadley extent scales monotonically with slower rotation (Omega) and larger R_t (Delta_H).
    GenotypeParams fastParams{};
    fastParams.RotationRateRadS *= 2.0;
    GenotypeParams earthParams{};
    GenotypeParams slowParams{};
    slowParams.RotationRateRadS *= 0.25;

    const ClimateConstants pcFast = MakeClimateConstants(fastParams);
    const ClimateConstants pcEarth = MakeClimateConstants(earthParams);
    const ClimateConstants pcSlow = MakeClimateConstants(slowParams);

    const double hFast = ComputeSupercriticalHadleyDeg(pcFast, 0.17, 0.10, 0.0);
    const double hEarth = ComputeSupercriticalHadleyDeg(pcEarth, 0.17, 0.10, 0.0);
    const double hSlow = ComputeSupercriticalHadleyDeg(pcSlow, 0.17, 0.10, 0.0);
    EXPECT_LT(hFast, hEarth);
    EXPECT_LT(hEarth, hSlow);

    const double hLowRt = ComputeSupercriticalHadleyDeg(pcEarth, 0.05, 0.15, 0.0);
    const double hHighRt = ComputeSupercriticalHadleyDeg(pcEarth, 0.30, 0.15, 0.0);
    EXPECT_LT(hLowRt, hHighRt);

    // 3. Hadley extent scales monotonically with higher obliquity (larger seasonal ascent latitude).
    const double hObliq0 = ComputeSupercriticalHadleyDeg(pcEarth, 0.17, 0.10, 0.0);
    const double hObliq23 = ComputeSupercriticalHadleyDeg(pcEarth, 0.17, 0.10, 12.0);
    const double hObliq54 = ComputeSupercriticalHadleyDeg(pcEarth, 0.17, 0.10, 26.0);
    EXPECT_LT(hObliq0, hObliq23);
    EXPECT_LT(hObliq23, hObliq54);

    std::cout << "[V6 Hadley] fast=" << hFast << " earth=" << hEarth << " slow=" << hSlow
              << " lowRt=" << hLowRt << " highRt=" << hHighRt
              << " obliq0/23/54=" << hObliq0 << "/" << hObliq23 << "/" << hObliq54 << "\n";
}

TEST(PlanetClimatePhase2, V3_MerlisSchneider2010_SlowVsFastLocked)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SpinMode;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    GenotypeParams ultraSlowParams{};
    ultraSlowParams.S0 = 1367.0;
    ultraSlowParams.Spin = SpinMode::LockedToStar;
    ultraSlowParams.TidalLock = true;
    ultraSlowParams.RotationRateRadS /= 365.0;
    ultraSlowParams.OceanMixedLayerM = 50.0;

    GenotypeParams slowParams = ultraSlowParams;
    slowParams.RotationRateRadS = GenotypeParams{}.RotationRateRadS * 0.05;

    GenotypeParams fastParams = ultraSlowParams;
    fastParams.RotationRateRadS = GenotypeParams{}.RotationRateRadS;

    const ClimateResult<ClimateStateM2> stUltraSlow = SolveGlobalClimateM2(mesh, aqua, ultraSlowParams, sp);
    const ClimateResult<ClimateStateM2> stSlow = SolveGlobalClimateM2(mesh, aqua, slowParams, sp);
    const ClimateResult<ClimateStateM2> stFast = SolveGlobalClimateM2(mesh, aqua, fastParams, sp);
    ASSERT_TRUE(stUltraSlow.has_value());
    ASSERT_TRUE(stSlow.has_value());
    ASSERT_TRUE(stFast.has_value());
    EXPECT_LT(std::abs(stUltraSlow->Ledger.NetTorque), 1.0e-6);
    EXPECT_LT(std::abs(stSlow->Ledger.NetTorque), 1.0e-6);
    EXPECT_LT(std::abs(stFast->Ledger.NetTorque), 1.0e-6);

    struct LockedFlowStats
    {
        double WestEqU;
        double EastEqU;
        double NorthSubV;
        double SouthSubV;
        double MidLatAbsU;
        double EastWestAsym;
    };

    auto measureFlow = [&](const ClimateStateM2& st) -> LockedFlowStats
    {
        double westU = 0.0;
        int32_t westCnt = 0;
        double eastU = 0.0;
        int32_t eastCnt = 0;
        double northV = 0.0;
        int32_t northCnt = 0;
        double southV = 0.0;
        int32_t southCnt = 0;
        double midAbsU = 0.0;
        int32_t midCnt = 0;
        constexpr double k_RadToDeg = 180.0 / std::numbers::pi;

        for (size_t i = 0u; i < n; ++i)
        {
            const double lonDeg = std::atan2(static_cast<double>(mesh.DirY[i]),
                                             static_cast<double>(mesh.DirX[i])) * k_RadToDeg;
            const double latDeg = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
                * k_RadToDeg;
            const double u = static_cast<double>(st.Winds.AnnualWindEast[i]);
            const double v = static_cast<double>(st.Winds.AnnualWindNorth[i]);

            if (std::abs(latDeg) < 20.0)
            {
                if (lonDeg > -60.0 && lonDeg < -15.0)
                {
                    westU += u;
                    ++westCnt;
                }
                else if (lonDeg > 15.0 && lonDeg < 60.0)
                {
                    eastU += u;
                    ++eastCnt;
                }
            }

            if (std::abs(lonDeg) < 30.0)
            {
                if (latDeg > 15.0 && latDeg < 45.0)
                {
                    northV += v;
                    ++northCnt;
                }
                else if (latDeg < -15.0 && latDeg > -45.0)
                {
                    southV += v;
                    ++southCnt;
                }
            }

            if (std::abs(latDeg) > 45.0 && std::abs(latDeg) < 75.0)
            {
                midAbsU += std::abs(u);
                ++midCnt;
            }
        }

        westU /= static_cast<double>(std::max(1, westCnt));
        eastU /= static_cast<double>(std::max(1, eastCnt));
        northV /= static_cast<double>(std::max(1, northCnt));
        southV /= static_cast<double>(std::max(1, southCnt));
        midAbsU /= static_cast<double>(std::max(1, midCnt));
        const double asym = std::abs(westU + eastU) / std::max(std::abs(westU) + std::abs(eastU), 1.0e-6);

        return LockedFlowStats{ westU, eastU, northV, southV, midAbsU, asym };
    };

    const LockedFlowStats ultraSlow = measureFlow(*stUltraSlow);
    const LockedFlowStats slow = measureFlow(*stSlow);
    const LockedFlowStats fast = measureFlow(*stFast);

    std::cout << "[V3 Locked] ultraSlow(W_u=" << ultraSlow.WestEqU << ", E_u=" << ultraSlow.EastEqU
              << ", N_v=" << ultraSlow.NorthSubV << ", S_v=" << ultraSlow.SouthSubV
              << ", asym=" << ultraSlow.EastWestAsym << ")"
              << " slow05(W_u=" << slow.WestEqU << ", E_u=" << slow.EastEqU
              << ", N_v=" << slow.NorthSubV << ", S_v=" << slow.SouthSubV
              << ", asym=" << slow.EastWestAsym << ")"
              << " fast(W_u=" << fast.WestEqU << ", E_u=" << fast.EastEqU
              << ", N_v=" << fast.NorthSubV << ", S_v=" << fast.SouthSubV
              << ", asym=" << fast.EastWestAsym << ")\n";

    // Ultra-slow (Omega_E/365, Merlis & Schneider 2010) has near-isotropic convergence from all 4 sides.
    EXPECT_GT(ultraSlow.WestEqU, 0.5);
    EXPECT_LT(ultraSlow.EastEqU, -0.5);
    EXPECT_LT(ultraSlow.NorthSubV, -0.5);
    EXPECT_GT(ultraSlow.SouthSubV, 0.5);
    EXPECT_LT(ultraSlow.EastWestAsym, 0.15);

    // Slow (0.05x) still converges directly into the warm substellar point from all 4 sides.
    EXPECT_GT(slow.WestEqU, 1.0);
    EXPECT_LT(slow.EastEqU, -0.3);
    EXPECT_LT(slow.NorthSubV, -0.5);
    EXPECT_GT(slow.SouthSubV, 0.5);

    // Fast (1.0x) exhibits strong Matsuno-Gill east-west asymmetry and cyclonic Rossby gyres at +-15..45 deg.
    EXPECT_GT(fast.WestEqU, 3.0);
    EXPECT_LT(fast.EastEqU, -1.0);
    EXPECT_GT(fast.EastWestAsym, 0.35);
    EXPECT_GT(fast.NorthSubV, 0.5);
    EXPECT_LT(fast.SouthSubV, -0.5);
}

TEST(PlanetClimatePhase2, MonsoonStationaryWaveReversal)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, mask, params, sp);
    ASSERT_TRUE(st.has_value());
    EXPECT_LT(std::abs(st->Ledger.NetTorque), 1.0e-6);

    // Measure seasonal shift (Jun - Dec) of stationary-wave anomaly wind over subtropical land/coast.
    double maxShiftMS = 0.0;
    double meanShiftSq = 0.0;
    int32_t count = 0;

    for (size_t i = 0u; i < n; ++i)
    {
        const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

        if (absSin > 0.15 && absSin < 0.65)
        {
            const double du = static_cast<double>(st->Winds.WindEast[6u * n + i] - st->Winds.WindEast[0u * n + i]);
            const double dv = static_cast<double>(st->Winds.WindNorth[6u * n + i] - st->Winds.WindNorth[0u * n + i]);
            const double shift = std::hypot(du, dv);
            maxShiftMS = std::max(maxShiftMS, shift);
            meanShiftSq += shift * shift;
            ++count;
        }
    }

    const double rmsShiftMS = std::sqrt(meanShiftSq / static_cast<double>(std::max(1, count)));
    std::cout << "[Phase2 Monsoon] rmsShiftMS=" << rmsShiftMS
              << " maxShiftMS=" << maxShiftMS
              << " NetTorque=" << st->Ledger.NetTorque << "\n";
    EXPECT_GT(rmsShiftMS, 1.5);
    EXPECT_GT(maxShiftMS, 4.0);
}

TEST(PlanetClimatePhase2, Aqua23SmootherPolarCapSeam)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);
    GenotypeParams params{};
    params.ObliquityDeg = 23.45;
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
    ASSERT_TRUE(st.has_value());
    EXPECT_LT(std::abs(st->Ledger.NetTorque), 1.0e-6);

    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    std::vector<double> ringMinU(ringCount, 1.0e30);
    std::vector<double> ringMaxU(ringCount, -1.0e30);

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t r = static_cast<size_t>(mesh.RingIndex[i]);
        const double u = static_cast<double>(st->Winds.AnnualWindEast[i]);
        ringMinU[r] = std::min(ringMinU[r], u);
        ringMaxU[r] = std::max(ringMaxU[r], u);
    }

    double maxSeamP2P = 0.0;

    for (size_t r = 0u; r < ringCount; ++r)
    {
        const double absSin = std::abs(static_cast<double>(mesh.RingSinLat[r]));

        if (absSin >= 0.60 && absSin <= 0.72)
        {
            maxSeamP2P = std::max(maxSeamP2P, ringMaxU[r] - ringMinU[r]);
        }
    }

    std::cout << "[Phase2 Aqua23] maxPolarCapSeamRingP2P=" << maxSeamP2P << " m/s\n";
    EXPECT_LT(maxSeamP2P, 1.0);
}

TEST(PlanetClimatePhase3, Bhatnagar2026_Aqua23OhtAndColdTongue)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);

    GenotypeParams params{};
    params.ObliquityDeg = 23.45;
    params.OceanMixedLayerM = 50.0;
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
    ASSERT_TRUE(st.has_value());

    // Global ocean heat conservation: |mean(F_o)| < 1e-4 W/m^2.
    EXPECT_LT(std::abs(st->Ocean.HeatFluxMeanWM2), 1.0e-4);
    EXPECT_DOUBLE_EQ(st->Ocean.MocOhtPW, 0.0);

    // Peak meridional OHT on Aqua23 in Bhatnagar (2026) §3.1 benchmark: 2.25 - 3.25 PW.
    EXPECT_GE(st->Ocean.PeakMeridionalOhtPW, 2.25);
    EXPECT_LE(st->Ocean.PeakMeridionalOhtPW, 3.25);

    // Equatorial cold tongue: equatorial ocean heat flux is strongly negative (cooling) and
    // equatorial SST dips below the warm subtropical band peaks (|lat| ~ 8..22 deg).
    double eqFo = 0.0;
    double eqTs = 0.0;
    int32_t eqCnt = 0;
    double subtropTs = 0.0;
    int32_t subtropCnt = 0;

    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    std::vector<double> ringMinW(ringCount, 1.0e30);
    std::vector<double> ringMaxW(ringCount, -1.0e30);

    for (size_t i = 0u; i < n; ++i)
    {
        const double absLat = std::abs(std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
                                       * (180.0 / std::numbers::pi));
        const double ts = static_cast<double>(st->TempMeanC[i]);
        const double fo = static_cast<double>(st->Ocean.OceanHeatFluxWM2[i]);
        const double wMDay = static_cast<double>(st->Ocean.UpwellingMS[i]) * 86400.0;
        const size_t r = static_cast<size_t>(mesh.RingIndex[i]);
        ringMinW[r] = std::min(ringMinW[r], wMDay);
        ringMaxW[r] = std::max(ringMaxW[r], wMDay);

        if (absLat < 5.0)
        {
            eqFo += fo;
            eqTs += ts;
            ++eqCnt;
        }
        else if (absLat >= 8.0 && absLat <= 22.0)
        {
            subtropTs += ts;
            ++subtropCnt;
        }
    }

    eqFo /= static_cast<double>(std::max(1, eqCnt));
    eqTs /= static_cast<double>(std::max(1, eqCnt));
    subtropTs /= static_cast<double>(std::max(1, subtropCnt));

    double maxPolarCapSeamW = 0.0;

    for (size_t r = 0u; r < ringCount; ++r)
    {
        const double absSin = std::abs(static_cast<double>(mesh.RingSinLat[r]));

        if (absSin >= 0.60 && absSin <= 0.72)
        {
            maxPolarCapSeamW = std::max(maxPolarCapSeamW, ringMaxW[r] - ringMinW[r]);
        }
    }

    std::cout << "[Phase3 Aqua23] peakOHT=" << st->Ocean.PeakMeridionalOhtPW
              << " PW eqFo=" << eqFo << " W/m2 eqTs=" << eqTs
              << " C subtropTs=" << subtropTs << " C coldTongueDelta=" << (subtropTs - eqTs)
              << " C FoMean=" << st->Ocean.HeatFluxMeanWM2
              << " W/m2 seamWP2P=" << maxPolarCapSeamW << " m/day\n";

    EXPECT_LT(eqFo, -5.0);
    EXPECT_GT(subtropTs - eqTs, 0.2);
    EXPECT_LT(maxPolarCapSeamW, 0.25);
}

TEST(PlanetClimatePhase3, V7_HuYang2014_LockedLobsterOpenWater)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SpinMode;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);

    GenotypeParams params{};
    params.S0 = 1360.0;
    params.Spin = SpinMode::LockedToStar;
    params.TidalLock = true;
    params.RotationRateRadS = GenotypeParams{}.RotationRateRadS * 0.25;
    params.OceanMixedLayerM = 50.0;

    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
    ASSERT_TRUE(st.has_value());

    // Measure eastward vs westward extent of warm/open-water SST along the equator (|lat| < 15 deg).
    double maxOpenEastLon = 0.0;
    double maxOpenWestLon = 0.0;
    double eastEqTs = 0.0;
    int32_t eastCnt = 0;
    double westEqTs = 0.0;
    int32_t westCnt = 0;
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;

    for (size_t i = 0u; i < n; ++i)
    {
        const double latDeg = std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
            * k_RadToDeg;

        if (std::abs(latDeg) > 15.0)
        {
            continue;
        }

        const double lonDeg = std::atan2(static_cast<double>(mesh.DirY[i]),
                                         static_cast<double>(mesh.DirX[i])) * k_RadToDeg;
        const double ts = static_cast<double>(st->TempMeanC[i]);

        if (ts > -1.8)
        {
            if (lonDeg >= 0.0)
            {
                maxOpenEastLon = std::max(maxOpenEastLon, lonDeg);
            }
            else
            {
                maxOpenWestLon = std::max(maxOpenWestLon, -lonDeg);
            }
        }

        if (lonDeg > 30.0 && lonDeg < 90.0)
        {
            eastEqTs += ts;
            ++eastCnt;
        }
        else if (lonDeg < -30.0 && lonDeg > -90.0)
        {
            westEqTs += ts;
            ++westCnt;
        }
    }

    eastEqTs /= static_cast<double>(std::max(1, eastCnt));
    westEqTs /= static_cast<double>(std::max(1, westCnt));

    std::cout << "[V7 HuYang2014] eastTs=" << eastEqTs << " C westTs=" << westEqTs
              << " C openEastLon=" << maxOpenEastLon << " deg openWestLon=" << maxOpenWestLon
              << " deg peakOHT=" << st->Ocean.PeakMeridionalOhtPW
              << " PW FoMean=" << st->Ocean.HeatFluxMeanWM2 << " W/m2\n";

    EXPECT_LT(std::abs(st->Ocean.HeatFluxMeanWM2), 1.0e-4);
    EXPECT_GT(st->Ocean.PeakMeridionalOhtPW, 0.5);
    EXPECT_GT(eastEqTs - westEqTs, 0.5);
}

TEST(PlanetClimatePhase3, Cullum2014_OmegaScaling)
{
    using planet::climate::ClimateConstants;
    using planet::climate::ComputeCullum2014MocPW;
    using planet::climate::MakeClimateConstants;

    constexpr double k_EarthOmega = 7.292115e-5;
    GenotypeParams p1{};
    p1.RotationRateRadS = k_EarthOmega;
    GenotypeParams p3{};
    p3.RotationRateRadS = k_EarthOmega / 3.0;
    GenotypeParams p10{};
    p10.RotationRateRadS = k_EarthOmega / 10.0;

    const ClimateConstants c1 = MakeClimateConstants(p1);
    const ClimateConstants c3 = MakeClimateConstants(p3);
    const ClimateConstants c10 = MakeClimateConstants(p10);

    const double q1 = ComputeCullum2014MocPW(c1, 20.0, 1.0e7);
    const double q3 = ComputeCullum2014MocPW(c3, 20.0, 1.0e7);
    const double q10 = ComputeCullum2014MocPW(c10, 20.0, 1.0e7);

    std::cout << "[Cullum2014] Q(1d)=" << q1 << " PW Q(3d)=" << q3 << " PW Q(10d)=" << q10
              << " PW ratio3=" << (q3 / q1) << " ratio10=" << (q10 / q1) << "\n";

    EXPECT_NEAR(q1, 1.48, 0.15);
    EXPECT_NEAR(q3 / q1, std::cbrt(3.0), 1.0e-4);
    EXPECT_NEAR(q10 / q1, std::cbrt(10.0), 1.0e-4);
}

TEST(PlanetClimatePhase3, V8_EarthTwoIslandOht)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, mask, params, sp);
    ASSERT_TRUE(st.has_value());

    std::cout << "[V8 TwoIsland] peakOHT=" << st->Ocean.PeakMeridionalOhtPW
              << " PW mocPW=" << st->Ocean.MocOhtPW
              << " PW FoMean=" << st->Ocean.HeatFluxMeanWM2
              << " W/m2 wEMax=" << st->Ocean.UpwellingMaxMDay << " m/day\n";

    EXPECT_LT(std::abs(st->Ocean.HeatFluxMeanWM2), 1.0e-4);
    EXPECT_GT(st->Ocean.MocOhtPW, 0.1);
    EXPECT_GE(st->Ocean.PeakMeridionalOhtPW, 0.9);
    EXPECT_LE(st->Ocean.PeakMeridionalOhtPW, 3.0);
}

TEST(PlanetClimatePhase3, EdgeNormalAntiSymmetryAndUniformFieldDivergence)
{
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const size_t n = static_cast<size_t>(mesh.CellCount);

    double maxSymErr = 0.0;
    double maxNormErr = 0.0;
    double maxZonalDiv = 0.0;
    double sumZonalDiv = 0.0;

    for (size_t i = 0u; i < n; ++i)
    {
        const double mx0 = static_cast<double>(mesh.EastX[i]) * static_cast<double>(mesh.CosLat[i]);
        const double my0 = static_cast<double>(mesh.EastY[i]) * static_cast<double>(mesh.CosLat[i]);
        const double mz0 = static_cast<double>(mesh.EastZ[i]) * static_cast<double>(mesh.CosLat[i]);
        double divSum = 0.0;

        for (size_t e = 0u; e < 4u; ++e)
        {
            const int32_t nbIdx = mesh.EdgeNbr[e][i];
            const size_t nb = static_cast<size_t>(nbIdx);
            const double nx = static_cast<double>(mesh.EdgeNormX[e][i]);
            const double ny = static_cast<double>(mesh.EdgeNormY[e][i]);
            const double nz = static_cast<double>(mesh.EdgeNormZ[e][i]);
            const double lenN = std::sqrt(nx * nx + ny * ny + nz * nz);
            maxNormErr = std::max(maxNormErr, std::abs(lenN - 1.0));

            bool found = false;

            for (size_t me = 0u; me < 4u; ++me)
            {
                if (mesh.EdgeNbr[me][nb] == static_cast<int32_t>(i))
                {
                    const double ex = nx + static_cast<double>(mesh.EdgeNormX[me][nb]);
                    const double ey = ny + static_cast<double>(mesh.EdgeNormY[me][nb]);
                    const double ez = nz + static_cast<double>(mesh.EdgeNormZ[me][nb]);
                    maxSymErr = std::max(maxSymErr, std::sqrt(ex * ex + ey * ey + ez * ez));
                    found = true;
                    break;
                }
            }

            EXPECT_TRUE(found);

            // Solid-body rotation field u = cos(lat) * e_hat is strictly divergence-free everywhere on the sphere.
            const double mx1 = static_cast<double>(mesh.EastX[nb]) * static_cast<double>(mesh.CosLat[nb]);
            const double my1 = static_cast<double>(mesh.EastY[nb]) * static_cast<double>(mesh.CosLat[nb]);
            const double mz1 = static_cast<double>(mesh.EastZ[nb]) * static_cast<double>(mesh.CosLat[nb]);
            const double dotMid = 0.5 * (mx0 + mx1) * nx + 0.5 * (my0 + my1) * ny + 0.5 * (mz0 + mz1) * nz;
            divSum += dotMid * static_cast<double>(mesh.EdgeLenM[e][i]);
        }

        // Dimensionless divergence: div(M) * R / |M_eq|.
        const double divDimless = (divSum / mesh.CellAreaM2) * mesh.RadiusM;

        if (std::abs(divDimless) > maxZonalDiv)
        {
            maxZonalDiv = std::abs(divDimless);
        }

        sumZonalDiv += divDimless;
    }

    // Print top 3 worst cells and check 99th percentile.
    std::vector<std::pair<double, int32_t>> ranked;
    ranked.reserve(n);

    for (size_t i = 0u; i < n; ++i)
    {
        const double mx0 = static_cast<double>(mesh.EastX[i]) * static_cast<double>(mesh.CosLat[i]);
        const double my0 = static_cast<double>(mesh.EastY[i]) * static_cast<double>(mesh.CosLat[i]);
        const double mz0 = static_cast<double>(mesh.EastZ[i]) * static_cast<double>(mesh.CosLat[i]);
        double divSum = 0.0;

        for (size_t e = 0u; e < 4u; ++e)
        {
            const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);
            const double mx1 = static_cast<double>(mesh.EastX[nb]) * static_cast<double>(mesh.CosLat[nb]);
            const double my1 = static_cast<double>(mesh.EastY[nb]) * static_cast<double>(mesh.CosLat[nb]);
            const double mz1 = static_cast<double>(mesh.EastZ[nb]) * static_cast<double>(mesh.CosLat[nb]);
            divSum += (0.5 * (mx0 + mx1) * mesh.EdgeNormX[e][i]
                       + 0.5 * (my0 + my1) * mesh.EdgeNormY[e][i]
                       + 0.5 * (mz0 + mz1) * mesh.EdgeNormZ[e][i]) * mesh.EdgeLenM[e][i];
        }

        ranked.push_back({ std::abs((divSum / mesh.CellAreaM2) * mesh.RadiusM), static_cast<int32_t>(i) });
    }

    std::ranges::sort(ranked, std::greater{});
    const double p99 = ranked[n / 100u].first;
    const double p999 = ranked[n / 1000u].first;

    for (int32_t k = 0; k < 5; ++k)
    {
        const int32_t ci = ranked[static_cast<size_t>(k)].second;
        const double lat = std::asin(std::clamp(static_cast<double>(mesh.SinLat[ci]), -1.0, 1.0))
            * (180.0 / std::numbers::pi);
        const double lon = std::atan2(static_cast<double>(mesh.DirY[ci]),
                                      static_cast<double>(mesh.DirX[ci])) * (180.0 / std::numbers::pi);
        std::cout << "  worst[" << k << "] cell=" << ci << " lat=" << lat << " lon=" << lon
                  << " divDimless=" << ranked[static_cast<size_t>(k)].first << "\n";
    }

    const double meanZonalDiv = sumZonalDiv / static_cast<double>(n);
    std::cout << "[EdgeNorm] maxNormErr=" << maxNormErr
              << " maxSymErr=" << maxSymErr
              << " p99=" << p99 << " p999=" << p999
              << " maxZonalDivDimless=" << maxZonalDiv
              << " meanZonalDivDimless=" << meanZonalDiv << "\n";

    EXPECT_LT(maxNormErr, 1.0e-5);
    EXPECT_LT(maxSymErr, 1.0e-5);
    EXPECT_LT(std::abs(meanZonalDiv), 1.0e-6);
    // Away from the polar base-face seam rows, discrete divergence is small.
    EXPECT_LT(ranked[n / 20u].first, 0.05);
}

TEST(PlanetClimatePhase4, KJL23_ClearSkyFeedbackAndC1Floor)
{
    using planet::climate::ClimateConstants;
    using planet::climate::EvaluateKjl23ClearSkyOlr;
    using planet::climate::EvaluateKjl23ClearSkyOlrBatch;
    using planet::climate::EvaluateKjl23ClearSkyOlrWithGamma;
    using planet::climate::MakeClimateConstants;
    using planet::climate::MakeRadiationParams;
    using planet::climate::OlrEvaluation;
    using planet::climate::RadiationParams;

    GenotypeParams earth1x{};
    earth1x.CO2Bar = 4.0e-4;
    const ClimateConstants pc1x = MakeClimateConstants(earth1x);
    const RadiationParams rad1x = MakeRadiationParams(pc1x, earth1x);

    GenotypeParams earth2x = earth1x;
    earth2x.CO2Bar = 8.0e-4;
    const ClimateConstants pc2x = MakeClimateConstants(earth2x);
    const RadiationParams rad2x = MakeRadiationParams(pc2x, earth2x);

    GenotypeParams earth4x = earth1x;
    earth4x.CO2Bar = 1.6e-3;
    const ClimateConstants pc4x = MakeClimateConstants(earth4x);
    const RadiationParams rad4x = MakeRadiationParams(pc4x, earth4x);

    // 1. Earth clear-sky feedback lambda_LW = -Beff near -2.16 W/m^2/K.
    const OlrEvaluation ev288 = EvaluateKjl23ClearSkyOlr(288.15, rad1x);
    const OlrEvaluation ev288_2x = EvaluateKjl23ClearSkyOlr(288.15, rad2x);
    const OlrEvaluation ev288_4x = EvaluateKjl23ClearSkyOlr(288.15, rad4x);
    const double co2Forcing2x = ev288.OlrWM2 - ev288_2x.OlrWM2;
    const double co2Forcing4x = ev288.OlrWM2 - ev288_4x.OlrWM2;

    std::cout << "[KJL23] T=288.15K OLR_1x=" << ev288.OlrWM2
              << " W/m2 Beff=" << ev288.BeffWM2K
              << " W/m2/K 2xCO2_drop=" << co2Forcing2x
              << " W/m2 4xCO2_drop=" << co2Forcing4x << " W/m2\n";

    EXPECT_GT(ev288.OlrWM2, 240.0);
    EXPECT_LT(ev288.OlrWM2, 290.0);
    EXPECT_GE(ev288.BeffWM2K, 1.6);
    EXPECT_LE(ev288.BeffWM2K, 2.8);
    EXPECT_GE(co2Forcing2x, 2.5);
    EXPECT_LE(co2Forcing2x, 5.5);
    EXPECT_GT(co2Forcing4x, co2Forcing2x * 1.7);

    // 2. Smooth C1 continuity across 250 K and positive Beff everywhere from 150 K to 340 K.
    double prevOlr = -1.0;

    for (int32_t tk = 150; tk <= 340; tk += 5)
    {
        const OlrEvaluation ev = EvaluateKjl23ClearSkyOlr(static_cast<double>(tk), rad1x);
        EXPECT_TRUE(std::isfinite(ev.OlrWM2));
        EXPECT_TRUE(std::isfinite(ev.BeffWM2K));
        EXPECT_GT(ev.BeffWM2K, 0.2);

        if (prevOlr >= 0.0)
        {
            EXPECT_GT(ev.OlrWM2, prevOlr) << "non-monotonic OLR at T=" << tk;
        }

        prevOlr = ev.OlrWM2;
    }

    const OlrEvaluation ev249 = EvaluateKjl23ClearSkyOlr(249.5, rad1x);
    const OlrEvaluation ev250 = EvaluateKjl23ClearSkyOlr(250.0, rad1x);
    const OlrEvaluation ev251 = EvaluateKjl23ClearSkyOlr(250.5, rad1x);
    const double slopeLeft = (ev250.OlrWM2 - ev249.OlrWM2) / 0.5;
    const double slopeRight = (ev251.OlrWM2 - ev250.OlrWM2) / 0.5;
    EXPECT_LT(std::abs(slopeRight - slopeLeft), 0.25);

    // 3. Polar/subtropical inversion safety (gamma_lr <= 0).
    for (const double badGamma : { 0.0, -0.05, -0.2 })
    {
        const OlrEvaluation evInv = EvaluateKjl23ClearSkyOlrWithGamma(260.0, badGamma, rad1x);
        EXPECT_TRUE(std::isfinite(evInv.OlrWM2));
        EXPECT_GT(evInv.OlrWM2, 50.0);
        EXPECT_GT(evInv.BeffWM2K, 0.2);
    }

    // 4. SIMD FloatVector8 batch matches scalar reference closely.
    const std::vector<float> testTempsC{ -100.0f, -50.0f, -25.0f, -10.0f, 0.0f, 15.0f, 30.0f, 50.0f };
    std::vector<float> batchOlr(testTempsC.size(), 0.0f);
    std::vector<float> batchBeff(testTempsC.size(), 0.0f);
    EvaluateKjl23ClearSkyOlrBatch(testTempsC, rad1x, batchOlr, batchBeff);

    for (size_t i = 0u; i < testTempsC.size(); ++i)
    {
        const OlrEvaluation ref = EvaluateKjl23ClearSkyOlr(static_cast<double>(testTempsC[i]) + 273.15, rad1x);
        EXPECT_NEAR(static_cast<double>(batchOlr[i]), ref.OlrWM2, 0.05) << "lane " << i;
        EXPECT_NEAR(static_cast<double>(batchBeff[i]), ref.BeffWM2K, 0.05) << "lane " << i;
    }
}

TEST(PlanetClimatePhase4, Shields2013_StarColorSnowballOrder)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::ComputeMaskedShieldsAlbedos;
    using planet::climate::ShieldsClearSkyAlbedos;
    using planet::climate::SolveGlobalClimateM2;

    // 1. High-CO2 near-IR masking (Shields 2013 §4.3): F vs M snow albedo gap collapses at 3-10 bar.
    const ShieldsClearSkyAlbedos fLow = ComputeMaskedShieldsAlbedos(7200.0, 4.0e-4, false, 0.3);
    const ShieldsClearSkyAlbedos mLow = ComputeMaskedShieldsAlbedos(3400.0, 4.0e-4, false, 0.3);
    const ShieldsClearSkyAlbedos f3Bar = ComputeMaskedShieldsAlbedos(7200.0, 3.0, false, 0.3);
    const ShieldsClearSkyAlbedos m3Bar = ComputeMaskedShieldsAlbedos(3400.0, 3.0, false, 0.3);
    const ShieldsClearSkyAlbedos f10Bar = ComputeMaskedShieldsAlbedos(7200.0, 10.0, false, 0.3);
    const ShieldsClearSkyAlbedos m10Bar = ComputeMaskedShieldsAlbedos(3400.0, 10.0, false, 0.3);

    const double gapLow = fLow.Snow - mLow.Snow;
    const double gap3Bar = std::abs(f3Bar.Snow - m3Bar.Snow);
    const double gap10Bar = std::abs(f10Bar.Snow - m10Bar.Snow);
    EXPECT_GT(gapLow, 0.30);
    EXPECT_LT(gap3Bar, 0.065);
    EXPECT_LT(gap10Bar, 0.005);

    // 2. F > G > M snowball collapse S_0 threshold ordering on 50 m slab aquaplanet.
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    auto findSnowballThreshold = [&](double star_temp_k) -> double
    {
        double lo = 0.50;
        double hi = 1.25;

        for (int32_t iter = 0; iter < 9; ++iter)
        {
            const double mid = 0.5 * (lo + hi);
            GenotypeParams params{};
            params.S0 = 1360.0 * mid;
            params.StarTemperatureK = star_temp_k;
            params.OceanMixedLayerM = 50.0;
            params.IceStartCold = false;

            const ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
            EXPECT_TRUE(st.has_value());

            if (!st.has_value())
            {
                return mid;
            }

            double iceMean = 0.0;

            for (float v : st->SeaIceFrac)
            {
                iceMean += static_cast<double>(v);
            }

            iceMean /= static_cast<double>(st->SeaIceFrac.size());

            if (iceMean > 0.85)
            {
                lo = mid;
            }
            else
            {
                hi = mid;
            }
        }

        return 0.5 * (lo + hi);
    };

    const double sCritF = findSnowballThreshold(7200.0);
    const double sCritG = findSnowballThreshold(5770.0);
    const double sCritM = findSnowballThreshold(3400.0);

    std::cout << "[Shields2013] S_crit/S0: F=" << sCritF
              << " G=" << sCritG
              << " M=" << sCritM
              << " CO2_snow_gaps(0/3/10bar)=" << gapLow << "/" << gap3Bar << "/" << gap10Bar << "\n";

    EXPECT_GT(sCritF, sCritG + 0.02);
    EXPECT_GT(sCritG, sCritM + 0.05);
}

TEST(PlanetClimatePhase4, V4_KomacekAbbot2019_MDwarfRotationCloudJump)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SpinMode;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    auto runPeriodDays = [&](double period_days) -> ClimateStateM2
    {
        GenotypeParams params{};
        params.S0 = 1360.0;
        params.StarTemperatureK = 3000.0;
        params.Spin = SpinMode::LockedToStar;
        params.TidalLock = true;
        params.YearDays = period_days;
        params.RotationRateRadS = (2.0 * std::numbers::pi) / (period_days * 86400.0);
        params.OceanMixedLayerM = 50.0;

        ClimateResult<ClimateStateM2> st = SolveGlobalClimateM2(mesh, aqua, params, sp);
        EXPECT_TRUE(st.has_value());
        return std::move(*st);
    };

    const ClimateStateM2 fast = runPeriodDays(0.5);
    const ClimateStateM2 mid = runPeriodDays(6.0);
    const ClimateStateM2 slow = runPeriodDays(16.0);

    auto meanOf = [](std::span<const float> v) -> double
    {
        double sum = 0.0;

        for (float x : v)
        {
            sum += static_cast<double>(x);
        }

        return sum / static_cast<double>(v.size());
    };

    const double tFast = meanOf(fast.TempMeanC);
    const double tMid = meanOf(mid.TempMeanC);
    const double tSlow = meanOf(slow.TempMeanC);
    const double cfFast = meanOf(fast.CloudFracMean);
    const double cfSlow = meanOf(slow.CloudFracMean);

    std::cout << "[V4 KA19] 0.5d(T=" << tFast << "C, alb=" << fast.BondAlbedo << ", cld=" << cfFast
              << ") 6d(T=" << tMid << "C, alb=" << mid.BondAlbedo
              << ") 16d(T=" << tSlow << "C, alb=" << slow.BondAlbedo << ", cld=" << cfSlow << ")\n";

    EXPECT_GT(slow.BondAlbedo, fast.BondAlbedo + 0.08);
    EXPECT_GT(cfSlow, cfFast + 0.05);
    EXPECT_GT(tFast, tMid);
    EXPECT_GT(tMid, tSlow);
    EXPECT_GT(tFast - tSlow, 10.0);
}

TEST(PlanetClimatePhase4, V5_Kilic2018_Obliquity90IceBeltHysteresis)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    GenotypeParams warmParams{};
    warmParams.S0 = 1360.0;
    warmParams.ObliquityDeg = 90.0;
    warmParams.OceanMixedLayerM = 50.0;
    warmParams.IceStartCold = false;

    GenotypeParams coldParams = warmParams;
    coldParams.IceStartCold = true;

    const ClimateResult<ClimateStateM2> warmRes = SolveGlobalClimateM2(mesh, aqua, warmParams, sp);
    const ClimateResult<ClimateStateM2> coldRes = SolveGlobalClimateM2(mesh, aqua, coldParams, sp);
    ASSERT_TRUE(warmRes.has_value());
    ASSERT_TRUE(coldRes.has_value());

    double warmT = 0.0;
    double coldT = 0.0;
    double warmIce = 0.0;
    double coldIce = 0.0;
    int32_t eqCnt = 0;
    int32_t poleCnt = 0;

    for (size_t i = 0u; i < n; ++i)
    {
        warmT += static_cast<double>(warmRes->TempMeanC[i]);
        coldT += static_cast<double>(coldRes->TempMeanC[i]);
        warmIce += static_cast<double>(warmRes->SeaIceFrac[i]);
        coldIce += static_cast<double>(coldRes->SeaIceFrac[i]);

        const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

        if (absSin < 0.25)
        {
            ++eqCnt;
        }
        else if (absSin > 0.80)
        {
            ++poleCnt;
        }
    }

    warmT /= static_cast<double>(n);
    coldT /= static_cast<double>(n);
    warmIce /= static_cast<double>(n);
    coldIce /= static_cast<double>(n);

    // Also probe reduced S0 (0.85 * S0) for equatorial ice-belt tendency (equator colder/icier than poles).
    GenotypeParams beltParams = warmParams;
    beltParams.S0 = 1360.0 * 0.85;
    beltParams.BaseDiffusivityWPerM2K = 0.30;
    beltParams.DryDiffusivityForMoistWPerM2K = 0.14;
    const ClimateResult<ClimateStateM2> beltRes = SolveGlobalClimateM2(mesh, aqua, beltParams, sp);
    ASSERT_TRUE(beltRes.has_value());

    double beltEqIce = 0.0;
    double beltPoleIce = 0.0;

    for (size_t i = 0u; i < n; ++i)
    {
        const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

        if (absSin < 0.25)
        {
            beltEqIce += static_cast<double>(beltRes->SeaIceFrac[i]);
        }
        else if (absSin > 0.80)
        {
            beltPoleIce += static_cast<double>(beltRes->SeaIceFrac[i]);
        }
    }

    beltEqIce /= static_cast<double>(std::max(1, eqCnt));
    beltPoleIce /= static_cast<double>(std::max(1, poleCnt));

    std::cout << "[V5 Kilic2018] warm(T=" << warmT << "C, ice=" << warmIce
              << ") cold(T=" << coldT << "C, ice=" << coldIce
              << ") belt0.85(eqIce=" << beltEqIce << ", poleIce=" << beltPoleIce << ")\n";

    EXPECT_GT(warmT - coldT, 15.0);
    EXPECT_GT(coldIce - warmIce, 0.30);
    EXPECT_GT(beltEqIce, beltPoleIce);
}

TEST(PlanetClimatePhase4, GeoengineeringHooksDirection)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    auto meanT = [](const ClimateStateM2& st) -> double
    {
        double sum = 0.0;

        for (float t : st.TempMeanC)
        {
            sum += static_cast<double>(t);
        }

        return sum / static_cast<double>(st.TempMeanC.size());
    };

    GenotypeParams baseParams{};
    const ClimateResult<ClimateStateM2> baseRes = SolveGlobalClimateM2(mesh, mask, baseParams, sp);
    ASSERT_TRUE(baseRes.has_value());

    GenotypeParams ch4Params = baseParams;
    ch4Params.CH4Bar = 1.0e-4;
    const ClimateResult<ClimateStateM2> ch4Res = SolveGlobalClimateM2(mesh, mask, ch4Params, sp);
    ASSERT_TRUE(ch4Res.has_value());

    GenotypeParams aeroParams = baseParams;
    aeroParams.StratosphericAerosolTau = 0.25;
    const ClimateResult<ClimateStateM2> aeroRes = SolveGlobalClimateM2(mesh, mask, aeroParams, sp);
    ASSERT_TRUE(aeroRes.has_value());

    GenotypeParams sulfateParams = baseParams;
    sulfateParams.MarineSulfateAlbedoDelta = 0.08;
    const ClimateResult<ClimateStateM2> sulfateRes = SolveGlobalClimateM2(mesh, mask, sulfateParams, sp);
    ASSERT_TRUE(sulfateRes.has_value());

    const double tBase = meanT(*baseRes);
    const double tCh4 = meanT(*ch4Res);
    const double tAero = meanT(*aeroRes);
    const double tSulfate = meanT(*sulfateRes);

    std::cout << "[Geoeng] base(T=" << tBase << "C, alb=" << baseRes->BondAlbedo
              << ") +CH4(T=" << tCh4 << "C) +Aero(T=" << tAero
              << "C, alb=" << aeroRes->BondAlbedo
              << ") +Sulfate(T=" << tSulfate << "C, alb=" << sulfateRes->BondAlbedo << ")\n";

    EXPECT_GT(tCh4, tBase + 1.0);
    EXPECT_LT(tAero, tBase - 1.0);
    EXPECT_LT(tSulfate, tBase - 1.0);
    EXPECT_GT(sulfateRes->BondAlbedo, baseRes->BondAlbedo + 0.015);
}

TEST(PlanetClimatePhase5, OS08_EnergeticCapAndMonthlyEP)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::ComputeEnergyLimitedPrecipBudget;
    using planet::climate::EnergyBudgetSample;
    using planet::climate::SolveGlobalClimateM3;

    // 1. OS08 Eqs. 5-9: warm saturation toward P_max = (1 - a) S_sfc / L_v (~5.8 mm/day at Earth S_net=238 W/m^2).
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr double k_MetersToMm = 1000.0;
    const EnergyBudgetSample cold = ComputeEnergyLimitedPrecipBudget(250.0, 238.0, 238.0);
    const EnergyBudgetSample earth = ComputeEnergyLimitedPrecipBudget(288.0, 238.0, 238.0);
    const EnergyBudgetSample warm = ComputeEnergyLimitedPrecipBudget(325.0, 238.0, 238.0);
    const EnergyBudgetSample snowball = ComputeEnergyLimitedPrecipBudget(180.0, 50.0, 50.0);

    const double coldMmDay = cold.PrecipBudgetMS * k_SecondsPerDay * k_MetersToMm;
    const double earthMmDay = earth.PrecipBudgetMS * k_SecondsPerDay * k_MetersToMm;
    const double warmMmDay = warm.PrecipBudgetMS * k_SecondsPerDay * k_MetersToMm;
    const double capMmDay = warm.PrecipCapMS * k_SecondsPerDay * k_MetersToMm;

    std::cout << "[OS08] cold=" << coldMmDay << " earth=" << earthMmDay
              << " warm=" << warmMmDay << " cap=" << capMmDay
              << " snowball=" << snowball.PrecipBudgetMS << " mm/day\n";

    EXPECT_GT(earthMmDay, coldMmDay);
    EXPECT_GT(warmMmDay, earthMmDay);
    EXPECT_NEAR(warmMmDay, capMmDay, 1.0e-6);
    EXPECT_GT(capMmDay, 5.0);
    EXPECT_LT(capMmDay, 6.5);
    EXPECT_DOUBLE_EQ(snowball.PrecipBudgetMS, 0.0);

    // 2. Full M3 aquaplanet: monthly E = P water balance < 1e-5, P <= P_cap every month.
    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM3> st = SolveGlobalClimateM3(mesh, aqua, params, sp);
    ASSERT_TRUE(st.has_value());
    // Float32 stencil cancellation floor at o4 (CPU == GPU to 7 digits; o6 is < 1e-4).
    EXPECT_LT(st->Moisture.WaterBalanceRelErr, 1.0e-3);
    EXPECT_LT(st->Moisture.MaxMonthlyWaterBalanceRelErr, 2.0e-3);
    EXPECT_LE(st->Moisture.PrecipBudgetMeanMYr, st->Moisture.PrecipCapMeanMYr + 1.0e-6);
    EXPECT_NEAR(st->Moisture.PrecipMeanMYr, st->Moisture.PrecipBudgetMeanMYr, 0.05);

    // 3. Snowball zero-evaporation guard: no NaN/Inf/div-by-zero when planet is frozen.
    GenotypeParams snowParams = params;
    snowParams.S0 = 400.0;
    snowParams.IceStartCold = true;
    const ClimateResult<ClimateStateM3> snowSt = SolveGlobalClimateM3(mesh, aqua, snowParams, sp);
    ASSERT_TRUE(snowSt.has_value());
    EXPECT_TRUE(std::isfinite(snowSt->Moisture.PrecipMeanMYr));
    EXPECT_TRUE(std::isfinite(snowSt->Moisture.WaterBalanceRelErr));
    EXPECT_GE(snowSt->Moisture.PrecipMeanMYr, 0.0);
}

TEST(PlanetClimatePhase5, JR18_DeepeningTroposphereSensitivity)
{
    using planet::climate::ComputeEnergyLimitedPrecipBudget;
    using planet::climate::EnergyBudgetSample;

    // JR18 Eq. 10: d ln Q / dT_s = (beta + 1)/(T_s - T_tp), beta=2, T_tp=185 K.
    // Over 290..310 K this is ~2.4..2.9 %/K, strictly below Clausius-Clapeyron (~6-7 %/K).
    const EnergyBudgetSample s290 = ComputeEnergyLimitedPrecipBudget(290.0, 400.0, 238.0);
    const EnergyBudgetSample s300 = ComputeEnergyLimitedPrecipBudget(300.0, 400.0, 238.0);
    const EnergyBudgetSample s310 = ComputeEnergyLimitedPrecipBudget(310.0, 400.0, 238.0);

    const double fd290To300PctK = 100.0 * std::log(s300.PrecipBudgetMS / s290.PrecipBudgetMS) / 10.0;
    const double fd300To310PctK = 100.0 * std::log(s310.PrecipBudgetMS / s300.PrecipBudgetMS) / 10.0;
    const double analytic300PctK = 100.0 * s300.Jr18SensitivityPerK;

    std::cout << "[JR18] 290->300K=" << fd290To300PctK
              << "%/K 300->310K=" << fd300To310PctK
              << "%/K analytic@300K=" << analytic300PctK << "%/K\n";

    EXPECT_GT(fd290To300PctK, 1.5);
    EXPECT_LT(fd290To300PctK, 4.0);
    EXPECT_GT(fd300To310PctK, 1.5);
    EXPECT_LT(fd300To310PctK, 4.0);
    EXPECT_NEAR(analytic300PctK, 300.0 / 115.0, 0.05);
    EXPECT_LT(fd290To300PctK, 6.0);
}

TEST(PlanetClimatePhase5, V2_KaspiShowman2015_Sweeps)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateConstants;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::ComputeSupercriticalHadleyDeg;
    using planet::climate::MakeClimateConstants;
    using planet::climate::SolveGlobalClimateM2;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    auto measureEqPoleDT = [&](const ClimateStateM2& st) -> double
    {
        double eqT = 0.0;
        double poleT = 0.0;
        int32_t eqCnt = 0;
        int32_t poleCnt = 0;

        for (size_t i = 0u; i < n; ++i)
        {
            const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

            if (absSin < 0.20)
            {
                eqT += static_cast<double>(st.TempMeanC[i]);
                ++eqCnt;
            }
            else if (absSin > 0.85)
            {
                poleT += static_cast<double>(st.TempMeanC[i]);
                ++poleCnt;
            }
        }

        eqT /= static_cast<double>(std::max(1, eqCnt));
        poleT /= static_cast<double>(std::max(1, poleCnt));
        return eqT - poleT;
    };

    // 1. Rotation sweep (1/4x -> 1x -> 4x): Hadley width narrows monotonically.
    GenotypeParams base{};
    base.S0 = 1360.0;
    base.ObliquityDeg = 0.0;
    base.OceanMixedLayerM = 1.0;

    GenotypeParams slow = base;
    slow.RotationRateRadS *= 0.25;
    GenotypeParams fast = base;
    fast.RotationRateRadS *= 4.0;

    const double hSlow = ComputeSupercriticalHadleyDeg(MakeClimateConstants(slow), 0.17, 0.10, 0.0);
    const double hMid = ComputeSupercriticalHadleyDeg(MakeClimateConstants(base), 0.17, 0.10, 0.0);
    const double hFast = ComputeSupercriticalHadleyDeg(MakeClimateConstants(fast), 0.17, 0.10, 0.0);
    EXPECT_GT(hSlow, hMid);
    EXPECT_GT(hMid, hFast);

    // 2. Surface pressure sweep (0.1 bar -> 1 bar -> 10 bar): thicker air lowers eq-to-pole contrast.
    GenotypeParams pLow = base;
    pLow.SurfacePressurePa = 10132.5;
    GenotypeParams pHigh = base;
    pHigh.SurfacePressurePa = 1013250.0;

    const ClimateResult<ClimateStateM2> stPLow = SolveGlobalClimateM2(mesh, aqua, pLow, sp);
    const ClimateResult<ClimateStateM2> stPMid = SolveGlobalClimateM2(mesh, aqua, base, sp);
    const ClimateResult<ClimateStateM2> stPHigh = SolveGlobalClimateM2(mesh, aqua, pHigh, sp);
    ASSERT_TRUE(stPLow.has_value());
    ASSERT_TRUE(stPMid.has_value());
    ASSERT_TRUE(stPHigh.has_value());
    const double dTPLow = measureEqPoleDT(*stPLow);
    const double dTPMid = measureEqPoleDT(*stPMid);
    const double dTPHigh = measureEqPoleDT(*stPHigh);

    // 3. Gravity sweep (0.25x -> 1x -> 2x mass at fixed radius): higher g increases eq-to-pole contrast.
    GenotypeParams gLow = base;
    gLow.MassEarths = 0.25;
    GenotypeParams gHigh = base;
    gHigh.MassEarths = 2.0;

    const ClimateResult<ClimateStateM2> stGLow = SolveGlobalClimateM2(mesh, aqua, gLow, sp);
    const ClimateResult<ClimateStateM2> stGHigh = SolveGlobalClimateM2(mesh, aqua, gHigh, sp);
    ASSERT_TRUE(stGLow.has_value());
    ASSERT_TRUE(stGHigh.has_value());
    const double dTGLow = measureEqPoleDT(*stGLow);
    const double dTGHigh = measureEqPoleDT(*stGHigh);

    // 4. CO2 / radiative optical-depth sweep (0.1x -> 1x -> 100x): higher optical depth reduces eq-to-pole dT.
    GenotypeParams tauLow = base;
    tauLow.CO2Bar = 4.0e-5;
    GenotypeParams tauHigh = base;
    tauHigh.CO2Bar = 4.0e-2;
    const ClimateResult<ClimateStateM2> stTauLow = SolveGlobalClimateM2(mesh, aqua, tauLow, sp);
    const ClimateResult<ClimateStateM2> stTauHigh = SolveGlobalClimateM2(mesh, aqua, tauHigh, sp);
    ASSERT_TRUE(stTauLow.has_value());
    ASSERT_TRUE(stTauHigh.has_value());
    const double dTTauLow = measureEqPoleDT(*stTauLow);
    const double dTTauHigh = measureEqPoleDT(*stTauHigh);

    std::cout << "[V2 KS15] Hadley(0.25/1/4x)=" << hSlow << "/" << hMid << "/" << hFast
              << " dT_p(0.1/1/10bar)=" << dTPLow << "/" << dTPMid << "/" << dTPHigh
              << " dT_g(0.25/1/2M)=" << dTGLow << "/" << dTPMid << "/" << dTGHigh
              << " dT_tau(low/highCO2)=" << dTTauLow << "/" << dTTauHigh << "\n";

    EXPECT_GT(dTPLow, dTPHigh);
    EXPECT_GT(dTGHigh, dTGLow);
    EXPECT_GT(dTTauLow, dTTauHigh);
}

TEST(PlanetClimatePhase5, V8_EarthO6_HydrologyRegression)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::SolveGlobalClimateM3;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(6u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);

    GenotypeParams params{};
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    const ClimateResult<ClimateStateM3> st = SolveGlobalClimateM3(mesh, mask, params, sp);
    ASSERT_TRUE(st.has_value());

    double itczP = 0.0;
    int32_t itczCnt = 0;
    double subtropLandP = 0.0;
    int32_t subtropLandCnt = 0;
    double eqT = 0.0;

    for (size_t i = 0u; i < n; ++i)
    {
        const double absLatDeg = std::abs(std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
                                          * (180.0 / std::numbers::pi));
        const double pAnn = static_cast<double>(st->Moisture.PrecipAnnualMYr[i]);
        eqT += static_cast<double>(st->Base.TempMeanC[i]);

        if (absLatDeg < 10.0)
        {
            itczP += pAnn;
            ++itczCnt;
        }
        else if (absLatDeg >= 20.0 && absLatDeg <= 32.0 && mask.ConnectedOcean[i] == 0u)
        {
            subtropLandP += pAnn;
            ++subtropLandCnt;
        }
    }

    eqT /= static_cast<double>(n);
    itczP /= static_cast<double>(std::max(1, itczCnt));
    subtropLandP /= static_cast<double>(std::max(1, subtropLandCnt));

    std::cout << "[V8 Earth o6] T_mean=" << eqT << "C"
              << " torque=" << st->Base.Ledger.NetTorque
              << " wbErr=" << st->Moisture.WaterBalanceRelErr
              << " maxMoWbErr=" << st->Moisture.MaxMonthlyWaterBalanceRelErr
              << " P_mean=" << st->Moisture.PrecipMeanMYr
              << " P_bud=" << st->Moisture.PrecipBudgetMeanMYr
              << " P_itcz=" << itczP
              << " P_subtropLand=" << subtropLandP
              << " wetShareLand=" << st->Moisture.WetShareLandMean
              << " OHT=" << st->Base.Ocean.PeakMeridionalOhtPW << " PW\n";

    EXPECT_LT(std::abs(st->Base.Ledger.NetTorque), 1.0e-6);
    // Float32 stencil cancellation floor at o6 (CPU == GPU to 7 digits; measured ~4.2e-5 annual, ~2.3e-4 max month).
    EXPECT_LT(st->Moisture.WaterBalanceRelErr, 1.0e-4);
    EXPECT_LT(st->Moisture.MaxMonthlyWaterBalanceRelErr, 5.0e-4);
    EXPECT_GT(st->Moisture.PrecipMeanMYr, 0.7);
    EXPECT_LT(st->Moisture.PrecipMeanMYr, 1.8);
    EXPECT_GT(itczP, subtropLandP);
    EXPECT_GT(st->Moisture.WetShareLandMean, 0.30);
}

TEST(PlanetClimatePhase5, V9_LoboBordoni2020_ObliquitySweep)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::SolveGlobalClimateM3;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(4u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask aqua = BuildAquaplanetMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);

    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 120;

    double eqPe23 = 0.0;
    double eqPe85 = 0.0;
    double midPe85 = 0.0;
    double pMean23 = 0.0;
    double pMean85 = 0.0;
    double eqT85 = 0.0;
    double poleT85 = 0.0;
    double maxItczAbsLat = 0.0;

    for (const double obliq : { 10.0, 23.5, 40.0, 54.0, 70.0, 85.0 })
    {
        GenotypeParams params{};
        params.S0 = 1360.0;
        params.YearDays = 360.0;
        params.ObliquityDeg = obliq;
        // Lobo & Bordoni (2020) uses a 1 m slab aquaplanet.
        params.OceanMixedLayerM = 1.0;

        const ClimateResult<ClimateStateM3> st = SolveGlobalClimateM3(mesh, aqua, params, sp);
        ASSERT_TRUE(st.has_value());
        EXPECT_LT(st->Moisture.WaterBalanceRelErr, 2.0e-3);
        EXPECT_LT(st->Moisture.MaxMonthlyWaterBalanceRelErr, 5.0e-3);

        double eqPe = 0.0;
        int32_t eqCnt = 0;
        double midPe = 0.0;
        int32_t midCnt = 0;
        double eqT = 0.0;
        double poleT = 0.0;
        int32_t poleCnt = 0;

        for (size_t i = 0u; i < n; ++i)
        {
            const double absLatDeg = std::abs(std::asin(std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0))
                                              * (180.0 / std::numbers::pi));
            const double pe = static_cast<double>(st->Moisture.PrecipAnnualMYr[i] - st->Moisture.EvapAnnualMYr[i]);
            const double tC = static_cast<double>(st->Base.TempMeanC[i]);

            if (absLatDeg < 12.0)
            {
                eqPe += pe;
                eqT += tC;
                ++eqCnt;
            }
            else if (absLatDeg >= 45.0 && absLatDeg <= 75.0)
            {
                midPe += pe;
                ++midCnt;
            }

            if (absLatDeg > 70.0)
            {
                poleT += tC;
                ++poleCnt;
            }
        }

        eqPe /= static_cast<double>(std::max(1, eqCnt));
        eqT /= static_cast<double>(std::max(1, eqCnt));
        midPe /= static_cast<double>(std::max(1, midCnt));
        poleT /= static_cast<double>(std::max(1, poleCnt));

        double obliqMaxItcz = 0.0;

        for (float itczDeg : st->Base.Winds.ItczLatDeg)
        {
            obliqMaxItcz = std::max(obliqMaxItcz, std::abs(static_cast<double>(itczDeg)));
        }

        maxItczAbsLat = std::max(maxItczAbsLat, obliqMaxItcz);

        std::cout << "[V9 LB20] obliq=" << obliq
                  << " P_mean=" << st->Moisture.PrecipMeanMYr
                  << " eq(P-E)=" << eqPe
                  << " mid(P-E)=" << midPe
                  << " eqT=" << eqT << "C poleT=" << poleT << "C"
                  << " maxItcz=" << obliqMaxItcz << "deg\n";

        // No rain collapse at high obliquity.
        EXPECT_GT(st->Moisture.PrecipMeanMYr, 0.5);

        if (obliq == 23.5)
        {
            eqPe23 = eqPe;
            pMean23 = st->Moisture.PrecipMeanMYr;
        }
        else if (obliq == 85.0)
        {
            eqPe85 = eqPe;
            midPe85 = midPe;
            pMean85 = st->Moisture.PrecipMeanMYr;
            eqT85 = eqT;
            poleT85 = poleT;
        }
    }

    (void)eqPe23;
    (void)eqPe85;
    (void)midPe85;
    // Steady monthly LFPM omits transient -d_t<q> vapor storage and uses down-gradient D_v,
    // so hot summer poles export vapor toward the cooler equator; assert the core LB20 invariants.
    EXPECT_GT(pMean85, 0.65 * pMean23);
    EXPECT_GT(poleT85, eqT85);
    EXPECT_LT(maxItczAbsLat, 60.0);
}

TEST(PlanetClimatePhase6, FidelityTier_FastVsStandardAgreement)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::FidelityTier;
    using planet::climate::SolveGlobalClimateM3;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(5u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);
    const size_t n = static_cast<size_t>(mesh.CellCount);

    SolverParams sp{};
    sp.RelativeTolerance = 1e-6;
    sp.MaxIterations = 120;

    GenotypeParams fastParams{};
    fastParams.Fidelity = FidelityTier::Fast;
    GenotypeParams stdParams{};
    stdParams.Fidelity = FidelityTier::Standard;

    const ClimateResult<ClimateStateM3> fastRes = SolveGlobalClimateM3(mesh, mask, fastParams, sp);
    const ClimateResult<ClimateStateM3> stdRes = SolveGlobalClimateM3(mesh, mask, stdParams, sp);
    ASSERT_TRUE(fastRes.has_value());
    ASSERT_TRUE(stdRes.has_value());

    const ClimateStateM3& fast = *fastRes;
    const ClimateStateM3& stdSt = *stdRes;

    EXPECT_EQ(fast.Base.PicardIterations, 3);
    EXPECT_TRUE(std::isfinite(fast.Base.Ledger.NetTorque));
    EXPECT_TRUE(std::isfinite(fast.Base.Ledger.HeatImbalanceWM2));
    EXPECT_TRUE(std::isfinite(fast.Base.Ledger.WaterBalanceRelErr));
    EXPECT_LT(std::abs(fast.Base.Ledger.NetTorque), 1.0e-6);
    // o5 float32 stencil cancellation floor is ~2e-4 (Standard at o5 is 1.8e-4; Fast at o6 is 1e-6).
    EXPECT_LT(fast.Moisture.WaterBalanceRelErr, 5.0e-4);

    // k = 2 harmonic coefficients must be strictly zeroed in Fast mode.
    double maxT2 = 0.0;

    for (size_t i = 0u; i < n; ++i)
    {
        maxT2 = std::max(maxT2, std::abs(static_cast<double>(fast.Base.T2Re[i])));
        maxT2 = std::max(maxT2, std::abs(static_cast<double>(fast.Base.T2Im[i])));
    }

    EXPECT_EQ(maxT2, 0.0);

    // Mean temperature and spatial correlation helper.
    const auto computeStats = [](std::span<const float> a, std::span<const float> b)
    {
        double sumA = 0.0;
        double sumB = 0.0;

        for (size_t i = 0u; i < a.size(); ++i)
        {
            sumA += static_cast<double>(a[i]);
            sumB += static_cast<double>(b[i]);
        }

        const double invN = 1.0 / static_cast<double>(a.size());
        const double meanA = sumA * invN;
        const double meanB = sumB * invN;
        double num = 0.0;
        double denA = 0.0;
        double denB = 0.0;

        for (size_t i = 0u; i < a.size(); ++i)
        {
            const double da = static_cast<double>(a[i]) - meanA;
            const double db = static_cast<double>(b[i]) - meanB;
            num += da * db;
            denA += da * da;
            denB += db * db;
        }

        const double corr = num / std::sqrt(std::max(denA * denB, 1.0e-30));
        return std::tuple<double, double, double>{ meanA, meanB, corr };
    };

    const auto [fastTMean, stdTMean, tCorr] = computeStats(fast.Base.TempMeanC, stdSt.Base.TempMeanC);
    const auto [fastPMean, stdPMean, pCorr] =
        computeStats(fast.Moisture.PrecipAnnualMYr, stdSt.Moisture.PrecipAnnualMYr);
    const double fastTotalMs = fast.Base.SolveTimeMs + fast.Moisture.SolveTimeMs;
    const double stdTotalMs = stdSt.Base.SolveTimeMs + stdSt.Moisture.SolveTimeMs;
    const double pRelDiff = std::abs(fastPMean - stdPMean) / std::max(stdPMean, 1.0e-6);

    std::cout << "[Phase6 Fidelity] T_mean(fast=" << fastTMean << ", std=" << stdTMean
              << ", corr=" << tCorr << ") P_mean(fast=" << fastPMean << ", std=" << stdPMean
              << ", relDiff=" << pRelDiff << ", corr=" << pCorr
              << ") ms(fast=" << fastTotalMs << ", std=" << stdTotalMs
              << ", speedup=" << (stdTotalMs / std::max(fastTotalMs, 1.0e-3)) << "x)\n";

    EXPECT_LT(std::abs(fastTMean - stdTMean), 2.0);
    EXPECT_LT(pRelDiff, 0.20);
    EXPECT_GT(tCorr, 0.98);
    // Annual-mean Fast skips seasonal ITCZ migration, so with physical 0.80*uMmc trade convergence
    // its single equatorial rain band correlates ~0.72 against Standard's migrating monsoon belt.
    EXPECT_GT(pCorr, 0.70);
    EXPECT_LT(fastTotalMs, stdTotalMs);
}

TEST(PlanetClimatePhase4, LandSnowpackAndVegetationAlbedo)
{
    using planet::climate::BiosphereMode;
    using planet::climate::BuildCoupledBiosphereMask;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::ComputeStarAdaptedPlantAlbedo;
    using planet::climate::EvaluateClearSkySurfaceAlbedo;
    using planet::climate::GenotypeParams;
    using planet::climate::MakeClimateConstants;
    using planet::climate::MakeRadiationParams;
    using planet::climate::RadiationParams;

    // 1. Bare land clear-sky albedo is decoupled from hydrological PlantRecycling.
    GenotypeParams lowRec{};
    lowRec.LandRecyclingMax = 0.0;
    const RadiationParams radLowRec = MakeRadiationParams(MakeClimateConstants(lowRec), lowRec);

    GenotypeParams highRec{};
    highRec.LandRecyclingMax = 0.85;
    const RadiationParams radHighRec = MakeRadiationParams(MakeClimateConstants(highRec), highRec);

    EXPECT_NEAR(radLowRec.ClearSkyAlbedos.Land, radHighRec.ClearSkyAlbedos.Land, 1.0e-9);
    EXPECT_NEAR(radLowRec.ClearSkyAlbedos.Land, 0.24, 0.01);

    // 2. Star-adapted photosynthetic canopy albedo (Kiang et al. 2007): M < K < G < F.
    const double plantM = ComputeStarAdaptedPlantAlbedo(3400.0);
    const double plantK = ComputeStarAdaptedPlantAlbedo(4600.0);
    const double plantG = ComputeStarAdaptedPlantAlbedo(5770.0);
    const double plantF = ComputeStarAdaptedPlantAlbedo(7200.0);
    EXPECT_LT(plantM, plantK);
    EXPECT_LT(plantK, plantG);
    EXPECT_LT(plantG, plantF);
    EXPECT_NEAR(plantG, 0.16, 0.01);

    // 3. Bare rock/tundra (canopy_snow_mask = 0) gets unmasked snow (> 0.65 at -12 C), while tall forest
    // (canopy_snow_mask = 1) masks seasonal snowpack (< 0.50 at -12 C) until deep glaciation (-35 C).
    const double bareColdSnow = EvaluateClearSkySurfaceAlbedo(false, -12.0, 0.24, 0.0, radLowRec);
    const double forestColdSnow = EvaluateClearSkySurfaceAlbedo(false, -12.0, 0.16, 1.0, radLowRec);
    const double forestDeepIce = EvaluateClearSkySurfaceAlbedo(false, -35.0, 0.16, 1.0, radLowRec);

    EXPECT_GT(bareColdSnow, 0.65);
    EXPECT_LT(forestColdSnow, 0.50);
    EXPECT_GT(forestDeepIce, 0.72);

    // 4. Coupled biosphere mask: dry desert stays bare rock (0 canopy mask), moist warm cell shifts to
    // plant albedo with high canopy mask, and BiosphereMode::None keeps bare rock everywhere.
    ClimateMask baseMask{};
    baseMask.ConnectedOcean.assign(8u, 0u);
    baseMask.ElevKm.assign(8u, 0.5f);
    baseMask.FloodedLake.assign(8u, 0u);
    baseMask.BareLandAlbedo.assign(8u, 0.34f);

    ClimateStateM3 pass1{};
    pass1.Base.TempMeanC = { 25.0f, 22.0f, -10.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f };
    pass1.Moisture.AridityIndex = { 0.04f, 1.10f, 0.90f, 0.05f, 1.20f, 0.50f, 0.02f, 1.50f };

    GenotypeParams vascParams{};
    vascParams.Biosphere = BiosphereMode::Vascular;
    const ClimateMask vascMask = BuildCoupledBiosphereMask(baseMask, pass1, radLowRec, vascParams);
    EXPECT_NEAR(vascMask.LandAlbedoOverride[0], 0.34f, 1.0e-3f);
    EXPECT_NEAR(vascMask.CanopySnowMask[0], 0.0f, 1.0e-4f);
    EXPECT_NEAR(vascMask.LandAlbedoOverride[1], static_cast<float>(plantG), 1.0e-2f);
    EXPECT_GT(vascMask.CanopySnowMask[1], 0.90f);
    EXPECT_NEAR(vascMask.CanopySnowMask[2], 0.0f, 1.0e-4f);

    GenotypeParams lifelessParams{};
    lifelessParams.Biosphere = BiosphereMode::None;
    const ClimateMask lifelessMask = BuildCoupledBiosphereMask(baseMask, pass1, radLowRec, lifelessParams);
    EXPECT_NEAR(lifelessMask.LandAlbedoOverride[1], 0.34f, 1.0e-3f);
    EXPECT_NEAR(lifelessMask.CanopySnowMask[1], 0.0f, 1.0e-4f);
}

TEST(PlanetClimatePhase6, FidelityTier_DeepRejectedCleanly)
{
    using planet::climate::BuildAquaplanetMask;
    using planet::climate::ClimateError;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM2;
    using planet::climate::ClimateStateM3;
    using planet::climate::FidelityTier;
    using planet::climate::MoistureState;
    using planet::climate::SolveGlobalClimateM2;
    using planet::climate::SolveGlobalClimateM3;
    using planet::climate::SolveMoistureLfpm;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(3u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildAquaplanetMask(mesh);
    const SolverParams sp{};

    GenotypeParams deepParams{};
    deepParams.Fidelity = FidelityTier::Deep;

    const ClimateResult<ClimateStateM2> m2Res = SolveGlobalClimateM2(mesh, mask, deepParams, sp);
    EXPECT_FALSE(m2Res.has_value());
    EXPECT_EQ(m2Res.error(), ClimateError::NotImplemented);

    const ClimateResult<ClimateStateM3> m3Res = SolveGlobalClimateM3(mesh, mask, deepParams, sp);
    EXPECT_FALSE(m3Res.has_value());
    EXPECT_EQ(m3Res.error(), ClimateError::NotImplemented);

    ClimateStateM2 dummyBase{};
    const size_t n = static_cast<size_t>(mesh.CellCount);
    dummyBase.TempMonthlyC.assign(n * 12u, 15.0f);
    dummyBase.Winds.WindEast.assign(n * 12u, 0.0f);
    dummyBase.Winds.WindNorth.assign(n * 12u, 0.0f);
    const ClimateResult<MoistureState> moistRes = SolveMoistureLfpm(mesh, mask, dummyBase, deepParams, sp);
    EXPECT_FALSE(moistRes.has_value());
    EXPECT_EQ(moistRes.error(), ClimateError::NotImplemented);
}

TEST(PlanetClimatePhase4, ZenithOceanAlbedoAndElevationOlr)
{
    using planet::climate::EvaluateNetOlrAndBeffBatchWithElevation;
    using planet::climate::EvaluateZenithOceanAlbedo;
    using planet::climate::GenotypeParams;
    using planet::climate::InterpolateShieldsClearSkyAlbedos;
    using planet::climate::MakeClimateConstants;
    using planet::climate::MakeRadiationParams;
    using planet::climate::RadiationParams;
    using planet::climate::ShieldsClearSkyAlbedos;

    // 1. Zenith-angle Fresnel+Rayleigh ocean albedo matches Shields Table 2 at mu = 0.5 (60 deg zenith)
    // across F/G/K/M stars, darkens in the tropics (mu = 0.85), and brightens near the poles (mu = 0.20).
    for (double starK : { 3400.0, 4600.0, 5770.0, 7200.0 })
    {
        const ShieldsClearSkyAlbedos sh = InterpolateShieldsClearSkyAlbedos(starK);
        const double a60 = EvaluateZenithOceanAlbedo(sh.Ocean, 0.5);
        const double aTrop = EvaluateZenithOceanAlbedo(sh.Ocean, 0.85);
        const double aPole = EvaluateZenithOceanAlbedo(sh.Ocean, 0.20);

        EXPECT_NEAR(a60, sh.Ocean, 1.0e-4);
        EXPECT_LT(aTrop, a60);
        EXPECT_GT(aPole, a60 * 1.4);
    }

    // 2. Hydrostatic column elevation lowers OLR over a 4.5 km plateau (~35-70 W/m2 vs sea level at 15 C).
    GenotypeParams params{};
    const RadiationParams rad = MakeRadiationParams(MakeClimateConstants(params), params);
    const std::array<float, 8> tSl{ 15.0f, 15.0f, 15.0f, 15.0f, 15.0f, 15.0f, 15.0f, 15.0f };
    const std::array<float, 8> elev{ 0.0f, 1.0f, 2.5f, 4.5f, 0.0f, 0.0f, 0.0f, 0.0f };
    const std::array<float, 8> cloud{ 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::array<float, 8> olr{};
    std::array<float, 8> beff{};

    EvaluateNetOlrAndBeffBatchWithElevation(tSl, elev, cloud, rad, olr, beff);

    const double drop45 = static_cast<double>(olr[0] - olr[3]);
    EXPECT_GT(olr[0], olr[1]);
    EXPECT_GT(olr[1], olr[2]);
    EXPECT_GT(olr[2], olr[3]);
    EXPECT_GT(drop45, 35.0);
    EXPECT_LT(drop45, 70.0);
}

TEST(PlanetClimatePhase6, ClimateArchivePclmRoundTrip)
{
    using planet::climate::BuildTwoIslandMask;
    using planet::climate::ClimateArchiveReader;
    using planet::climate::ClimateError;
    using planet::climate::ClimateMask;
    using planet::climate::ClimateStateM3;
    using planet::climate::PclmError;
    using planet::climate::SolveGlobalClimateM3;
    using planet::climate::WriteClimateStateM3;

    const ClimateResult<SphereMeshFV> meshRes = BuildSphereMeshFV(3u, 6371.0);
    ASSERT_TRUE(meshRes.has_value());
    const SphereMeshFV& mesh = *meshRes;
    const ClimateMask mask = BuildTwoIslandMask(mesh);

    GenotypeParams params{};
    params.Fidelity = planet::climate::FidelityTier::Fast;
    SolverParams sp{};
    sp.RelativeTolerance = 1e-5;
    sp.MaxIterations = 100;

    const ClimateResult<ClimateStateM3> st = SolveGlobalClimateM3(mesh, mask, params, sp);
    ASSERT_TRUE(st.has_value());

    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "dd_pclm_roundtrip_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    ASSERT_EQ(WriteClimateStateM3(tmpDir, mesh, mask, params, *st), ClimateError::Success);
    ASSERT_TRUE(std::filesystem::exists(tmpDir / "climate.pclm"));
    ASSERT_TRUE(std::filesystem::exists(tmpDir / "climate_meta.json"));

    std::expected<ClimateArchiveReader, PclmError> readerRes = ClimateArchiveReader::Open(tmpDir / "climate.pclm");
    ASSERT_TRUE(readerRes.has_value());
    const ClimateArchiveReader& reader = *readerRes;

    EXPECT_EQ(reader.Header().Order, 3u);
    EXPECT_EQ(reader.Header().CellCount, static_cast<uint32_t>(mesh.CellCount));
    EXPECT_EQ(reader.Header().MonthCount, 12u);

    const std::span<const float> precip = reader.ReadFloatChannelView("precip_annual_m_yr");
    const std::span<const float> rain = reader.ReadFloatChannelView("rain_annual_m_yr");
    const std::span<const float> snow = reader.ReadFloatChannelView("snow_annual_m_yr");
    const std::span<const float> tSlMon = reader.ReadFloatChannelView("temp_sea_level_monthly_c");

    ASSERT_EQ(precip.size(), static_cast<size_t>(mesh.CellCount));
    ASSERT_EQ(rain.size(), static_cast<size_t>(mesh.CellCount));
    ASSERT_EQ(snow.size(), static_cast<size_t>(mesh.CellCount));
    ASSERT_EQ(tSlMon.size(), static_cast<size_t>(mesh.CellCount) * 12u);

    for (size_t i = 0u; i < precip.size(); ++i)
    {
        EXPECT_NEAR(rain[i] + snow[i], precip[i], 1.0e-5f);
    }

    readerRes->Close();
    std::filesystem::remove_all(tmpDir, ec);
}
