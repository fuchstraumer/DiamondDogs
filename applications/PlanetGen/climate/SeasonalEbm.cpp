#include "SeasonalEbm.hpp"
#include "AnalyticRadiation.hpp"
#include "AtmosphereWinds.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "Insolation.hpp"
#include "OceanCirculation.hpp"
#include "ClimateConstants.hpp"
#include "SphereSolver.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr double k_RhoWater = 1025.0;
    constexpr double k_CpWater = 3990.0;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_AlphaAdv = 0.2;
    constexpr double k_AlbedoIceSun = 0.58;
    constexpr double k_SunTemperatureK = 5770.0;
    // rough reflectances of snow below and above 1 um, which only set how fast ice darkens toward red stars
    constexpr double k_IceVisibleReflectance = 0.85;
    constexpr double k_IceInfraredReflectance = 0.25;
    constexpr double k_AlbedoRelax = 0.5;
    constexpr double k_IceDeltaTol = 0.005;
    constexpr double k_TempDeltaTolK = 0.15;
    constexpr double k_InitialTempC = 15.0;
    constexpr int32_t k_MaxPicardIters = 8;
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_LapStencil = 8;
    constexpr int32_t k_EdgeCount = 4;
    constexpr int32_t k_FloatLanes = 8;

    struct EbmContext
    {
        const SphereMeshFV& Mesh;
        const ClimateMask& Mask;
        const OceanState& Ocean;
        const HeatWind& Winds;
        std::span<const float> SeaIceFrac;
        std::span<const float> CellDiffusivityD;
        double AtmosphericHeatCap;
        double RhoCpOcean;
        double InvArea;
        bool HasOcean;
        bool HasWinds;
    };

    struct DiffusivityLimits
    {
        double Scale;
        double Cap;
    };

    struct MonthPhase
    {
        float Cos1;
        float Sin1;
        float Cos2;
        float Sin2;
    };

    double VisibleShare(double star_temperature_k) noexcept;
    double IceReflectance(double star_temperature_k) noexcept;
    double MeanOf(std::span<const float> values) noexcept;
    DiffusivityLimits ComputeDiffusivityLimits(const GenotypeParams& params) noexcept;
    double EffectiveDiffusivity(const GenotypeParams& params,
                                const ClimateConstants& pc,
                                const DiffusivityLimits& limits,
                                double t0_c) noexcept;
    void UpdateCellDiffusivity(const GenotypeParams& params,
                               const ClimateConstants& pc,
                               std::span<const float> t0_c,
                               std::vector<float>& out_cell_d,
                               double& out_mean_d);
    math::VectorMask8 ByteLanes(std::span<const uint8_t> bytes, size_t first) noexcept;
    double SumLanes(math::FloatVector8 value) noexcept;
    MonthPhase BuildMonthPhase(int32_t month) noexcept;
    std::vector<float> BuildInitialAlbedo(const ClimateMask& mask,
                                          const RadiationParams& rad,
                                          bool ice_start_cold,
                                          std::vector<float>& out_cloud_frac_mean);
    void BuildHeatCapacity(const SphereMeshFV& mesh,
                           const ClimateMask& mask,
                           std::span<const float> sea_ice_frac,
                           const GenotypeParams& params,
                           std::vector<float>& out_c);
    double AddDiffusionRow(const EbmContext& ctx, size_t cell, ScalarLinearSystem& io_k0) noexcept;
    double EdgeAdvectionFluxWPerK(const EbmContext& ctx, size_t cell, size_t edge) noexcept;
    double AddAdvectionRow(const EbmContext& ctx, size_t cell, ScalarLinearSystem& io_k0) noexcept;
    void BuildHarmonicBlock(const ScalarLinearSystem& k0,
                            std::span<const float> heat_cap,
                            double omega_orb_rad_s,
                            double harmonic,
                            Block2LinearSystem& out_block);
    void BuildEbmOperators(const SphereMeshFV& mesh,
                           const ClimateMask& mask,
                           const OceanState& ocean,
                           const HeatWind& heat_wind,
                           std::span<const float> sea_ice_frac,
                           std::span<const float> heat_cap,
                           std::span<const float> cell_diffusivity_d,
                           std::span<const float> cell_beff_w_m2_k,
                           const ClimateConstants& pc,
                           ScalarLinearSystem& out_k0,
                           Block2LinearSystem& out_k1,
                           Block2LinearSystem& out_k2);
    void BuildScalarRhs(std::span<const float> forcing,
                        std::span<const float> ocean_heat_flux_w_m2,
                        double greenhouse_a,
                        std::vector<float>& out_rhs);
    void BuildLinearizedOlrRhs(std::span<const float> forcing,
                               std::span<const float> ocean_heat_flux_w_m2,
                               std::span<const float> olr_net_w_m2,
                               std::span<const float> cell_beff_w_m2_k,
                               std::span<const float> t0_c,
                               std::vector<float>& out_rhs);
    double MaxAbsDiff(std::span<const float> a, std::span<const float> b) noexcept;
    ClimateError SolveHarmonicPair(const Block2LinearSystem& sys,
                                   std::span<const float> f_re,
                                   std::span<const float> f_im,
                                   const SolverParams& solver_params,
                                   Block2SolverWorkspace& workspace,
                                   std::vector<double>& io_x_re,
                                   std::vector<double>& io_x_im,
                                   std::vector<float>& out_re,
                                   std::vector<float>& out_im);
    void ReconstructMonthlyTemp(int32_t cell_count,
                                std::span<const float> t0,
                                std::span<const float> t1_re,
                                std::span<const float> t1_im,
                                std::span<const float> t2_re,
                                std::span<const float> t2_im,
                                std::vector<float>& out_monthly);
    void SubtractLapseRate(std::span<const float> sea_level_c,
                           std::span<const float> elev_km,
                           double lapse_rate_k_per_km,
                           std::span<float> out_surface_c) noexcept;
    void SummarizeTemperatures(const ClimateMask& mask,
                               double lapse_rate_k_per_km,
                               ClimateStateM2& state);
}

double ComputeEffectiveDiffusivityD(const GenotypeParams& params, double t0_mean_c) noexcept
{
    const ClimateConstants pc = MakeClimateConstants(params);
    return EffectiveDiffusivity(params, pc, ComputeDiffusivityLimits(params), t0_mean_c);
}

