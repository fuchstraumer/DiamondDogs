#include "MoistureLfpm.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "ClimateConstants.hpp"
#include "SeasonalEbm.hpp"
#include "SphereSolver.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <ratio>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_LapStencil = 8;
    constexpr int32_t k_EdgeCount = 4;
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr double k_RhoWater = 1025.0;
    constexpr double k_EvapCoeffCE = 1.2e-3;
    constexpr double k_SeaIceFreezeC = -1.8;
    constexpr double k_MinWindReactionMS = 1.0;
    constexpr double k_MinWindEvapMS = 2.0;
    constexpr double k_FreezeWarmC = 2.0;
    constexpr double k_FreezeColdC = -5.0;
    constexpr double k_FreezeMinScale = 0.1;
    constexpr double k_MoistureRelTol = 1e-5;
    constexpr double k_MinPetMYr = 0.05;
    constexpr double k_MinPrecipDenomMYr = 1e-6;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr double k_EadyRefGrowthRateS = 0.7e-5;
    constexpr double k_RossbySpeedMS = 80.0;
    constexpr double k_BaroDiffVapourM2S = 3.2e6;
    constexpr double k_BaroWindSpeedMS = 6.0;
    constexpr double k_BaroFrontCondCoeff = 2.0;
    constexpr double k_OroCondCoeff = 2.5;
    constexpr double k_RefOroVerticalMS = 0.04;

    struct MoistureParams
    {
        double CondensationLengthM;
        double FalloutLengthM;
        double Beta0;
        double InvArea;
        double EvapPrefactor;
        double DiffVapour;
        double DiffCloud;
        double StormTrackScale;
        double YearSeconds;
        double MonthSeconds;
        double LapseRateKPerKm;
        double EadyThermalWindCoeff;
        double WaterAirMolarRatio;
        bool LockedToStar;
    };

    struct StormGeometry
    {
        std::vector<float> RotFactor;
        std::vector<float> ElevGradMag;
    };

    struct MoistureScratch
    {
        Block2LinearSystem Sys;
        std::vector<float> Rhs0;
        std::vector<float> Rhs1;
        std::vector<double> WV;
        std::vector<double> WC;
        std::vector<double> U3x;
        std::vector<double> U3y;
        std::vector<double> U3z;
        std::vector<double> UMag;
        std::vector<double> KF;
        std::vector<double> Eps;
        std::vector<float> TSeaLevel;
        std::vector<float> StormBaro;
        std::vector<float> DiffV;
        std::vector<float> DiffDiagV;
        std::vector<float> DiffDiagC;
    };

    MoistureParams BuildMoistureParams(const SphereMeshFV& mesh,
                                       const GenotypeParams& params,
                                       const ClimateConstants& pc) noexcept;
    StormGeometry BuildStormGeometry(const SphereMeshFV& mesh,
                                     const ClimateMask& mask,
                                     const GenotypeParams& params);
    MoistureScratch AllocateMoistureScratch(const SphereMeshFV& mesh);
    void ComputeWindSpeeds(std::span<const float> east,
                           std::span<const float> north,
                           std::span<double> out_mag) noexcept;
    void ComputeMonthlyBaroclinicIndex(const SphereMeshFV& mesh,
                                       const ClimateMask& mask,
                                       const StormGeometry& geom,
                                       const MoistureParams& mp,
                                       std::span<const float> temp_c,
                                       MoistureScratch& scratch) noexcept;
    void AssembleDiffusionStencil(const SphereMeshFV& mesh,
                                  const MoistureParams& mp,
                                  MoistureScratch& scratch) noexcept;
    double ComputeLandRecycling(double elev_km,
                                double t_surf_c,
                                double eps_max,
                                double scale_height_km) noexcept;
    double ComputeDaylightFactor(double sin_lat, double obliq_rad, int32_t month_index) noexcept;
    double AssembleMoistureMonth(const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const GenotypeParams& params,
                                 const MoistureParams& mp,
                                 const StormGeometry& storm_geom,
                                 std::span<const float> temp_c,
                                 std::span<const float> wind_east,
                                 std::span<const float> wind_north,
                                 std::span<float> out_evap_ms,
                                 MoistureScratch& scratch) noexcept;
    double RecordMoistureMonth(size_t cell_count,
                               const MoistureScratch& scratch,
                               std::span<float> out_precip_ms,
                               std::span<float> out_vapour_flux,
                               std::span<float> out_cloud_flux) noexcept;
    void ScaleMonthlyPrecipToYearly(std::span<const float> src_ms,
                                    double seconds_per_year,
                                    std::span<float> dst_myr) noexcept;
    void ComputeDerivedIndices(const SphereMeshFV& mesh,
                               const ClimateMask& mask,
                               const ClimateStateM2& base_state,
                               const GenotypeParams& params,
                               const MoistureParams& mp,
                               MoistureState& io_moisture);
}

ClimateResult<MoistureState> SolveMoistureLfpm(const SphereMeshFV& mesh,
                                               const ClimateMask& mask,
                                               const ClimateStateM2& base_state,
                                               const GenotypeParams& params,
                                               const SolverParams& solver_params)
{
    const auto tStart = std::chrono::steady_clock::now();
    const foundation::threading::ScopedThreadPin pCorePin(GetPerformanceCoreIds());
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const size_t expectedMonthly = n * static_cast<size_t>(k_MonthCount);

    if (mesh.CellCount <= 0
        || mask.ElevKm.size() != n
        || mask.ConnectedOcean.size() != n
        || base_state.TempMonthlyC.size() != expectedMonthly
        || base_state.Winds.WindEast.size() != expectedMonthly
        || base_state.Winds.WindNorth.size() != expectedMonthly)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const ClimateConstants pc = MakeClimateConstants(params);
    const MoistureParams mp = BuildMoistureParams(mesh, params, pc);
    const StormGeometry stormGeom = BuildStormGeometry(mesh, mask, params);

    MoistureState moisture{};
    moisture.MonthCount = k_MonthCount;
    moisture.PrecipMonthlyMS.assign(expectedMonthly, 0.0f);
    moisture.EvapMonthlyMS.assign(expectedMonthly, 0.0f);
    moisture.VapourFluxMonthlyM2S.assign(expectedMonthly, 0.0f);
    moisture.CloudFluxMonthlyM2S.assign(expectedMonthly, 0.0f);

    SolverParams moistSolver = solver_params;
    moistSolver.RelativeTolerance = std::min(solver_params.RelativeTolerance, k_MoistureRelTol);
    moistSolver.MaxIterations = std::max(solver_params.MaxIterations, 120);
    moistSolver.UseWCycle = true;
    moistSolver.Label = "lfpm_month";

    const bool hasExternalBackend = (moistSolver.Backend != nullptr && moistSolver.Backend->SolveBlock2 != nullptr);
    const std::span<const uint32_t> pCores = GetPerformanceCoreIds();
    const int32_t pCoreCount = !pCores.empty()
        ? static_cast<int32_t>(pCores.size())
        : std::max(1, static_cast<int32_t>(std::thread::hardware_concurrency()));
    const int32_t workerCount = hasExternalBackend ? 1 : std::min(k_MonthCount, pCoreCount);
    std::vector<MoistureScratch> scratches(static_cast<size_t>(workerCount));
    std::vector<Block2SolverWorkspace> workspaces(static_cast<size_t>(workerCount));
    std::array<double, k_MonthCount> monthEvapSums{};
    std::array<double, k_MonthCount> monthNetPrecipSums{};
    std::array<double, k_MonthCount> monthRelRes{};
    std::array<ClimateError, k_MonthCount> monthStatus{};
    std::ranges::fill(monthStatus, ClimateError::Success);

    const auto solveMonth = [&](int32_t worker_idx, int32_t month_idx)
    {
        const size_t wIdx = static_cast<size_t>(worker_idx);
        const size_t m = static_cast<size_t>(month_idx);
        MoistureScratch& scratch = scratches[wIdx];

        if (scratch.Sys.CellCount != mesh.CellCount)
        {
            scratch = AllocateMoistureScratch(mesh);
        }

        const size_t base = m * n;
        const std::span<const float> tempSlice(base_state.TempMonthlyC.data() + base, n);
        const std::span<const float> windEastSlice(base_state.Winds.WindEast.data() + base, n);
        const std::span<const float> windNorthSlice(base_state.Winds.WindNorth.data() + base, n);
        const std::span<float> evapSlice(moisture.EvapMonthlyMS.data() + base, n);

        const double monthEvapSum = AssembleMoistureMonth(mesh,
                                                          mask,
                                                          params,
                                                          mp,
                                                          stormGeom,
                                                          tempSlice,
                                                          windEastSlice,
                                                          windNorthSlice,
                                                          evapSlice,
                                                          scratch);
        monthEvapSums[m] = monthEvapSum;

        if (monthEvapSum <= 0.0)
        {
            return;
        }

        std::ranges::fill(scratch.WV, 0.0);
        std::ranges::fill(scratch.WC, 0.0);
        const Block2MgHierarchy hierarchy = BuildBlock2MgHierarchy(scratch.Sys, moistSolver);
        const SolveStats stats = SolveBlock2WithHierarchy(hierarchy,
                                                          scratch.Rhs0,
                                                          scratch.Rhs1,
                                                          scratch.WV,
                                                          scratch.WC,
                                                          moistSolver,
                                                          workspaces[wIdx]);

        if (stats.Status != ClimateError::Success)
        {
            monthStatus[m] = stats.Status;
            return;
        }

        monthRelRes[m] = stats.TrueRelResidual;

        const std::span<float> precipSlice(moisture.PrecipMonthlyMS.data() + base, n);
        const std::span<float> vapourSlice(moisture.VapourFluxMonthlyM2S.data() + base, n);
        const std::span<float> cloudSlice(moisture.CloudFluxMonthlyM2S.data() + base, n);
        monthNetPrecipSums[m] = RecordMoistureMonth(n, scratch, precipSlice, vapourSlice, cloudSlice);
    };

    ParallelFor(k_MonthCount, workerCount, solveMonth);

    double totalEvapSum = 0.0;
    double totalNetPrecipSum = 0.0;
    double maxRelRes = 0.0;

    for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
    {
        if (monthStatus[m] != ClimateError::Success)
        {
            return std::unexpected(monthStatus[m]);
        }

        totalEvapSum += monthEvapSums[m];
        totalNetPrecipSum += monthNetPrecipSums[m];
        maxRelRes = std::max(maxRelRes, monthRelRes[m]);
    }

    moisture.MaxRelResidual = maxRelRes;

    if (totalEvapSum > 0.0)
    {
        moisture.WaterBalanceRelErr = std::abs(totalNetPrecipSum - totalEvapSum) / totalEvapSum;
    }

    ComputeDerivedIndices(mesh, mask, base_state, params, mp, moisture);

    const auto tEnd = std::chrono::steady_clock::now();
    moisture.SolveTimeMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

    return moisture;
}