double ComputeIceAlbedo(double star_temperature_k) noexcept
{
    return k_AlbedoIceSun * (IceReflectance(star_temperature_k) / IceReflectance(k_SunTemperatureK));
}

ClimateError SolveSeasonalEbmHarmonic(const SphereMeshFV& mesh,
                                      const GenotypeParams& params,
                                      const SolverParams& solver_params,
                                      double diffusivity_d,
                                      std::span<const float> heat_cap_j_m2_k,
                                      std::span<const float> f0,
                                      std::span<const float> f1_re,
                                      std::span<const float> f1_im,
                                      std::span<const float> f2_re,
                                      std::span<const float> f2_im,
                                      std::vector<float>& out_t0_c,
                                      std::vector<float>& out_t1_re,
                                      std::vector<float>& out_t1_im,
                                      std::vector<float>& out_t2_re,
                                      std::vector<float>& out_t2_im)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (mesh.CellCount <= 0 || heat_cap_j_m2_k.size() != n || f0.size() != n)
    {
        return ClimateError::InvalidDimensions;
    }

    const ClimateMask emptyMask
    {
        std::vector<float>(n, 0.0f),
        std::vector<uint8_t>(n, 0u),
        std::vector<uint8_t>(n, 0u),
    };
    const OceanState emptyOcean{};
    const HeatWind emptyWinds{};
    const std::vector<float> zeroIce(n, 0.0f);
    const std::vector<float> cellD(n, static_cast<float>(diffusivity_d));
    const std::vector<float> cellBeff(n, static_cast<float>(params.OlrB));

    const ClimateConstants pc = MakeClimateConstants(params);
    ScalarLinearSystem sys0{};
    Block2LinearSystem sys1{};
    Block2LinearSystem sys2{};
    BuildEbmOperators(mesh,
                      emptyMask,
                      emptyOcean,
                      emptyWinds,
                      zeroIce,
                      heat_cap_j_m2_k,
                      cellD,
                      cellBeff,
                      pc,
                      sys0,
                      sys1,
                      sys2);

    std::vector<float> rhs0;
    const std::vector<float> zeroOceanFlux(n, 0.0f);
    BuildScalarRhs(f0, zeroOceanFlux, params.GreenhouseA, rhs0);

    SolverParams sp0 = solver_params;
    sp0.UseWCycle = true;
    sp0.Label = "ebm_t0";

    std::vector<double> x0(n, 0.0);
    const SolveStats st0 = SolveScalar(sys0, rhs0, x0, sp0);

    if (st0.Status != ClimateError::Success)
    {
        return st0.Status;
    }

    out_t0_c.resize(n);
    NarrowToFloat(x0, out_t0_c);
    out_t1_re.assign(n, 0.0f);
    out_t1_im.assign(n, 0.0f);
    out_t2_re.assign(n, 0.0f);
    out_t2_im.assign(n, 0.0f);

    if (pc.Spin == SpinMode::LockedToStar)
    {
        return ClimateError::Success;
    }

    std::vector<double> x1Re(n, 0.0);
    std::vector<double> x1Im(n, 0.0);
    std::vector<double> x2Re(n, 0.0);
    std::vector<double> x2Im(n, 0.0);
    Block2SolverWorkspace ws1{};
    Block2SolverWorkspace ws2{};
    std::array<ClimateError, 2> harmErrs{ ClimateError::Success, ClimateError::Success };

    SolverParams sp1 = solver_params;
    sp1.UseWCycle = true;
    sp1.Label = "ebm_k1";
    SolverParams sp2 = solver_params;
    sp2.UseWCycle = true;
    sp2.Label = "ebm_k2";

    const auto solveHarm = [&](int32_t /*worker_idx*/, int32_t task_idx)
    {
        if (task_idx == 0)
        {
            harmErrs[0] = SolveHarmonicPair(sys1, f1_re, f1_im, sp1, ws1, x1Re, x1Im, out_t1_re, out_t1_im);
        }
        else
        {
            harmErrs[1] = SolveHarmonicPair(sys2, f2_re, f2_im, sp2, ws2, x2Re, x2Im, out_t2_re, out_t2_im);
        }
    };

    const int32_t harmThreads = (solver_params.Backend != nullptr) ? 1 : 2;
    ParallelFor(2, harmThreads, solveHarm);

    if (harmErrs[0] != ClimateError::Success)
    {
        return harmErrs[0];
    }

    return harmErrs[1];
}

ClimateResult<ClimateStateM2> SolveGlobalClimateM2(const SphereMeshFV& mesh,
                                                   const ClimateMask& mask,
                                                   const GenotypeParams& params,
                                                   const SolverParams& solver_params)
{
    const auto tStart = std::chrono::steady_clock::now();
    const foundation::threading::ScopedThreadPin pCorePin(GetPerformanceCoreIds());
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const size_t monthStride = n * static_cast<size_t>(k_MonthCount);

    if (params.Fidelity == FidelityTier::Deep)
    {
        return std::unexpected(ClimateError::NotImplemented);
    }

    if (params.Fidelity == FidelityTier::Invalid)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    if (mesh.CellCount <= 0
        || mask.ElevKm.size() != n
        || mask.ConnectedOcean.size() != n
        || mask.FloodedLake.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const bool fastMode = (params.Fidelity == FidelityTier::Fast);
    const int32_t maxPicardIters = fastMode ? 3 : k_MaxPicardIters;

    const ClimateConstants pc = MakeClimateConstants(params);
    const RadiationParams rad = MakeRadiationParams(pc, params);

    // A1: exact daily-mean insolation harmonics.
    ClimateResult<InsolationHarmonics> harmRes = ComputeInsolationHarmonics(mesh, params, 365);

    if (!harmRes.has_value())
    {
        return std::unexpected(harmRes.error());
    }

    const InsolationHarmonics& harm = *harmRes;

    // A2: initial annual-mean wind guess.
    ClimateResult<WindState> initWindRes = ComputeInitialAnnualWinds(mesh, mask, params);

    if (!initWindRes.has_value())
    {
        return std::unexpected(initWindRes.error());
    }

    // A3: initial Bhatnagar (2026) two-layer dynamical slab ocean from initial temperature estimate.
    const std::vector<float> initTempC(n, static_cast<float>(k_InitialTempC));
    ClimateResult<OceanState> oceanRes = SolveOceanCirculation(mesh,
                                                               mask,
                                                               initWindRes->AnnualWindEast,
                                                               initWindRes->AnnualWindNorth,
                                                               initTempC,
                                                               params);

    if (!oceanRes.has_value())
    {
        return std::unexpected(oceanRes.error());
    }

    ClimateStateM2 state{};
    state.Order = mesh.Order;
    state.CellCount = mesh.CellCount;
    state.DxKm = mesh.DxM * 0.001;
    state.Ocean = std::move(*oceanRes);
    state.Winds = std::move(*initWindRes);

    const std::vector<float> initialAlbedo = BuildInitialAlbedo(mask,
                                                                rad,
                                                                params.IceStartCold,
                                                                state.CloudFracMean);
    state.AlbedoMonthly.resize(monthStride);

    for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
    {
        std::ranges::copy(initialAlbedo, state.AlbedoMonthly.begin() + static_cast<std::ptrdiff_t>(m * n));
    }

    state.SeaIceFrac.assign(n, params.IceStartCold ? 1.0f : 0.0f);
    state.T0C.assign(n, static_cast<float>(k_InitialTempC));
    state.T1Re.assign(n, 0.0f);
    state.T1Im.assign(n, 0.0f);
    state.T2Re.assign(n, 0.0f);
    state.T2Im.assign(n, 0.0f);
    state.TempMonthlyC.assign(monthStride, static_cast<float>(k_InitialTempC));
    state.OlrMeanWM2.assign(n, 0.0f);

    std::vector<float> f0(n, 0.0f);
    std::vector<float> f1Re(n, 0.0f);
    std::vector<float> f1Im(n, 0.0f);
    std::vector<float> f2Re(n, 0.0f);
    std::vector<float> f2Im(n, 0.0f);
    std::vector<float> heatCap(n, 0.0f);
    std::vector<float> cellD(n, 0.0f);
    std::vector<float> cellBeff(n, static_cast<float>(params.OlrB));
    std::vector<float> olrNetAtT0(n, 0.0f);
    std::vector<float> prevT0C(n, static_cast<float>(k_InitialTempC));
    std::vector<float> windConv(n, 0.0f);
    std::vector<float> rhs0;
    std::vector<float> tSlMonthly(monthStride, static_cast<float>(k_InitialTempC));
    const HeatWind heatWind = ComputeHeatWind(mesh,
                                              mask.ConnectedOcean,
                                              state.Winds,
                                              pc);
    ComputeWindConvergence(mesh, state.Winds.AnnualWindEast, state.Winds.AnnualWindNorth, windConv);
    std::vector<double> x0(n, k_InitialTempC);
    std::vector<double> x1Re(n, 0.0);
    std::vector<double> x1Im(n, 0.0);
    std::vector<double> x2Re(n, 0.0);
    std::vector<double> x2Im(n, 0.0);
    ScalarSolverWorkspace ws0{};
    Block2SolverWorkspace ws1{};
    Block2SolverWorkspace ws2{};

    constexpr double k_InexactPicardTol = 1e-4;
    double prevMeanIce = params.IceStartCold ? 1.0 : 0.0;
    bool runFinalTightPass = false;

    // A4-A5: under-relaxed Newton-Picard loop on KJL23 OLR, Shields/YCA13 albedo, and moist diffusivity.
    // Intermediate passes solve to 1e-4; the final pass solves to solver_params.RelativeTolerance (1e-6).
    for (int32_t pass = 0; pass < maxPicardIters; ++pass)
    {
        state.PicardIterations = pass + 1;
        const bool isFinalTightPass = runFinalTightPass || (pass + 1 == maxPicardIters);
        const double passTol = isFinalTightPass
            ? solver_params.RelativeTolerance
            : std::max(solver_params.RelativeTolerance, k_InexactPicardTol);
        UpdateCellDiffusivity(params, pc, state.T0C, cellD, state.EffectiveDiffusivityD);

        const ClimateError projErr =
            ProjectSeasonalForcing(mesh, harm, state.AlbedoMonthly, f0, f1Re, f1Im, f2Re, f2Im);

        if (projErr != ClimateError::Success)
        {
            return std::unexpected(projErr);
        }

        BuildHeatCapacity(mesh, mask, state.SeaIceFrac, params, heatCap);

        // Couple two-layer dynamical slab ocean heat flux convergence into the EBM Picard loop.
        {
            ClimateResult<OceanState> oceanStep = SolveOceanCirculation(mesh,
                                                                        mask,
                                                                        state.Winds.AnnualWindEast,
                                                                        state.Winds.AnnualWindNorth,
                                                                        state.T0C,
                                                                        params,
                                                                        state.Ocean.DeepTempC);

            if (!oceanStep.has_value())
            {
                return std::unexpected(oceanStep.error());
            }

            state.Ocean = std::move(*oceanStep);
        }
        EvaluateNetOlrAndBeffBatchWithElevation(state.T0C, mask.ElevKm, state.CloudFracMean, rad, olrNetAtT0, cellBeff);
        prevT0C = state.T0C;

        ScalarLinearSystem sys0{};
        Block2LinearSystem sys1{};
        Block2LinearSystem sys2{};
        BuildEbmOperators(mesh,
                          mask,
                          state.Ocean,
                          heatWind,
                          state.SeaIceFrac,
                          heatCap,
                          cellD,
                          cellBeff,
                          pc,
                          sys0,
                          sys1,
                          sys2);

        BuildLinearizedOlrRhs(f0, state.Ocean.OceanHeatFluxWM2, olrNetAtT0, cellBeff, state.T0C, rhs0);

        const std::span<const uint32_t> pCores = GetPerformanceCoreIds();
        const int32_t pCoreCount = !pCores.empty()
            ? static_cast<int32_t>(pCores.size())
            : std::max(1, static_cast<int32_t>(std::thread::hardware_concurrency()));
        SolverParams t0SolverParams = solver_params;
        t0SolverParams.RelativeTolerance = passTol;
        t0SolverParams.UseWCycle = true;
        t0SolverParams.IntraThreads = std::min(pCoreCount, 8);
        t0SolverParams.Label = "ebm_t0";
        SolverParams k1SolverParams = solver_params;
        k1SolverParams.RelativeTolerance = passTol;
        k1SolverParams.UseWCycle = true;
        k1SolverParams.IntraThreads = std::max(1, std::min(pCoreCount / 2, 4));
        k1SolverParams.Label = "ebm_k1";
        SolverParams k2SolverParams = k1SolverParams;
        k2SolverParams.Label = "ebm_k2";

        const ScalarMgHierarchy h0 = BuildScalarMgHierarchy(sys0, t0SolverParams);
        const SolveStats st0 = SolveScalarWithHierarchy(h0, rhs0, x0, t0SolverParams, ws0);

        if (st0.Status != ClimateError::Success)
        {
            return std::unexpected(st0.Status);
        }

        NarrowToFloat(x0, state.T0C);
        const double maxDeltaT0 = MaxAbsDiff(state.T0C, prevT0C);
        EvaluateNetOlrAndBeffBatchWithElevation(state.T0C, mask.ElevKm, state.CloudFracMean, rad, state.OlrMeanWM2, cellBeff);
        state.HeatImbalanceWM2 = MeanOf(f0) + MeanOf(state.Ocean.OceanHeatFluxWM2) - MeanOf(state.OlrMeanWM2);
        state.BondAlbedo = std::clamp(1.0 - MeanOf(f0) / std::max(pc.MeanInsolationQ, 1.0), 0.0, 1.0);

        if (pc.Spin != SpinMode::LockedToStar)
        {
            if (fastMode)
            {
                const ClimateError err1 = SolveHarmonicPair(sys1,
                                                            f1Re,
                                                            f1Im,
                                                            k1SolverParams,
                                                            ws1,
                                                            x1Re,
                                                            x1Im,
                                                            state.T1Re,
                                                            state.T1Im);

                if (err1 != ClimateError::Success)
                {
                    return std::unexpected(err1);
                }
            }
            else
            {
                std::array<ClimateError, 2> harmErrs{ ClimateError::Success, ClimateError::Success };

                const auto solveHarm = [&](int32_t /*worker_idx*/, int32_t task_idx)
                {
                    if (task_idx == 0)
                    {
                        harmErrs[0] = SolveHarmonicPair(sys1,
                                                        f1Re,
                                                        f1Im,
                                                        k1SolverParams,
                                                        ws1,
                                                        x1Re,
                                                        x1Im,
                                                        state.T1Re,
                                                        state.T1Im);
                    }
                    else
                    {
                        harmErrs[1] = SolveHarmonicPair(sys2,
                                                        f2Re,
                                                        f2Im,
                                                        k2SolverParams,
                                                        ws2,
                                                        x2Re,
                                                        x2Im,
                                                        state.T2Re,
                                                        state.T2Im);
                    }
                };

                const int32_t harmThreads = (solver_params.Backend != nullptr) ? 1 : 2;
                ParallelFor(2, harmThreads, solveHarm);

                if (harmErrs[0] != ClimateError::Success)
                {
                    return std::unexpected(harmErrs[0]);
                }

                if (harmErrs[1] != ClimateError::Success)
                {
                    return std::unexpected(harmErrs[1]);
                }
            }
        }

        // Harmonic reconstruction yields sea-level temperature T_sl; subtract lapse rate once for surface T.
        ReconstructMonthlyTemp(mesh.CellCount,
                               state.T0C,
                               state.T1Re,
                               state.T1Im,
                               state.T2Re,
                               state.T2Im,
                               tSlMonthly);
        state.TempMonthlyC.resize(monthStride);

        for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
        {
            const std::span<const float> seaLevel(tSlMonthly.data() + m * n, n);
            const std::span<float> surface(state.TempMonthlyC.data() + m * n, n);
            SubtractLapseRate(seaLevel, mask.ElevKm, pc.LapseRateKPerKm, surface);
        }

        double curMeanIce = 0.0;
        const double relax = (pass == 0) ? 1.0 : k_AlbedoRelax;
        UpdateRadiationAlbedoAndClouds(mesh,
                                       mask,
                                       rad,
                                       state.TempMonthlyC,
                                       windConv,
                                       harm.TidalQ,
                                       relax,
                                       state.AlbedoMonthly,
                                       state.SeaIceFrac,
                                       state.CloudFracMean,
                                       curMeanIce);

        const bool converged = (pass >= 2)
            && (std::abs(curMeanIce - prevMeanIce) < k_IceDeltaTol)
            && (maxDeltaT0 < k_TempDeltaTolK);

        if (isFinalTightPass)
        {
            if (converged)
            {
                break;
            }
        }
        else if (converged)
        {
            runFinalTightPass = true;
        }

        prevMeanIce = curMeanIce;
    }

    // A7: monthly (Standard) or 1 annual-mean broadcast (Fast) ITCZ, Matsuno-Gill, and zonal winds.
    std::vector<float> windTempMonthly;

    if (fastMode)
    {
        windTempMonthly.resize(monthStride);

        for (size_t m = 0u; m < static_cast<size_t>(k_MonthCount); ++m)
        {
            std::ranges::copy(state.T0C, windTempMonthly.begin() + static_cast<std::ptrdiff_t>(m * n));
        }
    }

    const std::span<const float> windTempInput = fastMode
        ? std::span<const float>(windTempMonthly)
        : std::span<const float>(tSlMonthly);
    ClimateResult<WindState> monthlyWindRes = ComputeMonthlyWinds(mesh,
                                                                  mask,
                                                                  windTempInput,
                                                                  params,
                                                                  solver_params);

    if (!monthlyWindRes.has_value())
    {
        return std::unexpected(monthlyWindRes.error());
    }

    state.Winds = std::move(*monthlyWindRes);

    // A9: one outer refresh of the two-layer dynamical slab ocean with the converged monthly winds.
    if (!fastMode)
    {
        ClimateResult<OceanState> oceanRefresh = SolveOceanCirculation(mesh,
                                                                       mask,
                                                                       state.Winds.AnnualWindEast,
                                                                       state.Winds.AnnualWindNorth,
                                                                       state.T0C,
                                                                       params,
                                                                       state.Ocean.DeepTempC);

        if (oceanRefresh.has_value())
        {
            state.Ocean = std::move(*oceanRefresh);

            // One final T0 solve with the refreshed ocean heat flux so SST matches the converged
            // Matsuno-Gill winds and eastward equatorial heat transport (e.g. Hu & Yang 2014 lobster pattern).
            const HeatWind refreshedHeatWind = ComputeHeatWind(mesh, mask.ConnectedOcean, state.Winds, pc);
            UpdateCellDiffusivity(params, pc, state.T0C, cellD, state.EffectiveDiffusivityD);
            EvaluateNetOlrAndBeffBatchWithElevation(state.T0C, mask.ElevKm, state.CloudFracMean, rad, olrNetAtT0, cellBeff);
            ScalarLinearSystem finalSys0{};
            Block2LinearSystem unusedSys1{};
            Block2LinearSystem unusedSys2{};
            BuildEbmOperators(mesh,
                              mask,
                              state.Ocean,
                              refreshedHeatWind,
                              state.SeaIceFrac,
                              heatCap,
                              cellD,
                              cellBeff,
                              pc,
                              finalSys0,
                              unusedSys1,
                              unusedSys2);
            BuildLinearizedOlrRhs(f0, state.Ocean.OceanHeatFluxWM2, olrNetAtT0, cellBeff, state.T0C, rhs0);
            SolverParams finalSp = solver_params;
            finalSp.UseWCycle = true;
            finalSp.Label = "ebm_t0_final";
            const ScalarMgHierarchy hFinal = BuildScalarMgHierarchy(finalSys0, finalSp);
            const SolveStats stFinal = SolveScalarWithHierarchy(hFinal, rhs0, x0, finalSp, ws0);

            if (stFinal.Status == ClimateError::Success)
            {
                NarrowToFloat(x0, state.T0C);
                EvaluateNetOlrAndBeffBatchWithElevation(state.T0C, mask.ElevKm, state.CloudFracMean, rad, state.OlrMeanWM2, cellBeff);
                state.HeatImbalanceWM2 = MeanOf(f0) + MeanOf(state.Ocean.OceanHeatFluxWM2) - MeanOf(state.OlrMeanWM2);
                ReconstructMonthlyTemp(mesh.CellCount,
                                       state.T0C,
                                       state.T1Re,
                                       state.T1Im,
                                       state.T2Re,
                                       state.T2Im,
                                       tSlMonthly);

                for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
                {
                    const std::span<const float> seaLevel(tSlMonthly.data() + m * n, n);
                    const std::span<float> surface(state.TempMonthlyC.data() + m * n, n);
                    SubtractLapseRate(seaLevel, mask.ElevKm, pc.LapseRateKPerKm, surface);
                }
            }
        }
    }

    SummarizeTemperatures(mask, pc.LapseRateKPerKm, state);
    state.Ledger.NonDim = pc.NonDim;
    state.Ledger.HeatImbalanceWM2 = state.HeatImbalanceWM2;
    state.Ledger.NetTorque = ComputeGlobalNetTorque(mesh, state.Winds.AnnualSurfaceTauEast);

    const auto tEnd = std::chrono::steady_clock::now();
    state.SolveTimeMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

    return state;
}

namespace
{
    double VisibleShare(double star_temperature_k) noexcept
    {
        // share of black body light with a wavelength below 1 um, as the standard series
        const double x = 14388.0 / std::max(star_temperature_k, 1000.0);
        double sum = 0.0;

        for (int32_t k = 1; k <= 5; ++k)
        {
            const double order = static_cast<double>(k);
            const double polynomial = x * x * x + 3.0 * x * x / order + 6.0 * x / (order * order)
                + 6.0 / (order * order * order);
            sum += std::exp(-order * x) * polynomial / order;
        }

        return sum * 15.0 / (std::numbers::pi * std::numbers::pi * std::numbers::pi * std::numbers::pi);
    }

    double IceReflectance(double star_temperature_k) noexcept
    {
        const double visible = VisibleShare(star_temperature_k);

        return visible * k_IceVisibleReflectance + (1.0 - visible) * k_IceInfraredReflectance;
    }

    double MeanOf(std::span<const float> values) noexcept
    {
        double sum = 0.0;

        for (size_t i = 0; i < values.size(); i += k_FloatLanes)
        {
            sum += SumLanes(math::FloatVector8::Load(values.data() + i));
        }

        return sum / static_cast<double>(values.size());
    }

    DiffusivityLimits ComputeDiffusivityLimits(const GenotypeParams& params) noexcept
    {
        // Vladilo et al. (2015) genotype scaling: (p/p0)^0.4 * (Omega/Omega0)^-0.8 * (R/R0)^-1.2.
        const double pRatio = std::max(params.SurfacePressurePa, 100.0) / k_EarthPressurePa;
        const double oRatio = std::max(std::abs(params.RotationRateRadS), 1.0e-12) / k_EarthOmega;
        const double rRatio = std::max(params.RadiusKm, 100.0) / k_EarthRadiusKm;
        const double scale = std::pow(pRatio, 0.4) * std::pow(oRatio, -0.8) * std::pow(rRatio, -1.2);

        // Cap so diffusion length R * sqrt(D / B) <= 1.2 * R.
        return DiffusivityLimits{ scale, 1.44 * std::max(params.OlrB, 0.1) };
    }

    double EffectiveDiffusivity(const GenotypeParams& params,
                                const ClimateConstants& pc,
                                const DiffusivityLimits& limits,
                                double t0_c) noexcept
    {
        double dVal = params.UseMoistD ? params.DryDiffusivityForMoistWPerM2K : params.BaseDiffusivityWPerM2K;

        if (params.UseMoistD)
        {
            const double tempK = std::clamp(t0_c + 273.15, 200.0, 360.0);
            const double dqDt = DqStarDT(tempK, pc.SurfacePressurePa, pc.WaterAirMolarRatio);
            const double moistFactor = (k_Lv * params.RelHumidity / pc.SpecificHeatCp) * dqDt;
            dVal *= (1.0 + std::max(0.0, moistFactor));
        }

        return std::clamp(dVal * limits.Scale, 0.05, limits.Cap);
    }

    void UpdateCellDiffusivity(const GenotypeParams& params,
                               const ClimateConstants& pc,
                               std::span<const float> t0_c,
                               std::vector<float>& out_cell_d,
                               double& out_mean_d)
    {
        const DiffusivityLimits limits = ComputeDiffusivityLimits(params);
        double sumD = 0.0;

        for (size_t i = 0; i < t0_c.size(); ++i)
        {
            const double cellD = EffectiveDiffusivity(params, pc, limits, static_cast<double>(t0_c[i]));
            out_cell_d[i] = static_cast<float>(cellD);
            sumD += cellD;
        }

        out_mean_d = sumD / static_cast<double>(t0_c.size());
    }

    math::VectorMask8 ByteLanes(std::span<const uint8_t> bytes, size_t first) noexcept
    {
        return math::VectorMask8::LoadBytes(bytes.data() + first);
    }

    double SumLanes(math::FloatVector8 value) noexcept
    {
        std::array<float, k_FloatLanes> lanes{};
        value.Store(lanes.data());
        double sum = 0.0;

        for (float lane : lanes)
        {
            sum += static_cast<double>(lane);
        }

        return sum;
    }

    MonthPhase BuildMonthPhase(int32_t month) noexcept
    {
        const double phase = (2.0 * std::numbers::pi * static_cast<double>(month)) / k_MonthCount;

        return MonthPhase{ static_cast<float>(std::cos(phase)),
                           static_cast<float>(std::sin(phase)),
                           static_cast<float>(std::cos(2.0 * phase)),
                           static_cast<float>(std::sin(2.0 * phase)) };
    }

    std::vector<float> BuildInitialAlbedo(const ClimateMask& mask,
                                          const RadiationParams& rad,
                                          bool ice_start_cold,
                                          std::vector<float>& out_cloud_frac_mean)
    {
        const size_t n = mask.ConnectedOcean.size();
        std::vector<float> albedo(n);
        out_cloud_frac_mean.resize(n);

        const double cloudAlb = rad.LockedToStar
            ? (0.34 + 0.26 * rad.SlowRotatorCloudDeck)
            : 0.37;
        const double cloudAlbOcean = std::clamp(cloudAlb + rad.MarineSulfateAlbedoDelta, 0.05, 0.92);

        const bool hasLandOverride = (mask.LandAlbedoOverride.size() == n);
        const bool hasBareLand = (mask.BareLandAlbedo.size() == n);

        for (size_t i = 0; i < n; ++i)
        {
            const bool isOcean = (mask.ConnectedOcean[i] != 0u);

            if (ice_start_cold)
            {
                const double raw = rad.ClearSkyAlbedos.Snow;
                albedo[i] = static_cast<float>(std::clamp(1.0 - (1.0 - raw) * rad.AerosolSwTransmittance, 0.05, 0.95));
                out_cloud_frac_mean[i] = 0.15f;
            }
            else
            {
                double landAlb = rad.ClearSkyAlbedos.Land;

                if (hasLandOverride)
                {
                    landAlb = std::clamp(static_cast<double>(mask.LandAlbedoOverride[i]), 0.05, 0.85);
                }
                else if (hasBareLand)
                {
                    landAlb = std::clamp(static_cast<double>(mask.BareLandAlbedo[i]) * rad.StarLandScale, 0.05, 0.85);
                }

                const double clearAlb = isOcean ? rad.ClearSkyAlbedos.Ocean : landAlb;
                const double initCloud = isOcean ? 0.55 : 0.40;
                const double effCloudAlb = isOcean ? cloudAlbOcean : cloudAlb;
                const double raw = clearAlb + initCloud * (effCloudAlb - clearAlb);
                albedo[i] = static_cast<float>(std::clamp(1.0 - (1.0 - raw) * rad.AerosolSwTransmittance, 0.05, 0.95));
                out_cloud_frac_mean[i] = static_cast<float>(initCloud);
            }
        }

        return albedo;
    }

    void BuildHeatCapacity(const SphereMeshFV& mesh,
                           const ClimateMask& mask,
                           std::span<const float> sea_ice_frac,
                           const GenotypeParams& params,
                           std::vector<float>& out_c)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        out_c.resize(n);

        const float cLand = static_cast<float>(params.LandHeatCapJPerM2K);
        const float cOcean = static_cast<float>(k_RhoWater * k_CpWater * params.OceanMixedLayerM);
        const float cLake = static_cast<float>(k_RhoWater * k_CpWater * params.ShallowLakeM);
        const math::FloatVector8 vOcean = math::FloatVector8::Replicate(cOcean);
        const math::FloatVector8 vLake = math::FloatVector8::Replicate(cLake);
        const math::FloatVector8 vLand = math::FloatVector8::Replicate(cLand);
        const math::FloatVector8 vIce = math::FloatVector8::Replicate(2.0f * cLand);
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);

        for (size_t i = 0; i < n; i += k_FloatLanes)
        {
            const math::FloatVector8 iceF = math::FloatVector8::Load(sea_ice_frac.data() + i);
            const math::FloatVector8 oceanC = (one - iceF).MultiplyAdd(vOcean, iceF * vIce);
            const math::FloatVector8 landC = math::Select(ByteLanes(mask.FloodedLake, i), vLand, vLake);

            math::Select(ByteLanes(mask.ConnectedOcean, i), landC, oceanC).Store(out_c.data() + i);
        }
    }

    double AddDiffusionRow(const EbmContext& ctx, size_t cell, ScalarLinearSystem& io_k0) noexcept
    {
        const double radiusSq = ctx.Mesh.RadiusM * ctx.Mesh.RadiusM;
        const double kI = static_cast<double>(ctx.CellDiffusivityD[cell]) * radiusSq;
        double diagSum = 0.0;

        for (size_t e = 0; e < k_LapStencil; ++e)
        {
            const size_t nb = static_cast<size_t>(ctx.Mesh.LapNbr[e][cell]);
            const double kNb = static_cast<double>(ctx.CellDiffusivityD[nb]) * radiusSq;
            const double kEdge = (kI + kNb > 0.0) ? ((2.0 * kI * kNb) / (kI + kNb)) : 0.0;
            const double w = kEdge * static_cast<double>(ctx.Mesh.LapGeom[e][cell]);
            io_k0.Off[e][cell] = static_cast<float>(-w);
            diagSum += w;
        }

        return diagSum;
    }

    double EdgeAdvectionFluxWPerK(const EbmContext& ctx, size_t cell, size_t edge) noexcept
    {
        const int32_t nb = ctx.Mesh.EdgeNbr[edge][cell];
        const size_t snb = static_cast<size_t>(nb);
        const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(ctx.Mesh, static_cast<int32_t>(cell), nb);
        const double edgeScale = static_cast<double>(ctx.Mesh.EdgeLenM[edge][cell]) * ctx.InvArea;
        double fluxWPerK = 0.0;

        if (ctx.HasWinds)
        {
            const double ue = 0.5 * (static_cast<double>(ctx.Winds.East[cell])
                + static_cast<double>(ctx.Winds.East[snb]));
            const double un = 0.5 * (static_cast<double>(ctx.Winds.North[cell])
                + static_cast<double>(ctx.Winds.North[snb]));
            fluxWPerK += ctx.AtmosphericHeatCap * (ue * unit.East + un * unit.North) * edgeScale;
        }

        return fluxWPerK;
    }

    double AddAdvectionRow(const EbmContext& ctx, size_t cell, ScalarLinearSystem& io_k0) noexcept
    {
        // Upwind atmospheric advection over the 4 cardinal edges.
        double inflowSum = 0.0;

        if (!ctx.HasWinds)
        {
            return inflowSum;
        }

        for (size_t e = 0; e < k_EdgeCount; ++e)
        {
            const double fluxWPerK = EdgeAdvectionFluxWPerK(ctx, cell, e);

            // Upwind advective form u . grad(T): only inflow edges (flux < 0) contribute.
            // Keeps row sum of diffusion + advection == 0 (M-matrix, zero fake divergence heating).
            if (fluxWPerK >= 0.0)
            {
                continue;
            }

            for (size_t s = 0; s < k_LapStencil; ++s)
            {
                if (io_k0.Nbr[s][cell] == ctx.Mesh.EdgeNbr[e][cell])
                {
                    io_k0.Off[s][cell] += static_cast<float>(fluxWPerK);
                    inflowSum += fluxWPerK;
                    break;
                }
            }
        }

        return inflowSum;
    }

    void BuildHarmonicBlock(const ScalarLinearSystem& k0,
                            std::span<const float> heat_cap,
                            double omega_orb_rad_s,
                            double harmonic,
                            Block2LinearSystem& out_block)
    {
        const size_t n = heat_cap.size();
        out_block.Order = k0.Order;
        out_block.CellCount = k0.CellCount;
        out_block.StencilSize = k_LapStencil;
        out_block.SharedOffDiagonal = true;
        out_block.D00 = k0.Diag;
        out_block.D11 = k0.Diag;
        out_block.D01.resize(n);
        out_block.D10.resize(n);

        const float rateF = static_cast<float>(harmonic * omega_orb_rad_s);
        const math::FloatVector8 rate = math::FloatVector8::Replicate(rateF);

        for (size_t i = 0; i < n; i += k_FloatLanes)
        {
            const math::FloatVector8 wC = rate * math::FloatVector8::Load(heat_cap.data() + i);

            (math::FloatVector8::Zero() - wC).Store(out_block.D01.data() + i);
            wC.Store(out_block.D10.data() + i);
        }

        for (size_t e = 0; e < k_LapStencil; ++e)
        {
            out_block.Nbr[e] = k0.Nbr[e];
            out_block.Off00[e] = k0.Off[e];
        }
    }

    void BuildEbmOperators(const SphereMeshFV& mesh,
                           const ClimateMask& mask,
                           const OceanState& ocean,
                           const HeatWind& heat_wind,
                           std::span<const float> sea_ice_frac,
                           std::span<const float> heat_cap,
                           std::span<const float> cell_diffusivity_d,
                           std::span<const float> cell_beff_w_m2_k,
                           const ClimateConstants& pc,
                           ScalarLinearSystem& out_k0,
                           Block2LinearSystem& out_k1,
                           Block2LinearSystem& out_k2)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const EbmContext ctx{ mesh,
                              mask,
                              ocean,
                              heat_wind,
                              sea_ice_frac,
                              cell_diffusivity_d,
                              k_AlphaAdv * pc.ColumnAirMassKgM2 * pc.SpecificHeatCp,
                              k_RhoWater * k_CpWater,
                              1.0 / mesh.CellAreaM2,
                              !ocean.OceanHeatFluxWM2.empty(),
                              !heat_wind.East.empty() };

        out_k0.Order = mesh.Order;
        out_k0.CellCount = mesh.CellCount;
        out_k0.StencilSize = k_LapStencil;
        out_k0.Diag.assign(n, 0.0f);

        for (size_t e = 0; e < k_LapStencil; ++e)
        {
            out_k0.Nbr[e] = mesh.LapNbr[e];
            out_k0.Off[e].assign(n, 0.0f);
        }

        for (size_t i = 0; i < n; ++i)
        {
            const double diffusion = AddDiffusionRow(ctx, i, out_k0);
            const double inflow = AddAdvectionRow(ctx, i, out_k0);

            out_k0.Diag[i] = static_cast<float>(static_cast<double>(cell_beff_w_m2_k[i]) + diffusion - inflow);
        }

        // k=1 and k=2 complex harmonic block2 operators share the same real part.
        BuildHarmonicBlock(out_k0, heat_cap, pc.OmegaOrbRadS, 1.0, out_k1);
        BuildHarmonicBlock(out_k0, heat_cap, pc.OmegaOrbRadS, 2.0, out_k2);
    }

    void BuildScalarRhs(std::span<const float> forcing,
                        std::span<const float> ocean_heat_flux_w_m2,
                        double greenhouse_a,
                        std::vector<float>& out_rhs)
    {
        const size_t n = forcing.size();
        out_rhs.resize(n);

        const math::FloatVector8 vA = math::FloatVector8::Replicate(static_cast<float>(greenhouse_a));

        for (size_t i = 0; i < n; i += k_FloatLanes)
        {
            const math::FloatVector8 net = math::FloatVector8::Load(forcing.data() + i) - vA;

            (net + math::FloatVector8::Load(ocean_heat_flux_w_m2.data() + i)).Store(out_rhs.data() + i);
        }
    }

    void BuildLinearizedOlrRhs(std::span<const float> forcing,
                               std::span<const float> ocean_heat_flux_w_m2,
                               std::span<const float> olr_net_w_m2,
                               std::span<const float> cell_beff_w_m2_k,
                               std::span<const float> t0_c,
                               std::vector<float>& out_rhs)
    {
        const size_t n = forcing.size();
        out_rhs.resize(n);

        for (size_t i = 0; i < n; i += k_FloatLanes)
        {
            const math::FloatVector8 f = math::FloatVector8::Load(forcing.data() + i);
            const math::FloatVector8 fo = math::FloatVector8::Load(ocean_heat_flux_w_m2.data() + i);
            const math::FloatVector8 olr = math::FloatVector8::Load(olr_net_w_m2.data() + i);
            const math::FloatVector8 beff = math::FloatVector8::Load(cell_beff_w_m2_k.data() + i);
            const math::FloatVector8 t0 = math::FloatVector8::Load(t0_c.data() + i);
            const math::FloatVector8 rhs = beff.MultiplyAdd(t0, f + fo - olr);

            rhs.Store(out_rhs.data() + i);
        }
    }

    double MaxAbsDiff(std::span<const float> a, std::span<const float> b) noexcept
    {
        math::FloatVector8 maxVec = math::FloatVector8::Zero();

        for (size_t i = 0; i < a.size(); i += k_FloatLanes)
        {
            const math::FloatVector8 diff = (math::FloatVector8::Load(a.data() + i)
                - math::FloatVector8::Load(b.data() + i)).Abs();
            maxVec = maxVec.Max(diff);
        }

        return static_cast<double>(maxVec.HorizontalMax());
    }

    ClimateError SolveHarmonicPair(const Block2LinearSystem& sys,
                                   std::span<const float> f_re,
                                   std::span<const float> f_im,
                                   const SolverParams& solver_params,
                                   Block2SolverWorkspace& workspace,
                                   std::vector<double>& io_x_re,
                                   std::vector<double>& io_x_im,
                                   std::vector<float>& out_re,
                                   std::vector<float>& out_im)
    {
        float maxAbs = 0.0f;

        for (size_t i = 0u; i < f_re.size(); ++i)
        {
            maxAbs = std::max(maxAbs, std::abs(f_re[i]));
            maxAbs = std::max(maxAbs, std::abs(f_im[i]));
        }

        if (maxAbs <= 1e-6f)
        {
            std::ranges::fill(io_x_re, 0.0);
            std::ranges::fill(io_x_im, 0.0);
            std::ranges::fill(out_re, 0.0f);
            std::ranges::fill(out_im, 0.0f);
            return ClimateError::Success;
        }

        const Block2MgHierarchy hierarchy = BuildBlock2MgHierarchy(sys, solver_params);
        const SolveStats stats =
            SolveBlock2WithHierarchy(hierarchy, f_re, f_im, io_x_re, io_x_im, solver_params, workspace);

        if (stats.Status != ClimateError::Success)
        {
            return stats.Status;
        }

        NarrowToFloat(io_x_re, out_re);
        NarrowToFloat(io_x_im, out_im);

        return ClimateError::Success;
    }

    void ReconstructMonthlyTemp(int32_t cell_count,
                                std::span<const float> t0,
                                std::span<const float> t1_re,
                                std::span<const float> t1_im,
                                std::span<const float> t2_re,
                                std::span<const float> t2_im,
                                std::vector<float>& out_monthly)
    {
        const size_t n = static_cast<size_t>(cell_count);
        out_monthly.resize(n * static_cast<size_t>(k_MonthCount));

        for (int32_t m = 0; m < k_MonthCount; ++m)
        {
            const MonthPhase phase = BuildMonthPhase(m);
            const math::FloatVector8 c1 = math::FloatVector8::Replicate(phase.Cos1);
            const math::FloatVector8 s1 = math::FloatVector8::Replicate(phase.Sin1);
            const math::FloatVector8 c2 = math::FloatVector8::Replicate(phase.Cos2);
            const math::FloatVector8 s2 = math::FloatVector8::Replicate(phase.Sin2);
            float* out = out_monthly.data() + static_cast<size_t>(m) * n;

            for (size_t i = 0; i < n; i += k_FloatLanes)
            {
                const math::FloatVector8 first = math::FloatVector8::Load(t1_re.data() + i) * c1
                    - math::FloatVector8::Load(t1_im.data() + i) * s1;
                const math::FloatVector8 second = math::FloatVector8::Load(t2_re.data() + i) * c2
                    - math::FloatVector8::Load(t2_im.data() + i) * s2;

                (math::FloatVector8::Load(t0.data() + i) + first + second).Store(out + i);
            }
        }
    }

    void SubtractLapseRate(std::span<const float> sea_level_c,
                           std::span<const float> elev_km,
                           double lapse_rate_k_per_km,
                           std::span<float> out_surface_c) noexcept
    {
        const math::FloatVector8 lapse = math::FloatVector8::Replicate(static_cast<float>(lapse_rate_k_per_km));
        const math::FloatVector8 zero = math::FloatVector8::Zero();

        for (size_t i = 0; i < sea_level_c.size(); i += k_FloatLanes)
        {
            const math::FloatVector8 elevPos = math::FloatVector8::Load(elev_km.data() + i).Max(zero);

            const math::FloatVector8 seaLevel = math::FloatVector8::Load(sea_level_c.data() + i);
            (seaLevel - lapse * elevPos).Store(out_surface_c.data() + i);
        }
    }

    void SummarizeTemperatures(const ClimateMask& mask,
                               double lapse_rate_k_per_km,
                               ClimateStateM2& state)
    {
        // T0C is sea-level reduced; subtract lapse rate once for surface TempMeanC.
        const size_t n = state.T0C.size();
        state.TempSeaLevelC = state.T0C;
        state.TempMeanC.resize(n);
        state.TempAmpC.resize(n);
        SubtractLapseRate(state.T0C, mask.ElevKm, lapse_rate_k_per_km, state.TempMeanC);

        const math::FloatVector8 two = math::FloatVector8::Replicate(2.0f);

        for (size_t i = 0; i < n; i += k_FloatLanes)
        {
            const math::FloatVector8 re = math::FloatVector8::Load(state.T1Re.data() + i);
            const math::FloatVector8 im = math::FloatVector8::Load(state.T1Im.data() + i);

            (two * re.MultiplyAdd(re, im * im).Sqrt()).Store(state.TempAmpC.data() + i);
        }
    }
}
}