ClimateResult<ClimateStateM3> SolveGlobalClimateM3(const SphereMeshFV& mesh,
                                                   const ClimateMask& mask,
                                                   const GenotypeParams& params,
                                                   const SolverParams& solver_params)
{
    ClimateResult<ClimateStateM2> baseRes = SolveGlobalClimateM2(mesh, mask, params, solver_params);

    if (!baseRes.has_value())
    {
        return std::unexpected(baseRes.error());
    }

    ClimateResult<MoistureState> moistRes = SolveMoistureLfpm(mesh, mask, *baseRes, params, solver_params);

    if (!moistRes.has_value())
    {
        return std::unexpected(moistRes.error());
    }

    ClimateStateM3 state{};
    state.Base = std::move(*baseRes);
    state.Moisture = std::move(*moistRes);
    state.Base.Ledger.WaterBalanceRelErr = state.Moisture.WaterBalanceRelErr;

    return state;
}

namespace
{
    MoistureParams BuildMoistureParams(const SphereMeshFV& mesh,
                                       const GenotypeParams& params,
                                       const ClimateConstants& pc) noexcept
    {
        const double lC = std::max(params.CondensationLengthKm, 1.0) * 1000.0;
        const double lF = std::max(params.FalloutLengthKm, 1.0) * 1000.0;
        const double reachKm = params.ContinentalityLengthKm * std::max(params.RainReachScale, 0.01);
        const double lL = std::max(reachKm, params.CondensationLengthKm + 1.0) * 1000.0;
        const double diffVapour = std::max(params.EddyMoistureDiffusivityM2S, 0.0);

        return MoistureParams
        {
            .CondensationLengthM = lC,
            .FalloutLengthM = lF,
            .Beta0 = (1.0 - lC / lL) * (lL / lF - 1.0),
            .InvArea = 1.0 / mesh.CellAreaM2,
            .EvapPrefactor = params.WaterInventoryScale * (pc.RhoAirKgM3 / k_RhoWater) * k_EvapCoeffCE,
            .DiffVapour = diffVapour,
            .DiffCloud = 0.25 * diffVapour,
            .StormTrackScale = std::max(params.StormTrackScale, 0.0),
            .YearSeconds = pc.YearSeconds,
            .MonthSeconds = pc.MonthSeconds,
            .LapseRateKPerKm = pc.LapseRateKPerKm,
            .EadyThermalWindCoeff = pc.EadyThermalWindCoeff,
            .WaterAirMolarRatio = pc.WaterAirMolarRatio,
            .LockedToStar = (pc.Spin == SpinMode::LockedToStar),
        };
    }

    StormGeometry BuildStormGeometry(const SphereMeshFV& mesh,
                                     const ClimateMask& mask,
                                     const GenotypeParams& params)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        StormGeometry geom{};
        geom.RotFactor.assign(n, 0.0f);
        geom.ElevGradMag.assign(n, 0.0f);

        if (params.StormTrackScale <= 0.0)
        {
            return geom;
        }

        const double twoOmega = 2.0 * std::abs(params.RotationRateRadS);
        const double f0 = k_RossbySpeedMS / std::max(0.25 * mesh.RadiusM, 1.0);
        const double invF0 = 1.0 / f0;
        const float twoOmegaInvF0F = static_cast<float>(twoOmega * invF0);

        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 vHalf = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 vThousand = math::FloatVector8::Replicate(1000.0f);
        const math::FloatVector8 vTwoOmegaInvF0 = math::FloatVector8::Replicate(twoOmegaInvF0F);
        const float* sinLatPtr = mesh.SinLat.data();
        const float* elevPtr = mask.ElevKm.data();
        float* rotOut = geom.RotFactor.data();
        float* gradOut = geom.ElevGradMag.data();

        size_t i = 0;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 fRatio = math::FloatVector8::Load(sinLatPtr + i).Abs() * vTwoOmegaInvF0;
            const math::FloatVector8 fSq = fRatio * fRatio;
            (fSq / (vOne + fSq)).Store(rotOut + i);

            const math::FloatVector8 zSelfM = math::FloatVector8::Load(elevPtr + i).Max(vZero) * vThousand;
            math::FloatVector8 gradSqSum = vZero;

            for (size_t e = 0; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const math::IntVector8 nb = math::IntVector8::Load(mesh.EdgeNbr[e].data() + i);
                const math::FloatVector8 zNbM = math::FloatVector8::Gather(elevPtr, nb).Max(vZero) * vThousand;
                const math::FloatVector8 distM = math::FloatVector8::Load(mesh.EdgeDistM[e].data() + i).Max(vOne);
                const math::FloatVector8 slope = (zNbM - zSelfM) / distM;
                gradSqSum = slope.MultiplyAdd(slope, gradSqSum);
            }

            (vHalf * gradSqSum).Sqrt().Store(gradOut + i);
        }

        for (; i < n; ++i)
        {
            const double fRatio = twoOmega * std::abs(static_cast<double>(sinLatPtr[i])) * invF0;
            const double fSq = fRatio * fRatio;
            rotOut[i] = static_cast<float>(fSq / (1.0 + fSq));

            const double zSelfM = std::max(0.0, static_cast<double>(elevPtr[i])) * 1000.0;
            double gradSqSum = 0.0;

            for (size_t e = 0; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);
                const double zNbM = std::max(0.0, static_cast<double>(elevPtr[nb])) * 1000.0;
                const double distM = std::max(static_cast<double>(mesh.EdgeDistM[e][i]), 1.0);
                const double slope = (zNbM - zSelfM) / distM;
                gradSqSum += slope * slope;
            }

            gradOut[i] = static_cast<float>(std::sqrt(0.5 * gradSqSum));
        }

        return geom;
    }

    MoistureScratch AllocateMoistureScratch(const SphereMeshFV& mesh)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        MoistureScratch scratch{};
        scratch.Sys.Order = mesh.Order;
        scratch.Sys.CellCount = mesh.CellCount;
        scratch.Sys.CoarseOffScale = 1.0f;
        scratch.Sys.StencilSize = k_LapStencil;
        scratch.Sys.D00.resize(n);
        scratch.Sys.D01.resize(n);
        scratch.Sys.D10.resize(n);
        scratch.Sys.D11.resize(n);

        for (size_t e = 0; e < static_cast<size_t>(k_LapStencil); ++e)
        {
            scratch.Sys.Nbr[e] = mesh.LapNbr[e];
            scratch.Sys.Off00[e].assign(n, 0.0f);
            scratch.Sys.Off11[e].assign(n, 0.0f);
        }

        scratch.Rhs0.assign(n, 0.0f);
        scratch.Rhs1.assign(n, 0.0f);
        scratch.WV.assign(n, 0.0);
        scratch.WC.assign(n, 0.0);
        scratch.U3x.assign(n, 0.0);
        scratch.U3y.assign(n, 0.0);
        scratch.U3z.assign(n, 0.0);
        scratch.UMag.assign(n, 0.0);
        scratch.KF.assign(n, 0.0);
        scratch.Eps.assign(n, 0.0);
        scratch.TSeaLevel.assign(n, 0.0f);
        scratch.StormBaro.assign(n, 0.0f);
        scratch.DiffV.assign(n, 0.0f);
        scratch.DiffDiagV.assign(n, 0.0f);
        scratch.DiffDiagC.assign(n, 0.0f);

        return scratch;
    }

    void ComputeWindSpeeds(std::span<const float> east,
                           std::span<const float> north,
                           std::span<double> out_mag) noexcept
    {
        const size_t n = east.size();
        size_t i = 0;

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            const math::DoubleVector ue = math::DoubleVector::LoadFloat(east.data() + i);
            const math::DoubleVector un = math::DoubleVector::LoadFloat(north.data() + i);

            ue.MultiplyAdd(ue, un * un).Sqrt().Store(out_mag.data() + i);
        }

        for (; i < n; ++i)
        {
            out_mag[i] = std::hypot(static_cast<double>(east[i]), static_cast<double>(north[i]));
        }
    }

    void ComputeMonthlyBaroclinicIndex(const SphereMeshFV& mesh,
                                       const ClimateMask& mask,
                                       const StormGeometry& geom,
                                       const MoistureParams& mp,
                                       std::span<const float> temp_c,
                                       MoistureScratch& scratch) noexcept
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);

        if (mp.StormTrackScale <= 0.0)
        {
            std::ranges::fill(scratch.StormBaro, 0.0f);
            std::ranges::fill(scratch.DiffV, static_cast<float>(mp.DiffVapour));
            return;
        }

        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 vHalf = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 vQuarter = math::FloatVector8::Replicate(0.25f);
        const math::FloatVector8 vLapse = math::FloatVector8::Replicate(static_cast<float>(mp.LapseRateKPerKm));
        const double eadyScale = mp.EadyThermalWindCoeff / k_EadyRefGrowthRateS;
        const math::FloatVector8 vEadyScale = math::FloatVector8::Replicate(static_cast<float>(eadyScale));
        const math::FloatVector8 vBaseDiff = math::FloatVector8::Replicate(static_cast<float>(mp.DiffVapour));
        const math::FloatVector8 vStormDiff =
            math::FloatVector8::Replicate(static_cast<float>(mp.StormTrackScale * k_BaroDiffVapourM2S));

        const float* elevPtr = mask.ElevKm.data();
        const float* tempPtr = temp_c.data();
        float* tSlPtr = scratch.TSeaLevel.data();

        size_t i = 0;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 elevPosKm = math::FloatVector8::Load(elevPtr + i).Max(vZero);
            const math::FloatVector8 tempV = math::FloatVector8::Load(tempPtr + i);
            elevPosKm.MultiplyAdd(vLapse, tempV).Store(tSlPtr + i);
        }

        for (; i < n; ++i)
        {
            const double elevPosKm = std::max(0.0, static_cast<double>(elevPtr[i]));
            tSlPtr[i] = static_cast<float>(static_cast<double>(tempPtr[i]) + mp.LapseRateKPerKm * elevPosKm);
        }

        const float* rotPtr = geom.RotFactor.data();
        float* baroOut = scratch.StormBaro.data();
        float* diffOut = scratch.DiffV.data();

        i = 0;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 tSelf = math::FloatVector8::Load(tSlPtr + i);
            math::FloatVector8 gradSqSum = vZero;

            for (size_t e = 0; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const math::IntVector8 nb = math::IntVector8::Load(mesh.EdgeNbr[e].data() + i);
                const math::FloatVector8 tNb = math::FloatVector8::Gather(tSlPtr, nb);
                const math::FloatVector8 distM = math::FloatVector8::Load(mesh.EdgeDistM[e].data() + i).Max(vOne);
                const math::FloatVector8 dtDr = (tNb - tSelf) / distM;
                gradSqSum = dtDr.MultiplyAdd(dtDr, gradSqSum);
            }

            const math::FloatVector8 gradTMag = (vHalf * gradSqSum).Sqrt();
            const math::FloatVector8 sRaw = math::FloatVector8::Load(rotPtr + i) * vEadyScale * gradTMag;
            const math::FloatVector8 sBaro = sRaw / sRaw.MultiplyAdd(vQuarter, vOne);
            sBaro.Store(baroOut + i);
            sBaro.MultiplyAdd(vStormDiff, vBaseDiff).Store(diffOut + i);
        }

        for (; i < n; ++i)
        {
            const double tSelf = static_cast<double>(tSlPtr[i]);
            double gradSqSum = 0.0;

            for (size_t e = 0; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);
                const double distM = std::max(static_cast<double>(mesh.EdgeDistM[e][i]), 1.0);
                const double dtDr = (static_cast<double>(tSlPtr[nb]) - tSelf) / distM;
                gradSqSum += dtDr * dtDr;
            }

            const double gradTMag = std::sqrt(0.5 * gradSqSum);
            const double sRaw = static_cast<double>(rotPtr[i]) * eadyScale * gradTMag;
            const double sBaro = sRaw / (1.0 + 0.25 * sRaw);
            baroOut[i] = static_cast<float>(sBaro);
            diffOut[i] = static_cast<float>(mp.DiffVapour + mp.StormTrackScale * k_BaroDiffVapourM2S * sBaro);
        }
    }

    void AssembleDiffusionStencil(const SphereMeshFV& mesh,
                                  const MoistureParams& mp,
                                  MoistureScratch& scratch) noexcept
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const bool stormActive = mp.StormTrackScale > 0.0;
        const math::FloatVector8 vZero = math::FloatVector8::Zero();
        const math::FloatVector8 vTwo = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 vQuarter = math::FloatVector8::Replicate(0.25f);
        const math::FloatVector8 vBaseDiff = math::FloatVector8::Replicate(static_cast<float>(mp.DiffVapour));
        const float* diffVPtr = scratch.DiffV.data();
        float* diagVOut = scratch.DiffDiagV.data();
        float* diagCOut = scratch.DiffDiagC.data();
        Block2LinearSystem& sys = scratch.Sys;

        size_t i = 0;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 diffSelf = math::FloatVector8::Load(diffVPtr + i);
            math::FloatVector8 diagV = vZero;
            math::FloatVector8 diagC = vZero;

            for (size_t s = 0; s < static_cast<size_t>(k_LapStencil); ++s)
            {
                const math::FloatVector8 lapW = math::FloatVector8::Load(mesh.LapGeom[s].data() + i);
                math::FloatVector8 edgeDiffV = vBaseDiff;

                if (stormActive)
                {
                    const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[s].data() + i);
                    const math::FloatVector8 diffNb = math::FloatVector8::Gather(diffVPtr, nb);
                    const math::FloatVector8 diffSum = diffSelf + diffNb;
                    const math::VectorMask8 posMask = diffSum.CompareGreater(vZero);
                    const math::FloatVector8 safeSum = math::Select(posMask, vTwo, diffSum);
                    edgeDiffV = math::Select(posMask, vZero, (vTwo * diffSelf * diffNb) / safeSum);
                }

                const math::FloatVector8 wV = edgeDiffV * lapW;
                const math::FloatVector8 wC = vQuarter * wV;
                (vZero - wV).Store(sys.Off00[s].data() + i);
                (vZero - wC).Store(sys.Off11[s].data() + i);
                diagV = diagV + wV;
                diagC = diagC + wC;
            }

            diagV.Store(diagVOut + i);
            diagC.Store(diagCOut + i);
        }

        for (; i < n; ++i)
        {
            const double diffSelfV = static_cast<double>(diffVPtr[i]);
            double diagV = 0.0;
            double diagC = 0.0;

            for (size_t s = 0; s < static_cast<size_t>(k_LapStencil); ++s)
            {
                const double lapW = static_cast<double>(mesh.LapGeom[s][i]);
                double edgeDiffV = mp.DiffVapour;

                if (stormActive)
                {
                    const size_t nb = static_cast<size_t>(sys.Nbr[s][i]);
                    const double diffNbV = static_cast<double>(diffVPtr[nb]);
                    const double diffSum = diffSelfV + diffNbV;
                    edgeDiffV = (diffSum > 0.0) ? ((2.0 * diffSelfV * diffNbV) / diffSum) : 0.0;
                }

                const double wV = edgeDiffV * lapW;
                const double wC = 0.25 * wV;
                sys.Off00[s][i] = static_cast<float>(-wV);
                sys.Off11[s][i] = static_cast<float>(-wC);
                diagV += wV;
                diagC += wC;
            }

            diagVOut[i] = static_cast<float>(diagV);
            diagCOut[i] = static_cast<float>(diagC);
        }
    }

    double ComputeLandRecycling(double elev_km,
                                double t_surf_c,
                                double eps_max,
                                double scale_height_km) noexcept
    {
        const double tSpan = k_FreezeWarmC - k_FreezeColdC;
        const double tNorm = std::clamp((t_surf_c - k_FreezeColdC) / tSpan, 0.0, 1.0);
        const double smooth = tNorm * tNorm * (3.0 - 2.0 * tNorm);
        const double freezeScale = k_FreezeMinScale + (1.0 - k_FreezeMinScale) * smooth;
        const double elevPosKm = std::max(0.0, elev_km);
        const double safeScaleKm = std::max(scale_height_km, 0.1);

        return std::clamp(eps_max * std::exp(-elevPosKm / safeScaleKm) * freezeScale, 0.0, 0.95);
    }

    double ComputeDaylightFactor(double sin_lat, double obliq_rad, int32_t month_index) noexcept
    {
        // Month 0 is NH winter solstice (-90 deg from vernal equinox), matching Insolation.cpp.
        const double lambdaS = (2.0 * std::numbers::pi * static_cast<double>(month_index) / 12.0)
            - (90.0 * k_DegToRad);
        const double sinDecl = std::sin(obliq_rad) * std::sin(lambdaS);
        const double decl = std::asin(std::clamp(sinDecl, -1.0, 1.0));
        const double cosLat = std::sqrt(std::max(1.0 - sin_lat * sin_lat, 1e-8));
        const double cosH0 = std::clamp(-(sin_lat / cosLat) * std::tan(decl), -1.0, 1.0);

        return std::acos(cosH0) / (0.5 * std::numbers::pi);
    }

    double AssembleMoistureMonth(const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const GenotypeParams& params,
                                 const MoistureParams& mp,
                                 const StormGeometry& storm_geom,
                                 std::span<const float> temp_c,
                                 std::span<const float> wind_east,
                                 std::span<const float> wind_north,
                                 std::span<float> out_evap_ms,
                                 MoistureScratch& scratch) noexcept
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const bool hasLakes = !mask.FloodedLake.empty();
        const bool stormActive = mp.StormTrackScale > 0.0;

        ProjectTangentToCartesian(mesh, wind_east, wind_north, scratch.U3x, scratch.U3y, scratch.U3z);
        ComputeWindSpeeds(wind_east, wind_north, scratch.UMag);
        ComputeMonthlyBaroclinicIndex(mesh, mask, storm_geom, mp, temp_c, scratch);
        AssembleDiffusionStencil(mesh, mp, scratch);

        Block2LinearSystem& sys = scratch.Sys;
        double monthEvapSum = 0.0;

        for (size_t i = 0; i < n; ++i)
        {
            const double tSurfC = static_cast<double>(temp_c[i]);
            const double elevKm = static_cast<double>(mask.ElevKm[i]);
            const double elevPosM = std::max(0.0, elevKm) * 1000.0;
            const bool isOcean = (mask.ConnectedOcean[i] != 0u);
            const bool isLake = (hasLakes && mask.FloodedLake[i] != 0u);
            const bool isWater = isOcean || isLake;
            const double uMag = scratch.UMag[i];
            const double sBaro = static_cast<double>(scratch.StormBaro[i]);
            const double uStorm = stormActive ? (mp.StormTrackScale * k_BaroWindSpeedMS * sBaro) : 0.0;
            const double uEff = std::max(std::hypot(uMag, uStorm), k_MinWindReactionMS);
            const double kCBase = uEff / mp.CondensationLengthM;
            const double kF = uEff / mp.FalloutLengthM;
            const double beta = ComputeBeta(tSurfC, mp.Beta0);
            const double eps = isWater
                ? 0.0
                : ComputeLandRecycling(elevKm,
                                       tSurfC,
                                       params.LandRecyclingMax,
                                       params.RecycleScaleHeightKm);

            scratch.KF[i] = kF;
            scratch.Eps[i] = eps;

            double outFlux = 0.0;
            const double diffDiagV = static_cast<double>(scratch.DiffDiagV[i]);
            const double diffDiagC = static_cast<double>(scratch.DiffDiagC[i]);

            const math::Double3 dirI{ mesh.DirX[i], mesh.DirY[i], mesh.DirZ[i] };
            const math::Double3 velI{ scratch.U3x[i], scratch.U3y[i], scratch.U3z[i] };
            double oroUpdraftMS = 0.0;

            for (size_t e = 0; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const int32_t nbInt = mesh.EdgeNbr[e][i];
                const size_t nb = static_cast<size_t>(nbInt);
                const math::Double3 chord{ static_cast<double>(mesh.DirX[nb] - dirI.x),
                                           static_cast<double>(mesh.DirY[nb] - dirI.y),
                                           static_cast<double>(mesh.DirZ[nb] - dirI.z) };
                const double dLen = chord.Length();
                double uFace = 0.0;
                double edgeCoeff = 0.0;

                // Use the strictly antisymmetric chord direction so out-flux(i->nb) == -in-flux(nb<-i).
                if (dLen > 1e-12)
                {
                    const math::Double3 velNb{ scratch.U3x[nb], scratch.U3y[nb], scratch.U3z[nb] };
                    const math::Double3 velAvg = 0.5 * (velI + velNb);
                    uFace = velAvg.Dot(chord) / dLen;
                    edgeCoeff = uFace * static_cast<double>(mesh.EdgeLenM[e][i]) * mp.InvArea;
                }

                if (edgeCoeff > 0.0)
                {
                    outFlux += edgeCoeff;
                }
                else if (edgeCoeff < 0.0)
                {
                    if (stormActive && !isWater)
                    {
                        const double zNbM = std::max(0.0, static_cast<double>(mask.ElevKm[nb])) * 1000.0;

                        if (elevPosM > zNbM)
                        {
                            const double distM = std::max(static_cast<double>(mesh.EdgeDistM[e][i]), 1.0);
                            oroUpdraftMS += 0.5 * (-uFace) * ((elevPosM - zNbM) / distM);
                        }
                    }

                    const float coeffF = static_cast<float>(edgeCoeff);

                    for (size_t s = 0; s < static_cast<size_t>(k_LapStencil); ++s)
                    {
                        if (sys.Nbr[s][i] == nbInt)
                        {
                            sys.Off00[s][i] += coeffF;
                            sys.Off11[s][i] += coeffF;
                            break;
                        }
                    }
                }
            }

            double kC = kCBase;
            const double kReevap = kCBase * beta;

            if (stormActive && !isWater)
            {
                oroUpdraftMS += 0.5 * uStorm * static_cast<double>(storm_geom.ElevGradMag[i]);
                const double rawOro = oroUpdraftMS / k_RefOroVerticalMS;
                const double oroIndex = rawOro / (1.0 + 0.25 * rawOro);
                const double frontLift = k_BaroFrontCondCoeff * sBaro;
                const double oroLift = k_OroCondCoeff * oroIndex;
                kC = kCBase * (1.0 + mp.StormTrackScale * (frontLift + oroLift));
            }

            sys.D00[i] = static_cast<float>(outFlux + diffDiagV + kC);
            sys.D01[i] = static_cast<float>(-(kReevap + eps * kF));
            sys.D10[i] = static_cast<float>(-kC);
            sys.D11[i] = static_cast<float>(outFlux + diffDiagC + kReevap + kF);

            double evap = 0.0;

            if (isWater && tSurfC >= k_SeaIceFreezeC)
            {
                const double qSat = SaturationSpecificHumidity(tSurfC,
                                                               params.SurfacePressurePa,
                                                               mp.WaterAirMolarRatio);
                const double uEvap = std::max(std::hypot(uMag, 0.5 * uStorm), k_MinWindEvapMS);
                evap = mp.EvapPrefactor * uEvap * std::max(0.0, (1.0 - params.RelHumidity) * qSat);
            }

            scratch.Rhs0[i] = static_cast<float>(evap);
            scratch.Rhs1[i] = 0.0f;
            out_evap_ms[i] = static_cast<float>(evap);
            monthEvapSum += evap;
        }

        return monthEvapSum;
    }

    double RecordMoistureMonth(size_t cell_count,
                               const MoistureScratch& scratch,
                               std::span<float> out_precip_ms,
                               std::span<float> out_vapour_flux,
                               std::span<float> out_cloud_flux) noexcept
    {
        const math::DoubleVector zero = math::DoubleVector::Zero();
        const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
        math::DoubleVector netSum = zero;
        size_t i = 0;

        for (; i + k_DoubleLanes <= cell_count; i += k_DoubleLanes)
        {
            const math::DoubleVector wvPos = math::DoubleVector::Load(scratch.WV.data() + i).Max(zero);
            const math::DoubleVector wcPos = math::DoubleVector::Load(scratch.WC.data() + i).Max(zero);
            const math::DoubleVector kF = math::DoubleVector::Load(scratch.KF.data() + i);
            const math::DoubleVector uMag = math::DoubleVector::Load(scratch.UMag.data() + i);
            const math::DoubleVector eps = math::DoubleVector::Load(scratch.Eps.data() + i);
            const math::DoubleVector precip = kF * wcPos;

            precip.StoreFloat(out_precip_ms.data() + i);
            (uMag * wvPos).StoreFloat(out_vapour_flux.data() + i);
            (uMag * wcPos).StoreFloat(out_cloud_flux.data() + i);
            netSum = (one - eps).MultiplyAdd(precip, netSum);
        }

        std::array<double, k_DoubleLanes> lanes{};
        netSum.Store(lanes.data());
        double monthNetPrecipSum = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);

        for (; i < cell_count; ++i)
        {
            const double wvPos = std::max(0.0, scratch.WV[i]);
            const double wcPos = std::max(0.0, scratch.WC[i]);
            const double precip = scratch.KF[i] * wcPos;
            const double uMag = scratch.UMag[i];

            out_precip_ms[i] = static_cast<float>(precip);
            out_vapour_flux[i] = static_cast<float>(uMag * wvPos);
            out_cloud_flux[i] = static_cast<float>(uMag * wcPos);
            monthNetPrecipSum += (1.0 - scratch.Eps[i]) * precip;
        }

        return monthNetPrecipSum;
    }

    void ScaleMonthlyPrecipToYearly(std::span<const float> src_ms,
                                    double seconds_per_year,
                                    std::span<float> dst_myr) noexcept
    {
        const size_t n = src_ms.size();
        const math::FloatVector8 scale = math::FloatVector8::Replicate(static_cast<float>(seconds_per_year));
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            (math::FloatVector8::Load(src_ms.data() + i) * scale).Store(dst_myr.data() + i);
        }

        for (; i < n; ++i)
        {
            dst_myr[i] = static_cast<float>(static_cast<double>(src_ms[i]) * seconds_per_year);
        }
    }

    void ComputeDerivedIndices(const SphereMeshFV& mesh,
                               const ClimateMask& mask,
                               const ClimateStateM2& base_state,
                               const GenotypeParams& params,
                               const MoistureParams& mp,
                               MoistureState& io_moisture)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const size_t monthlySize = n * static_cast<size_t>(k_MonthCount);
        const double obliqRad = params.ObliquityDeg * k_DegToRad;

        io_moisture.PrecipAnnualMYr.assign(n, 0.0f);
        io_moisture.PrecipMonthlyMYr.resize(monthlySize);
        io_moisture.EvapAnnualMYr.assign(n, 0.0f);
        io_moisture.PetAnnualMYr.assign(n, 0.0f);
        io_moisture.FloodRainShare.assign(n, 0.25f);
        io_moisture.SeasonalityIndex.assign(n, 0.0f);
        io_moisture.AridityIndex.assign(n, 0.0f);

        ScaleMonthlyPrecipToYearly(io_moisture.PrecipMonthlyMS, mp.YearSeconds, io_moisture.PrecipMonthlyMYr);

        double sumPrecipAll = 0.0;
        double sumPrecipLand = 0.0;
        double sumWetShareLand = 0.0;
        int32_t landCount = 0;
        double sumEvapOcean = 0.0;
        int32_t oceanCount = 0;

        for (size_t i = 0; i < n; ++i)
        {
            std::array<double, k_MonthCount> pMonthMYr{};
            std::array<double, k_MonthCount> tMonthC{};
            double pAnnual = 0.0;
            double eAnnual = 0.0;
            double heatIndexI = 0.0;

            for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
            {
                const size_t idx = m * n + i;
                const double pM = static_cast<double>(io_moisture.PrecipMonthlyMS[idx]) * mp.MonthSeconds;
                pMonthMYr[m] = pM;
                pAnnual += pM;
                eAnnual += static_cast<double>(io_moisture.EvapMonthlyMS[idx]) * mp.MonthSeconds;

                const double tC = static_cast<double>(base_state.TempMonthlyC[idx]);
                tMonthC[m] = tC;

                if (tC > 0.0)
                {
                    heatIndexI += std::pow(tC / 5.0, 1.514);
                }
            }

            io_moisture.PrecipAnnualMYr[i] = static_cast<float>(pAnnual);
            io_moisture.EvapAnnualMYr[i] = static_cast<float>(eAnnual);

            double wetShare = 0.25;
            double siVal = 0.0;

            if (pAnnual > k_MinPrecipDenomMYr)
            {
                double max3Sum = 0.0;

                for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
                {
                    const double s3 = pMonthMYr[m]
                        + pMonthMYr[(m + 1u) % static_cast<size_t>(k_MonthCount)]
                        + pMonthMYr[(m + 2u) % static_cast<size_t>(k_MonthCount)];
                    max3Sum = std::max(max3Sum, s3);
                }

                wetShare = std::clamp(max3Sum / pAnnual, 0.25, 1.0);

                const double pBarMonth = pAnnual / 12.0;
                double absDevSum = 0.0;

                for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
                {
                    absDevSum += std::abs(pMonthMYr[m] - pBarMonth);
                }

                siVal = std::clamp(absDevSum / pAnnual, 0.0, 11.0 / 6.0);
            }

            io_moisture.FloodRainShare[i] = static_cast<float>(wetShare);
            io_moisture.SeasonalityIndex[i] = static_cast<float>(siVal);

            // Thornthwaite annual potential evapotranspiration (m/yr).
            double petAnnual = 0.0;

            if (heatIndexI > 0.0)
            {
                const double aExp = 6.75e-7 * heatIndexI * heatIndexI * heatIndexI
                    - 7.71e-5 * heatIndexI * heatIndexI
                    + 1.792e-2 * heatIndexI
                    + 0.49239;
                const double sinLat = static_cast<double>(mesh.SinLat[i]);

                for (int32_t m = 0; m < k_MonthCount; ++m)
                {
                    const double tC = tMonthC[static_cast<size_t>(m)];

                    if (tC <= 0.0)
                    {
                        continue;
                    }

                    const double dayFac = mp.LockedToStar
                        ? 1.0
                        : ComputeDaylightFactor(sinLat, obliqRad, m);
                    const double petMm = 16.0 * dayFac * std::pow((10.0 * tC) / heatIndexI, aExp);
                    petAnnual += petMm * 0.001;
                }
            }

            io_moisture.PetAnnualMYr[i] = static_cast<float>(petAnnual);
            io_moisture.AridityIndex[i] = static_cast<float>(pAnnual / std::max(petAnnual, k_MinPetMYr));

            sumPrecipAll += pAnnual;

            if (mask.ConnectedOcean[i] != 0u)
            {
                sumEvapOcean += eAnnual;
                ++oceanCount;
            }
            else
            {
                sumPrecipLand += pAnnual;
                sumWetShareLand += wetShare;
                ++landCount;
            }
        }

        io_moisture.PrecipMeanMYr = sumPrecipAll / static_cast<double>(n);
        io_moisture.PrecipLandMeanMYr = (landCount > 0)
            ? (sumPrecipLand / static_cast<double>(landCount))
            : 0.0;
        io_moisture.EvapOceanMeanMYr = (oceanCount > 0)
            ? (sumEvapOcean / static_cast<double>(oceanCount))
            : 0.0;
        io_moisture.WetShareLandMean = (landCount > 0)
            ? (sumWetShareLand / static_cast<double>(landCount))
            : 0.25;
    }
}
}
