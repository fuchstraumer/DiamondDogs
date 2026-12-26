#include "AtmosphereWinds.hpp"
#include "ClimateConstants.hpp"
#include "ClimateMath.hpp"
#include "SphereSolver.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_RadToDeg = 180.0 / std::numbers::pi;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr double k_HalfPi = 0.5 * std::numbers::pi;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_StefanBoltzmann = 5.670374419e-8;
    constexpr double k_KelvinOffset = 273.15;
    constexpr double k_TropopauseScaleFactor = 1.6;
    constexpr double k_NominalTauLw = 1.0;
    constexpr double k_DragOcean = 1.0e-3;
    constexpr double k_DragLand = 4.0e-3;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr double k_MgBaroclinicSpeedFactor = 0.35;
    constexpr double k_MinMgSpeedMS = 10.0;
    constexpr double k_MaxMgSpeedMS = 500.0;
    constexpr double k_MinTauDragS = 0.05 * k_SecondsPerDay;
    constexpr double k_MaxTauDragS = 30.0 * k_SecondsPerDay;
    constexpr double k_MinTauRadS = 0.25 * k_SecondsPerDay;
    constexpr double k_MaxTauRadS = 365.0 * k_SecondsPerDay;
    constexpr double k_MaxWindSpeedMS = 35.0;
    constexpr double k_MaxAnomSpeedMS = 18.0;
    constexpr double k_MseSoftScaleJPerKg = 1000.0;
    constexpr double k_MgRhsZeroTol = 1.0e-12;
    constexpr int32_t k_LonBins = 72;
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_LapStencil = 8;
    constexpr int32_t k_EdgeCount = 4;
    constexpr int32_t k_FloatLanes = 8;

    struct LonGrid
    {
        std::vector<int32_t> BinOfCell;
        std::vector<double> BinFracOfCell;
        std::vector<double> LatDegOfCell;
    };

    struct TangentGradient
    {
        double East;
        double North;
    };

    struct ItczSmoothing
    {
        double SigmaBins;
        int32_t Radius;
        double HadleyDeg;
    };

    struct ZonalMomentumProfile
    {
        std::vector<double> TauZonal;
        std::vector<double> VZonal;
        double HadleyDeg;
        double AscentLatDeg;
    };

    double SmoothStep(double edge0, double edge1, double x) noexcept;
    double LatitudeDeg(const SphereMeshFV& mesh, size_t cell) noexcept;
    LonGrid BuildLonGrid(const SphereMeshFV& mesh);
    ItczSmoothing BuildItczSmoothing(const GenotypeParams& params, double hadley_deg) noexcept;
    void BuildInitialRingTempC(const SphereMeshFV& mesh,
                               const ClimateConstants& pc,
                               std::vector<double>& out_ring_temp_c);
    ZonalMomentumProfile SolveRingZonalMomentum(const SphereMeshFV& mesh,
                                                const ClimateConstants& pc,
                                                std::span<const double> ring_temp_c,
                                                double hadley_wind_scale);
    double ComputeCarnotWindBoundMS(const ClimateConstants& pc, double max_temp_c) noexcept;
    void ScanMoistStaticEnergy(const SphereMeshFV& mesh,
                               const LonGrid& grid,
                               const ClimateConstants& pc,
                               std::span<const float> temp_c,
                               double rel_humidity,
                               std::vector<double>& out_ring_mean_t,
                               double& out_global_mean_t,
                               double& out_max_temp_c,
                               std::vector<double>& out_raw_itcz);
    void SmoothItczProfile(const ItczSmoothing& smoothing,
                           const std::vector<double>& raw_itcz,
                           std::vector<double>& out_smooth_itcz);
    double InterpolateItczDeg(const std::vector<double>& smooth_itcz, double bin_frac) noexcept;
    TangentGradient FitTangentGradientFloat(const SphereMeshFV& mesh,
                                            std::span<const float> field,
                                            size_t cell) noexcept;
    TangentGradient FitTangentGradientDouble(const SphereMeshFV& mesh,
                                             std::span<const double> field,
                                             size_t cell) noexcept;
    void BuildMatsunoGillSystem(const SphereMeshFV& mesh,
                                std::span<const uint8_t> connected_ocean,
                                const ClimateConstants& pc,
                                const MatsunoGillParams& mg,
                                ScalarLinearSystem& out_sys);
    double FillMatsunoGillRhsSlice(const SphereMeshFV& mesh,
                                   const LonGrid& grid,
                                   const ClimateConstants& pc,
                                   double global_mean_t,
                                   std::span<const float> temp_c,
                                   const std::vector<double>& ring_mean_t,
                                   const std::vector<double>& smooth_itcz,
                                   std::span<float> out_itcz_deg,
                                   std::span<float> out_rhs);
    void RecoverMatsunoGillAnomWind(const TangentGradient& grad_phi,
                                    double coriolis,
                                    double alpha,
                                    double max_speed,
                                    double& out_east,
                                    double& out_north) noexcept;
    void InvertStressToWind(double tau_x,
                            double tau_y,
                            double rho_cd,
                            double& out_east,
                            double& out_north) noexcept;
    void ComputeMonthlySurfaceWindAndStress(const SphereMeshFV& mesh,
                                            std::span<const uint8_t> connected_ocean,
                                            const ClimateConstants& pc,
                                            const MatsunoGillParams& mg,
                                            const ZonalMomentumProfile& zonal,
                                            std::span<const double> phi_geopotential,
                                            double carnot_cap_ms,
                                            std::span<float> out_pressure_pa,
                                            std::span<float> out_wind_east,
                                            std::span<float> out_wind_north,
                                            std::span<float> out_tau_east,
                                            std::span<float> out_tau_north);
    void AccumulateMonthlyMean(std::span<const float> month, std::span<float> out_annual) noexcept;
}

MatsunoGillParams ComputeMatsunoGillParams(const ClimateConstants& constants) noexcept
{
    const double cEff = std::clamp(k_MgBaroclinicSpeedFactor * constants.GravityWaveSpeedMS,
                                   k_MinMgSpeedMS,
                                   k_MaxMgSpeedMS);
    const double scaleH = std::max(constants.ScaleHeightM, 100.0);
    const double tauDragOcean = std::clamp(scaleH / (k_DragOcean * cEff), k_MinTauDragS, k_MaxTauDragS);
    const double tauDragLand = std::clamp(scaleH / (k_DragLand * cEff), k_MinTauDragS, k_MaxTauDragS);
    const double tauRad = std::clamp(constants.RadiativeTimescaleS, k_MinTauRadS, k_MaxTauRadS);

    return MatsunoGillParams
    {
        .CEffMS = cEff,
        .C2TauRadM2 = cEff * cEff * tauRad,
        .AlphaOceanS = 1.0 / tauDragOcean,
        .AlphaLandS = 1.0 / tauDragLand,
        .TauRadS = tauRad,
    };
}

double ComputeHadleyWidthDeg(double rotation_rate_rad_s) noexcept
{
    const double omega = std::max(std::abs(rotation_rate_rad_s), 1.0e-12);

    return std::min(30.0 * std::sqrt(k_EarthOmega / omega), 90.0);
}

double SolveHeldHouEq17SinLat(double thermal_rossby_rt) noexcept
{
    if (thermal_rossby_rt <= 1.0e-9)
    {
        return 0.0;
    }

    // Exact spherical equal-area Held & Hou (1980) Eq. 17:
    // f(y) = (1/3)*(4*R_t - 1)*y^3 - y^5 / (1 - y^2) - y + 0.5*ln((1 + y)/(1 - y)) = 0.
    // f(y) > 0 for small y > 0 and f(y) -> -inf as y -> 1-.
    double lo = 1.0e-5;
    double hi = 0.99999;

    for (int32_t iter = 0; iter < 32; ++iter)
    {
        const double mid = 0.5 * (lo + hi);
        const double m2 = mid * mid;
        const double m3 = m2 * mid;
        const double m5 = m3 * m2;
        const double val = ((4.0 * thermal_rossby_rt - 1.0) * m3) / 3.0
            - m5 / (1.0 - m2)
            - mid
            + 0.5 * std::log((1.0 + mid) / (1.0 - mid));

        if (val > 0.0)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }

    return 0.5 * (lo + hi);
}

double ComputeSupercriticalHadleyDeg(const ClimateConstants& constants,
                                     double delta_h,
                                     double delta_v,
                                     double ascent_lat_deg) noexcept
{
    const double omega = std::max(std::abs(constants.RotationRateRadS), 1.0e-12);
    const double omegaA = omega * std::max(constants.RadiusM, 1.0e3);
    const double gH = constants.GravityMS2 * (k_TropopauseScaleFactor * constants.ScaleHeightM);
    const double safeDeltaH = std::max(delta_h, 1.0e-4);
    const double safeDeltaV = std::max(delta_v, 1.0e-3);
    const double rt = (gH * safeDeltaH) / (omegaA * omegaA);
    const double yH = SolveHeldHouEq17SinLat(rt);
    const double thetaH = std::asin(std::clamp(yH, 0.0, 1.0));
    const double thetaBc = std::pow((gH * safeDeltaV) / (omegaA * omegaA), 0.25);
    const double phiSym = std::min(std::min(thetaH, thetaBc), k_HalfPi);
    const double phiEff = std::min(phiSym + 0.35 * std::abs(ascent_lat_deg * k_DegToRad), k_HalfPi);

    return phiEff * k_RadToDeg;
}

int32_t ComputeBandCount(double rotation_rate_rad_s) noexcept
{
    const double omega = std::max(std::abs(rotation_rate_rad_s), 1.0e-12);
    const double scaled = 3.0 * std::sqrt(omega / k_EarthOmega);

    return std::clamp(static_cast<int32_t>(std::llround(scaled)), 1, 9);
}

ClimateResult<WindState> ComputeInitialAnnualWinds(const SphereMeshFV& mesh,
                                                   const ClimateMask& mask,
                                                   const GenotypeParams& params)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (mesh.CellCount <= 0 || mask.ConnectedOcean.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const ClimateConstants pc = MakeClimateConstants(params);
    WindState out{};
    out.MonthCount = k_MonthCount;
    out.HadleyWidthDeg = ComputeHadleyWidthDeg(params.RotationRateRadS);
    out.HadleyAscentLatDeg = 0.0;
    out.BandCount = ComputeBandCount(params.RotationRateRadS);
    out.AnnualWindEast.assign(n, 0.0f);
    out.AnnualWindNorth.assign(n, 0.0f);
    out.AnnualSurfaceTauEast.assign(n, 0.0f);
    out.AnnualSurfaceTauNorth.assign(n, 0.0f);

    if (pc.Spin == SpinMode::LockedToStar)
    {
        return out;
    }

    std::vector<double> ringTempC;
    BuildInitialRingTempC(mesh, pc, ringTempC);
    const ZonalMomentumProfile zonal = SolveRingZonalMomentum(mesh, pc, ringTempC, params.HadleyWindScale);
    out.HadleyWidthDeg = zonal.HadleyDeg;
    out.HadleyAscentLatDeg = zonal.AscentLatDeg;

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        const double tauX = zonal.TauZonal[ring];
        const double vZon = zonal.VZonal[ring];
        const double cd = (mask.ConnectedOcean[i] != 0u) ? k_DragOcean : k_DragLand;
        const double rhoCd = pc.RhoAirKgM3 * cd;
        const double uGuess = (tauX >= 0.0 ? 1.0 : -1.0) * std::sqrt(std::abs(tauX) / std::max(rhoCd, 1.0e-12));
        const double vScaled = vZon * std::sqrt(k_DragOcean / cd);
        const double tauY = rhoCd * std::hypot(uGuess, vScaled) * vScaled;
        double ue = 0.0;
        double un = 0.0;

        InvertStressToWind(tauX, tauY, rhoCd, ue, un);
        out.AnnualWindEast[i] = static_cast<float>(ue);
        out.AnnualWindNorth[i] = static_cast<float>(un);
        out.AnnualSurfaceTauEast[i] = static_cast<float>(tauX);
        out.AnnualSurfaceTauNorth[i] = static_cast<float>(tauY);
    }

    return out;
}

ClimateResult<WindState> ComputeMonthlyWinds(const SphereMeshFV& mesh,
                                             const ClimateMask& mask,
                                             std::span<const float> temp_monthly_c,
                                             const GenotypeParams& params,
                                             const SolverParams& solver_params)
{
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

    if (mesh.CellCount <= 0 || mask.ConnectedOcean.size() != n || temp_monthly_c.size() != monthStride)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const bool fastMode = (params.Fidelity == FidelityTier::Fast);
    const size_t monthLimit = fastMode ? 1u : static_cast<size_t>(k_MonthCount);

    const ClimateConstants pc = MakeClimateConstants(params);
    const MatsunoGillParams mg = ComputeMatsunoGillParams(pc);
    WindState out{};
    out.MonthCount = k_MonthCount;
    out.HadleyWidthDeg = ComputeHadleyWidthDeg(params.RotationRateRadS);
    out.HadleyAscentLatDeg = 0.0;
    out.BandCount = ComputeBandCount(params.RotationRateRadS);
    out.ItczLatDeg.assign(monthStride, 0.0f);
    out.PressurePa.assign(monthStride, 0.0f);
    out.WindEast.assign(monthStride, 0.0f);
    out.WindNorth.assign(monthStride, 0.0f);
    out.AnnualWindEast.assign(n, 0.0f);
    out.AnnualWindNorth.assign(n, 0.0f);
    out.AnnualSurfaceTauEast.assign(n, 0.0f);
    out.AnnualSurfaceTauNorth.assign(n, 0.0f);

    const LonGrid grid = BuildLonGrid(mesh);
    const ItczSmoothing smoothing = BuildItczSmoothing(params, out.HadleyWidthDeg);

    // Assemble the collapsed 1-scalar Matsuno-Gill operator and build its MG hierarchy ONCE per planet.
    ScalarLinearSystem mgSys{};
    BuildMatsunoGillSystem(mesh, mask.ConnectedOcean, pc, mg, mgSys);

    SolverParams mgSolverParams = solver_params;
    mgSolverParams.RelativeTolerance = std::min(solver_params.RelativeTolerance, 1.0e-6);
    mgSolverParams.MaxIterations = std::max(solver_params.MaxIterations, 100);
    mgSolverParams.UseWCycle = true;
    mgSolverParams.Label = "matsuno_gill";

    const ScalarMgHierarchy mgHierarchy = BuildScalarMgHierarchy(mgSys, mgSolverParams);
    ScalarSolverWorkspace mgWorkspace{};

    std::vector<double> ringMeanT(static_cast<size_t>(mesh.RingCount));
    std::vector<double> rawItcz(static_cast<size_t>(k_LonBins));
    std::vector<double> smoothItcz(static_cast<size_t>(k_LonBins));
    std::vector<float> mgRhs(n, 0.0f);
    std::vector<double> phiX(n, 0.0);
    std::vector<float> monthTauEast(n, 0.0f);
    std::vector<float> monthTauNorth(n, 0.0f);
    double hadleySumDeg = 0.0;
    double ascentMaxAbsDeg = 0.0;

    for (size_t m = 0u; m < monthLimit; ++m)
    {
        const size_t base = m * n;
        const std::span<const float> tempSlice = temp_monthly_c.subspan(base, n);
        const std::span<float> itczSlice(out.ItczLatDeg.data() + base, n);
        const std::span<float> pSlice(out.PressurePa.data() + base, n);
        const std::span<float> ueSlice(out.WindEast.data() + base, n);
        const std::span<float> unSlice(out.WindNorth.data() + base, n);
        double globalMeanT = 0.0;
        double maxTempC = 0.0;

        ScanMoistStaticEnergy(mesh,
                              grid,
                              pc,
                              tempSlice,
                              params.RelHumidity,
                              ringMeanT,
                              globalMeanT,
                              maxTempC,
                              rawItcz);
        SmoothItczProfile(smoothing, rawItcz, smoothItcz);
        const double maxAbsRhs = FillMatsunoGillRhsSlice(mesh,
                                                         grid,
                                                         pc,
                                                         globalMeanT,
                                                         tempSlice,
                                                         ringMeanT,
                                                         smoothItcz,
                                                         itczSlice,
                                                         mgRhs);

        if (maxAbsRhs > k_MgRhsZeroTol)
        {
            SolveStats stats{};

            if (mgSolverParams.Backend != nullptr && mgSolverParams.Backend->SolveScalar != nullptr)
            {
                const bool reuse = (m > 0u);
                mgSolverParams.Backend->SolveScalar(mgSolverParams.Backend->UserData,
                                                    mgSys,
                                                    mgRhs,
                                                    phiX,
                                                    mgSolverParams,
                                                    reuse,
                                                    stats);
            }
            else
            {
                stats = SolveScalarWithHierarchy(mgHierarchy, mgRhs, phiX, mgSolverParams, mgWorkspace);
            }

            if (stats.Status != ClimateError::Success)
            {
                return std::unexpected(stats.Status);
            }
        }
        else
        {
            std::ranges::fill(phiX, 0.0);
        }

        ZonalMomentumProfile zonal{};

        if (pc.Spin != SpinMode::LockedToStar)
        {
            zonal = SolveRingZonalMomentum(mesh, pc, ringMeanT, params.HadleyWindScale);
            hadleySumDeg += zonal.HadleyDeg;
            ascentMaxAbsDeg = std::max(ascentMaxAbsDeg, std::abs(zonal.AscentLatDeg));
        }
        else
        {
            zonal.TauZonal.assign(static_cast<size_t>(mesh.RingCount), 0.0);
            zonal.VZonal.assign(static_cast<size_t>(mesh.RingCount), 0.0);
            zonal.HadleyDeg = out.HadleyWidthDeg;
            zonal.AscentLatDeg = 0.0;
        }

        const double carnotCapMS = (pc.Spin == SpinMode::LockedToStar)
            ? ComputeCarnotWindBoundMS(pc, maxTempC)
            : k_MaxAnomSpeedMS;

        ComputeMonthlySurfaceWindAndStress(mesh,
                                           mask.ConnectedOcean,
                                           pc,
                                           mg,
                                           zonal,
                                           phiX,
                                           carnotCapMS,
                                           pSlice,
                                           ueSlice,
                                           unSlice,
                                           monthTauEast,
                                           monthTauNorth);

        if (fastMode)
        {
            std::ranges::copy(ueSlice, out.AnnualWindEast.begin());
            std::ranges::copy(unSlice, out.AnnualWindNorth.begin());
            std::ranges::copy(monthTauEast, out.AnnualSurfaceTauEast.begin());
            std::ranges::copy(monthTauNorth, out.AnnualSurfaceTauNorth.begin());
        }
        else
        {
            AccumulateMonthlyMean(ueSlice, out.AnnualWindEast);
            AccumulateMonthlyMean(unSlice, out.AnnualWindNorth);
            AccumulateMonthlyMean(monthTauEast, out.AnnualSurfaceTauEast);
            AccumulateMonthlyMean(monthTauNorth, out.AnnualSurfaceTauNorth);
        }
    }

    if (fastMode)
    {
        const std::span<const float> itcz0(out.ItczLatDeg.data(), n);
        const std::span<const float> p0(out.PressurePa.data(), n);
        const std::span<const float> ue0(out.WindEast.data(), n);
        const std::span<const float> un0(out.WindNorth.data(), n);

        for (size_t m = 1u; m < static_cast<size_t>(k_MonthCount); ++m)
        {
            const std::ptrdiff_t off = static_cast<std::ptrdiff_t>(m * n);
            std::ranges::copy(itcz0, out.ItczLatDeg.begin() + off);
            std::ranges::copy(p0, out.PressurePa.begin() + off);
            std::ranges::copy(ue0, out.WindEast.begin() + off);
            std::ranges::copy(un0, out.WindNorth.begin() + off);
        }
    }

    if (pc.Spin != SpinMode::LockedToStar)
    {
        out.HadleyWidthDeg = hadleySumDeg / static_cast<double>(monthLimit);
        out.HadleyAscentLatDeg = ascentMaxAbsDeg;
    }

    return out;
}

ClimateResult<WindState> ComputeMonthlyWinds(const SphereMeshFV& mesh,
                                             const ClimateMask& mask,
                                             std::span<const float> temp_monthly_c,
                                             const GenotypeParams& params)
{
    SolverParams defaultSolver{};
    defaultSolver.RelativeTolerance = 1.0e-6;
    defaultSolver.MaxIterations = 100;

    return ComputeMonthlyWinds(mesh, mask, temp_monthly_c, params, defaultSolver);
}

HeatWind ComputeHeatWind(const SphereMeshFV& mesh,
                         std::span<const uint8_t> connected_ocean,
                         const WindState& winds,
                         const ClimateConstants& constants)
{
    // Pure zonal wind (u_ring_mean(lat), 0) is strictly divergence-free on the sphere and must be preserved
    // without introducing spurious meridional divergence at slow rotation. Apply geostrophic projection only
    // to the non-zonal anomaly (u - u_ring_mean, v - v_ring_mean).
    const size_t n = winds.AnnualWindEast.size();
    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    const MatsunoGillParams mg = ComputeMatsunoGillParams(constants);
    HeatWind out{};
    out.East.resize(n);
    out.North.resize(n);

    std::vector<double> ringMeanEast(ringCount, 0.0);
    std::vector<double> ringMeanNorth(ringCount, 0.0);
    std::vector<double> ringOceanEqEast(ringCount, 0.0);
    std::vector<double> ringOceanEqNorth(ringCount, 0.0);
    const double landDragRatioSqrt = std::sqrt(k_DragLand / k_DragOcean);

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        const double ue = static_cast<double>(winds.AnnualWindEast[i]);
        const double un = static_cast<double>(winds.AnnualWindNorth[i]);
        const double dragW = (connected_ocean[i] != 0u) ? 1.0 : landDragRatioSqrt;

        ringMeanEast[ring] += ue;
        ringMeanNorth[ring] += un;
        ringOceanEqEast[ring] += ue * dragW;
        ringOceanEqNorth[ring] += un * dragW;
    }

    for (size_t r = 0u; r < ringCount; ++r)
    {
        const double invCnt = 1.0 / static_cast<double>(std::max(1, mesh.RingCellCount[r]));
        ringMeanEast[r] *= invCnt;
        ringMeanNorth[r] *= invCnt;
        ringOceanEqEast[r] *= invCnt;
        ringOceanEqNorth[r] *= invCnt;
    }

    std::vector<float> zonalEastCell(n, 0.0f);
    std::vector<float> expectedEastCell(n, 0.0f);
    std::vector<float> expectedNorthCell(n, 0.0f);

    for (size_t i = 0u; i < n; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        const double invDragW = (connected_ocean[i] != 0u) ? 1.0 : (1.0 / landDragRatioSqrt);
        zonalEastCell[i] = static_cast<float>(ringMeanEast[ring]);
        expectedEastCell[i] = static_cast<float>(ringOceanEqEast[ring] * invDragW);
        expectedNorthCell[i] = static_cast<float>(ringOceanEqNorth[ring] * invDragW);
    }

    const math::FloatVector8 twoOmega =
        math::FloatVector8::Replicate(static_cast<float>(2.0 * constants.RotationRateRadS));
    const math::FloatVector8 alphaOcean = math::FloatVector8::Replicate(static_cast<float>(mg.AlphaOceanS));
    const math::FloatVector8 alphaLand = math::FloatVector8::Replicate(static_cast<float>(mg.AlphaLandS));

    for (size_t i = 0u; i < n; i += static_cast<size_t>(k_FloatLanes))
    {
        const math::VectorMask8 ocean = math::VectorMask8::LoadBytes(connected_ocean.data() + i);
        const math::FloatVector8 friction = math::Select(ocean, alphaLand, alphaOcean);
        const math::FloatVector8 coriolis = twoOmega * math::FloatVector8::Load(mesh.SinLat.data() + i);
        const math::FloatVector8 zonalE = math::FloatVector8::Load(zonalEastCell.data() + i);
        const math::FloatVector8 anomE = math::FloatVector8::Load(winds.AnnualWindEast.data() + i)
            - math::FloatVector8::Load(expectedEastCell.data() + i);
        const math::FloatVector8 anomN = math::FloatVector8::Load(winds.AnnualWindNorth.data() + i)
            - math::FloatVector8::Load(expectedNorthCell.data() + i);
        const math::FloatVector8 scale = coriolis / (friction * friction + coriolis * coriolis);

        (zonalE + scale * (coriolis * anomE + friction * anomN)).Store(out.East.data() + i);
        (scale * (coriolis * anomN - friction * anomE)).Store(out.North.data() + i);
    }

    return out;
}

namespace
{
    double SmoothStep(double edge0, double edge1, double x) noexcept
    {
        const double denom = edge1 - edge0;

        if (std::abs(denom) <= 1.0e-12)
        {
            return (x >= edge1) ? 1.0 : 0.0;
        }

        const double t = std::clamp((x - edge0) / denom, 0.0, 1.0);

        return t * t * (3.0 - 2.0 * t);
    }

    double LatitudeDeg(const SphereMeshFV& mesh, size_t cell) noexcept
    {
        const double sinLat = std::clamp(static_cast<double>(mesh.SinLat[cell]), -1.0, 1.0);

        return std::asin(sinLat) * k_RadToDeg;
    }

    LonGrid BuildLonGrid(const SphereMeshFV& mesh)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        LonGrid grid{};
        grid.BinOfCell.assign(n, 0);
        grid.BinFracOfCell.assign(n, 0.0);
        grid.LatDegOfCell.assign(n, 0.0);

        for (size_t i = 0u; i < n; ++i)
        {
            double lon = std::atan2(static_cast<double>(mesh.DirY[i]), static_cast<double>(mesh.DirX[i]));

            if (lon < 0.0)
            {
                lon += 2.0 * std::numbers::pi;
            }

            const double binFloat = (lon / (2.0 * std::numbers::pi)) * static_cast<double>(k_LonBins);
            grid.BinOfCell[i] = std::clamp(static_cast<int32_t>(std::floor(binFloat)), 0, k_LonBins - 1);
            grid.BinFracOfCell[i] = binFloat - 0.5;
            grid.LatDegOfCell[i] = LatitudeDeg(mesh, i);
        }

        return grid;
    }

    ItczSmoothing BuildItczSmoothing(const GenotypeParams& params, double hadley_deg) noexcept
    {
        // The ITCZ longitude profile is smoothed with a ~2500 km Gaussian to avoid sharp meridian jumps.
        const double binWidthKm = (2.0 * std::numbers::pi * params.RadiusKm) / static_cast<double>(k_LonBins);
        const double sigmaBins = std::max(2500.0 / std::max(binWidthKm, 1.0), 1.0);
        const int32_t radius = std::min(static_cast<int32_t>(std::ceil(3.0 * sigmaBins)), k_LonBins / 2);

        return ItczSmoothing{ sigmaBins, radius, hadley_deg };
    }

    void BuildInitialRingTempC(const SphereMeshFV& mesh,
                               const ClimateConstants& pc,
                               std::vector<double>& out_ring_temp_c)
    {
        const size_t ringCount = static_cast<size_t>(mesh.RingCount);
        out_ring_temp_c.assign(ringCount, pc.ReferenceTempK - k_KelvinOffset);

        const double cosEps = std::cos(pc.ObliquityDeg * k_DegToRad);
        const double p2Obliq = 0.5 * (3.0 * cosEps * cosEps - 1.0);
        const double deltaT = 0.14 * pc.ReferenceTempK * p2Obliq;

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double sinLat = static_cast<double>(mesh.RingSinLat[r]);
            const double p2Lat = 0.5 * (3.0 * sinLat * sinLat - 1.0);
            out_ring_temp_c[r] = (pc.ReferenceTempK - k_KelvinOffset) - deltaT * p2Lat;
        }
    }

    ZonalMomentumProfile SolveRingZonalMomentum(const SphereMeshFV& mesh,
                                                const ClimateConstants& pc,
                                                std::span<const double> ring_temp_c,
                                                double hadley_wind_scale)
    {
        const int32_t ringCountI = mesh.RingCount;
        const size_t ringCount = static_cast<size_t>(ringCountI);
        ZonalMomentumProfile out{};
        out.TauZonal.assign(ringCount, 0.0);
        out.VZonal.assign(ringCount, 0.0);
        out.HadleyDeg = ComputeHadleyWidthDeg(pc.RotationRateRadS);
        out.AscentLatDeg = 0.0;

        if (ringCount < 3u)
        {
            return out;
        }

        std::vector<double> theta(ringCount, 0.0);
        std::vector<double> cosLat(ringCount, 0.0);
        std::vector<double> tempK(ringCount, pc.ReferenceTempK);
        std::vector<double> mse(ringCount, 0.0);
        double weightedTempSum = 0.0;
        double minTempK = 1.0e30;
        double maxTempK = -1.0e30;
        double maxMse = -1.0e30;

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double sLat = std::clamp(static_cast<double>(mesh.RingSinLat[r]), -1.0, 1.0);
            theta[r] = std::asin(sLat);
            cosLat[r] = std::sqrt(std::max(1.0 - sLat * sLat, 0.0));
            const double tC = ring_temp_c[r];
            const double tK = std::max(tC + k_KelvinOffset, 100.0);
            tempK[r] = tK;

            const double weight = static_cast<double>(mesh.RingCellCount[r]);
            weightedTempSum += weight * tK;
            minTempK = std::min(minTempK, tK);
            maxTempK = std::max(maxTempK, tK);

            const double qSat = SaturationSpecificHumidity(tC, pc.SurfacePressurePa, pc.WaterAirMolarRatio);
            mse[r] = pc.SpecificHeatCp * tK + k_Lv * pc.RelHumidity * qSat;
            maxMse = std::max(maxMse, mse[r]);
        }

        const double totalCells = static_cast<double>(std::max(1, mesh.CellCount));
        const double tMeanK = std::max(weightedTempSum / totalCells, 120.0);
        const double deltaH = std::clamp((maxTempK - minTempK) / tMeanK, 0.02, 0.60);
        const double dryLapseKPerM = pc.DryLapseRateKPerKm * 1.0e-3;
        const double moistLapseKPerM = pc.LapseRateKPerKm * 1.0e-3;
        const double deltaV = std::clamp(((dryLapseKPerM - moistLapseKPerM) * pc.ScaleHeightM) / tMeanK,
                                         0.04,
                                         0.35);

        // Smooth softmax MSE ascent latitude (avoids discontinuous argmax jumps).
        double mseLatNum = 0.0;
        double mseLatDen = 0.0;

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double delta = (mse[r] - maxMse) / k_MseSoftScaleJPerKg;

            if (delta < -30.0)
            {
                continue;
            }

            const double w = static_cast<double>(mesh.RingCellCount[r]) * std::exp(delta);
            mseLatNum += w * theta[r];
            mseLatDen += w;
        }

        const double phiMse = (mseLatDen > 0.0) ? (mseLatNum / mseLatDen) : 0.0;

        // Ring widths dtheta[r] > 0 and meridional temperature gradient dT/dtheta (theta decreases with r).
        std::vector<double> dtheta(ringCount, 0.0);
        std::vector<double> dTdTheta(ringCount, 0.0);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double northEdge = (r == 0u) ? k_HalfPi : 0.5 * (theta[r - 1u] + theta[r]);
            const double southEdge = (r + 1u == ringCount) ? -k_HalfPi : 0.5 * (theta[r] + theta[r + 1u]);
            dtheta[r] = std::max(northEdge - southEdge, 1.0e-6);

            if (r == 0u)
            {
                dTdTheta[r] = (tempK[0] - tempK[1]) / std::max(theta[0] - theta[1], 1.0e-6);
            }
            else if (r + 1u == ringCount)
            {
                dTdTheta[r] = (tempK[r - 1u] - tempK[r]) / std::max(theta[r - 1u] - theta[r], 1.0e-6);
            }
            else
            {
                dTdTheta[r] = (tempK[r - 1u] - tempK[r + 1u]) / std::max(theta[r - 1u] - theta[r + 1u], 1.0e-6);
            }
        }

        // Held-Hou Eq. 17 + Held (2000) theta_BC + smooth Hill-Bordoni-Mitchell (2019) Eq. 5 supercriticality.
        const double omega = std::max(std::abs(pc.RotationRateRadS), 1.0e-12);
        const double omegaA = omega * std::max(pc.RadiusM, 1.0e3);
        const double hTrop = k_TropopauseScaleFactor * pc.ScaleHeightM;
        const double gH = pc.GravityMS2 * hTrop;
        const double rt = (gH * deltaH) / (omegaA * omegaA);
        const double yH = SolveHeldHouEq17SinLat(rt);
        const double thetaH = std::asin(std::clamp(yH, 0.0, 1.0));
        const double thetaBc = std::pow((gH * deltaV) / (omegaA * omegaA), 0.25);
        const double phiSym = std::min(std::min(thetaH, thetaBc), k_HalfPi);

        // Smooth supercritical half-width from HBM19 Eq. 5 (C_ph92 < 0).
        std::vector<double> gPhi(ringCount, 0.0);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double sLat = static_cast<double>(mesh.RingSinLat[r]);
            const double c3 = cosLat[r] * cosLat[r] * cosLat[r];
            const double safeSin = (sLat >= 0.0) ? std::max(sLat, 0.08) : std::min(sLat, -0.08);
            gPhi[r] = (c3 / safeSin) * dTdTheta[r];
        }

        const double cScale = 0.25 * omegaA * omegaA + 1.0;
        double superWidthRad = 0.0;

        for (size_t r = 1u; r + 1u < ringCount; ++r)
        {
            const double sLat = static_cast<double>(mesh.RingSinLat[r]);

            if (std::abs(sLat) <= 0.08)
            {
                continue;
            }

            const double c3 = cosLat[r] * cosLat[r] * cosLat[r];
            const double dgDtheta = (gPhi[r - 1u] - gPhi[r + 1u]) / std::max(theta[r - 1u] - theta[r + 1u], 1.0e-6);
            const double cPh92 = 4.0 * omegaA * omegaA * c3 * sLat + (gH / tMeanK) * dgDtheta;
            const double superW = SmoothStep(0.0, 1.0, -cPh92 / cScale);
            superWidthRad += 0.5 * superW * dtheta[r];
        }

        const double phiCap = std::max(std::min(phiSym, 1.01), std::min(phiSym * 0.85, 1.45));
        const double ascentRatio = phiMse / std::max(phiCap, 0.05);
        const double r2 = ascentRatio * ascentRatio;
        const double phiA = phiMse / std::pow(1.0 + r2 * r2, 0.25);
        const double phiSuper = std::min(superWidthRad, k_HalfPi);
        const double phiBase = std::max(phiSym, 0.5 * (phiSym + std::min(phiSuper, phiSym * 1.35)));
        const double phiH = std::min(phiBase + 0.35 * std::abs(phiA), k_HalfPi);

        out.HadleyDeg = phiH * k_RadToDeg;
        out.AscentLatDeg = phiA * k_RadToDeg;

        // Multi-jet scaling from a / L_{d,i} (smooth floor of 1 jet/hemisphere at Earth and slow rotation).
        const double cDeform = std::sqrt(std::max(gH * deltaV, 1.0));
        const double lDeformMid = cDeform / (std::numbers::sqrt2 * omega);
        const double aOverLd = pc.RadiusM / std::max(lDeformMid, 1.0e3);
        const double nJets = std::clamp(1.0 + 0.30 * std::max(aOverLd - 7.0, 0.0), 1.0, 5.0);
        const double jetBlend = SmoothStep(1.05, 1.60, nJets);
        const double thetaE = std::clamp(1.8 * lDeformMid / std::max(pc.RadiusM, 1.0e3), 0.14, 0.65);

        // Baroclinic stirring S_m(r) proportional to Eady growth rate using |dT/dtheta|.
        const double eddyMixLenM = std::min(thetaE, 0.30) * pc.RadiusM;
        const double uEddyCap = std::min(18.0, 0.06 * omegaA);
        std::vector<double> stir(ringCount, 0.0);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double sigmaEady = (pc.EadyThermalWindCoeff / std::max(pc.RadiusM, 1.0e3)) * std::abs(dTdTheta[r]);
            const double uEddy = std::min(sigmaEady * eddyMixLenM, uEddyCap);
            const double distFromAscent = std::abs(theta[r] - phiA);
            const double bcOnset = SmoothStep(0.35 * phiH, 0.95 * phiH, distFromAscent);
            const double coriolisFactor = SmoothStep(0.0, 0.35, std::abs(static_cast<double>(mesh.RingSinLat[r])));
            const double jetSpan = std::max(k_HalfPi - 0.5 * phiH, 0.2);
            const double jetPhase = std::numbers::pi * nJets * std::max(std::abs(theta[r]) - 0.5 * phiH, 0.0) / jetSpan;
            const double cosJet = std::cos(jetPhase);
            const double jetMod = (1.0 - jetBlend) + jetBlend * (0.35 + 0.65 * cosJet * cosJet);
            const double tauEddyScale = pc.RhoAirKgM3 * k_DragOcean * uEddy * uEddy;

            stir[r] = tauEddyScale * bcOnset * coriolisFactor * jetMod * cosLat[r];
        }

        // O(R) two-pass normalized screened Rossby-wave momentum radiation (exact pole BCs).
        std::vector<double> eNorth(ringCount + 1u, 0.0);
        std::vector<double> eSouth(ringCount + 1u, 0.0);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double decay = std::exp(-dtheta[r] / thetaE);
            eNorth[r + 1u] = eNorth[r] * decay + stir[r] * (1.0 - decay);
        }

        for (size_t r = ringCount; r-- > 0u;)
        {
            const double decay = std::exp(-dtheta[r] / thetaE);
            eSouth[r] = eSouth[r + 1u] * decay + stir[r] * (1.0 - decay);
        }

        // Hadley overturning angular momentum flux M_MMC (weakens smoothly under reversed T_pole > T_eq).
        double tAscentSum = 0.0;
        double tAscentW = 0.0;
        double tEdgeSum = 0.0;
        double tEdgeW = 0.0;

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double dist = std::abs(theta[r] - phiA);
            const double wA = std::exp(-0.5 * (dist / 0.18) * (dist / 0.18));
            const double dEdge = (dist - phiH) / 0.22;
            const double wE = std::exp(-0.5 * dEdge * dEdge);

            tAscentSum += wA * tempK[r];
            tAscentW += wA;
            tEdgeSum += wE * tempK[r];
            tEdgeW += wE;
        }

        const double tAscent = (tAscentW > 0.0) ? (tAscentSum / tAscentW) : tMeanK;
        const double tEdge = (tEdgeW > 0.0) ? (tEdgeSum / tEdgeW) : tMeanK;
        const double directFactor = 0.20 + 0.80 * SmoothStep(-5.0, 15.0, tAscent - tEdge);
        const double windScale = std::clamp(hadley_wind_scale, 0.1, 3.0);
        const double uMmcCap = std::min(7.5, 0.03 * omegaA);
        const double uMmc = std::min((0.18 * rt * omegaA) / std::max(std::sin(phiH), 0.25), uMmcCap)
            * directFactor * windScale;
        const double mmcAmp = pc.RhoAirKgM3 * k_DragOcean * uMmc * uMmc * std::min(std::max(phiH, 0.15), 0.70);

        // Single total angular momentum flux M_tot[f] on faces 0..R with exact M_tot[0] = M_tot[R] = 0.
        std::vector<double> mTot(ringCount + 1u, 0.0);

        for (size_t f = 1u; f < ringCount; ++f)
        {
            const double thetaF = 0.5 * (theta[f - 1u] + theta[f]);
            const double cosF = std::cos(thetaF);
            const double cos2 = cosF * cosF;
            const double mEddyPhys = 0.38 * cos2 * (eNorth[f] - eSouth[f]);
            const double s = (thetaF - phiA) / std::max(phiH, 0.12);
            const double oneMinusS2 = (std::abs(s) < 1.0) ? (1.0 - s * s) : 0.0;
            const double hBump = (std::abs(s) < 1.0) ? (s * oneMinusS2 * oneMinusS2) : 0.0;
            const double mMmcPhys = (cos2 * cosF) * mmcAmp * hBump;

            mTot[f] = 0.5 * totalCells * (mEddyPhys + mMmcPhys);
        }

        // Conservative finite-volume surface stress: n_r * cos(theta_r) * tau_x(r) = M_tot[r+1] - M_tot[r].
        const double vAmp = 0.80 * std::max(uMmc, 1.0 * windScale);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const double denom = std::max(static_cast<double>(mesh.RingCellCount[r]) * cosLat[r], 1.0e-6);
            out.TauZonal[r] = (mTot[r + 1u] - mTot[r]) / denom;

            const double rel = theta[r] - phiA;
            const double absRel = std::abs(rel);
            const double safePhiH = std::max(phiH, 0.12);
            double vVal = 0.0;

            if (absRel < safePhiH)
            {
                vVal = -vAmp * std::sin((std::numbers::pi * rel) / safePhiH) * cosLat[r];
            }
            else if (absRel < 2.0 * safePhiH)
            {
                const double signRel = (rel >= 0.0) ? 1.0 : -1.0;
                vVal = 0.35 * vAmp * std::sin((std::numbers::pi * (absRel - safePhiH)) / safePhiH)
                    * signRel * cosLat[r];
            }

            out.VZonal[r] = vVal;
        }

        return out;
    }

    double ComputeCarnotWindBoundMS(const ClimateConstants& pc, double max_temp_c) noexcept
    {
        // Koll & Abbot (2016) Eq. 12: U_s = [(T_d - T_eq)*(1 - exp(-tau_LW))*(2*R_d*sigma*T_eq^4)/(C_d*p_s)]^(1/3).
        const double tEq = std::max(pc.ReferenceTempK, 120.0);
        const double tDayside = std::max(max_temp_c + k_KelvinOffset, tEq + 1.0);
        const double tEq4 = (tEq * tEq) * (tEq * tEq);
        const double emFactor = 1.0 - std::exp(-k_NominalTauLw);
        const double num = (tDayside - tEq) * emFactor * (2.0 * pc.GasConstantRd * k_StefanBoltzmann * tEq4);
        const double den = std::max(k_DragOcean * pc.SurfacePressurePa, 1.0e-6);

        return std::clamp(std::cbrt(std::max(num / den, 0.0)), 2.0, k_MaxWindSpeedMS);
    }

    void ScanMoistStaticEnergy(const SphereMeshFV& mesh,
                               const LonGrid& grid,
                               const ClimateConstants& pc,
                               std::span<const float> temp_c,
                               double rel_humidity,
                               std::vector<double>& out_ring_mean_t,
                               double& out_global_mean_t,
                               double& out_max_temp_c,
                               std::vector<double>& out_raw_itcz)
    {
        const size_t n = temp_c.size();
        std::vector<double> mseOfCell(n, 0.0);
        std::vector<double> maxMse(static_cast<size_t>(k_LonBins), -1.0e30);
        std::ranges::fill(out_ring_mean_t, 0.0);
        std::ranges::fill(out_raw_itcz, 0.0);
        double globalSum = 0.0;
        double maxT = -1.0e30;

        for (size_t i = 0u; i < n; ++i)
        {
            const double tSlC = static_cast<double>(temp_c[i]);
            const double humidity = SaturationSpecificHumidity(tSlC,
                                                               pc.SurfacePressurePa,
                                                               pc.WaterAirMolarRatio);
            const double mse = pc.SpecificHeatCp * (tSlC + k_KelvinOffset) + k_Lv * rel_humidity * humidity;
            const size_t bin = static_cast<size_t>(grid.BinOfCell[i]);

            mseOfCell[i] = mse;
            globalSum += tSlC;
            maxT = std::max(maxT, tSlC);
            out_ring_mean_t[static_cast<size_t>(mesh.RingIndex[i])] += tSlC;
            maxMse[bin] = std::max(maxMse[bin], mse);
        }

        out_global_mean_t = (n > 0u) ? (globalSum / static_cast<double>(n)) : 0.0;
        out_max_temp_c = (n > 0u) ? maxT : 0.0;

        for (size_t r = 0u; r < out_ring_mean_t.size(); ++r)
        {
            out_ring_mean_t[r] /= static_cast<double>(std::max(1, mesh.RingCellCount[r]));
        }

        // Smooth softmax-weighted MSE latitude avoids discontinuous cross-hemisphere argmax jumps.
        std::vector<double> latNum(static_cast<size_t>(k_LonBins), 0.0);
        std::vector<double> latDen(static_cast<size_t>(k_LonBins), 0.0);

        for (size_t i = 0u; i < n; ++i)
        {
            const size_t bin = static_cast<size_t>(grid.BinOfCell[i]);
            const double delta = (mseOfCell[i] - maxMse[bin]) / k_MseSoftScaleJPerKg;

            if (delta < -30.0)
            {
                continue;
            }

            const double weight = std::exp(delta);
            latNum[bin] += weight * grid.LatDegOfCell[i];
            latDen[bin] += weight;
        }

        for (size_t b = 0u; b < static_cast<size_t>(k_LonBins); ++b)
        {
            out_raw_itcz[b] = (latDen[b] > 0.0) ? (latNum[b] / latDen[b]) : 0.0;
        }
    }

    void SmoothItczProfile(const ItczSmoothing& smoothing,
                           const std::vector<double>& raw_itcz,
                           std::vector<double>& out_smooth_itcz)
    {
        const double limitDeg = std::max(smoothing.HadleyDeg, 1.0);

        for (int32_t b = 0; b < k_LonBins; ++b)
        {
            double weightSum = 0.0;
            double valueSum = 0.0;

            for (int32_t d = -smoothing.Radius; d <= smoothing.Radius; ++d)
            {
                const double offset = static_cast<double>(d) / smoothing.SigmaBins;
                const double weight = std::exp(-0.5 * offset * offset);
                weightSum += weight;
                valueSum += weight * raw_itcz[static_cast<size_t>((b + d + k_LonBins) % k_LonBins)];
            }

            // Smooth algebraic saturation x / (1 + (x/L)^4)^(1/4): linear on Earth, no flat clamp at high tilt.
            const double smoothRaw = valueSum / weightSum;
            const double ratio = smoothRaw / limitDeg;
            const double r2 = ratio * ratio;
            out_smooth_itcz[static_cast<size_t>(b)] = smoothRaw / std::pow(1.0 + r2 * r2, 0.25);
        }
    }

    double InterpolateItczDeg(const std::vector<double>& smooth_itcz, double bin_frac) noexcept
    {
        const double binFloor = std::floor(bin_frac);
        const double frac = bin_frac - binFloor;
        const int32_t b0 = (static_cast<int32_t>(binFloor) % k_LonBins + k_LonBins) % k_LonBins;
        const int32_t b1 = (b0 + 1) % k_LonBins;
        const double itcz0 = smooth_itcz[static_cast<size_t>(b0)];
        const double itcz1 = smooth_itcz[static_cast<size_t>(b1)];

        return itcz0 + frac * (itcz1 - itcz0);
    }

    TangentGradient FitTangentGradientFloat(const SphereMeshFV& mesh,
                                            std::span<const float> field,
                                            size_t cell) noexcept
    {
        const double f0 = static_cast<double>(field[cell]);
        double a00 = 0.0;
        double a01 = 0.0;
        double a11 = 0.0;
        double b0 = 0.0;
        double b1 = 0.0;

        for (size_t e = 0u; e < static_cast<size_t>(k_EdgeCount); ++e)
        {
            const int32_t neighbor = mesh.EdgeNbr[e][cell];
            const EdgeTangent chord = ProjectChordToTangent(mesh, static_cast<int32_t>(cell), neighbor);
            const double dx = chord.East * mesh.RadiusM;
            const double dy = chord.North * mesh.RadiusM;
            const double df = static_cast<double>(field[static_cast<size_t>(neighbor)]) - f0;
            const double w = 1.0 / std::max(dx * dx + dy * dy, 1.0);
            a00 += w * dx * dx;
            a01 += w * dx * dy;
            a11 += w * dy * dy;
            b0 += w * dx * df;
            b1 += w * dy * df;
        }

        const double det = a00 * a11 - a01 * a01;

        if (det <= 1.0e-18)
        {
            return TangentGradient{ 0.0, 0.0 };
        }

        return TangentGradient
        {
            .East = (a11 * b0 - a01 * b1) / det,
            .North = (-a01 * b0 + a00 * b1) / det,
        };
    }

    TangentGradient FitTangentGradientDouble(const SphereMeshFV& mesh,
                                             std::span<const double> field,
                                             size_t cell) noexcept
    {
        const double f0 = field[cell];
        double a00 = 0.0;
        double a01 = 0.0;
        double a11 = 0.0;
        double b0 = 0.0;
        double b1 = 0.0;

        for (size_t e = 0u; e < static_cast<size_t>(k_EdgeCount); ++e)
        {
            const int32_t neighbor = mesh.EdgeNbr[e][cell];
            const EdgeTangent chord = ProjectChordToTangent(mesh, static_cast<int32_t>(cell), neighbor);
            const double dx = chord.East * mesh.RadiusM;
            const double dy = chord.North * mesh.RadiusM;
            const double df = field[static_cast<size_t>(neighbor)] - f0;
            const double w = 1.0 / std::max(dx * dx + dy * dy, 1.0);
            a00 += w * dx * dx;
            a01 += w * dx * dy;
            a11 += w * dy * dy;
            b0 += w * dx * df;
            b1 += w * dy * df;
        }

        const double det = a00 * a11 - a01 * a01;

        if (det <= 1.0e-18)
        {
            return TangentGradient{ 0.0, 0.0 };
        }

        return TangentGradient
        {
            .East = (a11 * b0 - a01 * b1) / det,
            .North = (-a01 * b0 + a00 * b1) / det,
        };
    }

    void BuildMatsunoGillSystem(const SphereMeshFV& mesh,
                                std::span<const uint8_t> connected_ocean,
                                const ClimateConstants& pc,
                                const MatsunoGillParams& mg,
                                ScalarLinearSystem& out_sys)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        out_sys.Order = mesh.Order;
        out_sys.CellCount = mesh.CellCount;
        out_sys.StencilSize = k_LapStencil;
        out_sys.CoarseOffScale = 0.5f;
        out_sys.Diag.assign(n, 1.0f);
        out_sys.ActiveMask.clear();

        for (size_t s = 0u; s < static_cast<size_t>(k_LapStencil); ++s)
        {
            out_sys.Nbr[s] = mesh.LapNbr[s];
            out_sys.Off[s].assign(n, 0.0f);
        }

        std::vector<float> kIso(n, 0.0f);
        std::vector<float> dRot(n, 0.0f);

        const math::FloatVector8 twoOmega =
            math::FloatVector8::Replicate(static_cast<float>(2.0 * pc.RotationRateRadS));
        const math::FloatVector8 alphaOcean = math::FloatVector8::Replicate(static_cast<float>(mg.AlphaOceanS));
        const math::FloatVector8 alphaLand = math::FloatVector8::Replicate(static_cast<float>(mg.AlphaLandS));
        const math::FloatVector8 c2TauRad = math::FloatVector8::Replicate(static_cast<float>(mg.C2TauRadM2));

        for (size_t i = 0u; i < n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::VectorMask8 ocean = math::VectorMask8::LoadBytes(connected_ocean.data() + i);
            const math::FloatVector8 alpha = math::Select(ocean, alphaLand, alphaOcean);
            const math::FloatVector8 f = twoOmega * math::FloatVector8::Load(mesh.SinLat.data() + i);
            const math::FloatVector8 denom = alpha * alpha + f * f;

            (c2TauRad * (alpha / denom)).Store(kIso.data() + i);
            (f / denom).Store(dRot.data() + i);
        }

        // Beta-drift displacement vector d_beta = c^2 * tau_rad * (grad(D_rot) x n) = (+dDrot/dy, -dDrot/dx).
        std::vector<double> betaDispEast(n, 0.0);
        std::vector<double> betaDispNorth(n, 0.0);

        for (size_t i = 0u; i < n; ++i)
        {
            const TangentGradient gradDRot = FitTangentGradientFloat(mesh, dRot, i);
            betaDispEast[i] = mg.C2TauRadM2 * gradDRot.North;
            betaDispNorth[i] = -mg.C2TauRadM2 * gradDRot.East;
        }

        const double invArea = 1.0 / mesh.CellAreaM2;

        for (size_t i = 0u; i < n; ++i)
        {
            const double kI = static_cast<double>(kIso[i]);
            double diffSum = 0.0;

            for (size_t s = 0u; s < static_cast<size_t>(k_LapStencil); ++s)
            {
                const size_t nb = static_cast<size_t>(mesh.LapNbr[s][i]);
                const double kNb = static_cast<double>(kIso[nb]);
                const double kEdge = (kI + kNb > 0.0) ? ((2.0 * kI * kNb) / (kI + kNb)) : 0.0;
                const double w = kEdge * static_cast<double>(mesh.LapGeom[s][i]);
                out_sys.Off[s][i] = static_cast<float>(-w);
                diffSum += w;
            }

            double inflowSum = 0.0;

            for (size_t e = 0u; e < static_cast<size_t>(k_EdgeCount); ++e)
            {
                const int32_t nb = mesh.EdgeNbr[e][i];
                const size_t snb = static_cast<size_t>(nb);
                const EdgeOutwardUnit unit = ComputeEdgeOutwardUnit(mesh, static_cast<int32_t>(i), nb);
                const double edgeScale = static_cast<double>(mesh.EdgeLenM[e][i]) * invArea;
                const double vx = 0.5 * (betaDispEast[i] + betaDispEast[snb]);
                const double vy = 0.5 * (betaDispNorth[i] + betaDispNorth[snb]);
                const double flux = (vx * unit.East + vy * unit.North) * edgeScale;

                if (flux >= 0.0)
                {
                    continue;
                }

                for (size_t s = 0u; s < static_cast<size_t>(k_LapStencil); ++s)
                {
                    if (out_sys.Nbr[s][i] == nb)
                    {
                        out_sys.Off[s][i] += static_cast<float>(flux);
                        inflowSum += flux;
                        break;
                    }
                }
            }

            out_sys.Diag[i] = static_cast<float>(1.0 + diffSum - inflowSum);
        }
    }

    double FillMatsunoGillRhsSlice(const SphereMeshFV& mesh,
                                   const LonGrid& grid,
                                   const ClimateConstants& pc,
                                   double global_mean_t,
                                   std::span<const float> temp_c,
                                   const std::vector<double>& ring_mean_t,
                                   const std::vector<double>& smooth_itcz,
                                   std::span<float> out_itcz_deg,
                                   std::span<float> out_rhs)
    {
        const bool lockedToStar = (pc.Spin == SpinMode::LockedToStar);
        double maxAbsRhs = 0.0;

        for (size_t i = 0u; i < temp_c.size(); ++i)
        {
            const double itczDeg = InterpolateItczDeg(smooth_itcz, grid.BinFracOfCell[i]);
            const double tVal = static_cast<double>(temp_c[i]);
            const double tAnom = lockedToStar
                ? std::clamp(tVal - global_mean_t, -45.0, 45.0)
                : std::clamp(tVal - ring_mean_t[static_cast<size_t>(mesh.RingIndex[i])], -30.0, 30.0);
            const double rhsVal = (k_MgBaroclinicSpeedFactor * pc.GasConstantRd) * tAnom;

            out_itcz_deg[i] = static_cast<float>(itczDeg);
            out_rhs[i] = static_cast<float>(rhsVal);
            maxAbsRhs = std::max(maxAbsRhs, std::abs(rhsVal));
        }

        return maxAbsRhs;
    }

    void RecoverMatsunoGillAnomWind(const TangentGradient& grad_phi,
                                    double coriolis,
                                    double alpha,
                                    double max_speed,
                                    double& out_east,
                                    double& out_north) noexcept
    {
        // Surface wind converges into warm geopotential high (p_sfc = -rho * Phi -> -grad(p_sfc)/rho = +grad(Phi)).
        const double denom = alpha * alpha + coriolis * coriolis;
        double ue = (alpha * grad_phi.East + coriolis * grad_phi.North) / denom;
        double un = (-coriolis * grad_phi.East + alpha * grad_phi.North) / denom;
        const double speed = std::hypot(ue, un);

        if (speed > max_speed && speed > 1.0e-12)
        {
            const double scale = max_speed / speed;
            ue *= scale;
            un *= scale;
        }

        out_east = ue;
        out_north = un;
    }

    void InvertStressToWind(double tau_x,
                            double tau_y,
                            double rho_cd,
                            double& out_east,
                            double& out_north) noexcept
    {
        const double tauMag = std::hypot(tau_x, tau_y);

        if (tauMag <= 1.0e-12 || rho_cd <= 1.0e-12)
        {
            out_east = 0.0;
            out_north = 0.0;
            return;
        }

        const double invScale = 1.0 / std::sqrt(rho_cd * tauMag);
        out_east = tau_x * invScale;
        out_north = tau_y * invScale;
    }

    void ComputeMonthlySurfaceWindAndStress(const SphereMeshFV& mesh,
                                            std::span<const uint8_t> connected_ocean,
                                            const ClimateConstants& pc,
                                            const MatsunoGillParams& mg,
                                            const ZonalMomentumProfile& zonal,
                                            std::span<const double> phi_geopotential,
                                            double carnot_cap_ms,
                                            std::span<float> out_pressure_pa,
                                            std::span<float> out_wind_east,
                                            std::span<float> out_wind_north,
                                            std::span<float> out_tau_east,
                                            std::span<float> out_tau_north)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const size_t ringCount = static_cast<size_t>(mesh.RingCount);
        const bool lockedToStar = (pc.Spin == SpinMode::LockedToStar);

        std::vector<double> rawTauX(n, 0.0);
        std::vector<double> rawTauY(n, 0.0);
        std::vector<double> ringRawTauSum(ringCount, 0.0);
        double globalTorqueNum = 0.0;
        double globalTorqueDen = 0.0;

        for (size_t i = 0u; i < n; ++i)
        {
            out_pressure_pa[i] = static_cast<float>(-pc.RhoAirKgM3 * phi_geopotential[i]);

            const TangentGradient gradPhi = FitTangentGradientDouble(mesh, phi_geopotential, i);
            const double coriolis = 2.0 * pc.RotationRateRadS * static_cast<double>(mesh.SinLat[i]);
            const bool isOcean = (connected_ocean[i] != 0u);
            const double alpha = isOcean ? mg.AlphaOceanS : mg.AlphaLandS;
            double anomE = 0.0;
            double anomN = 0.0;

            RecoverMatsunoGillAnomWind(gradPhi, coriolis, alpha, carnot_cap_ms, anomE, anomN);

            const double cd = isOcean ? k_DragOcean : k_DragLand;
            const double rhoCd = pc.RhoAirKgM3 * cd;
            const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
            double rawE = anomE;
            double rawN = anomN;

            if (!lockedToStar)
            {
                const double tauZ = zonal.TauZonal[ring];
                const double uZon = (tauZ >= 0.0 ? 1.0 : -1.0)
                    * std::sqrt(std::abs(tauZ) / std::max(rhoCd, 1.0e-12));
                const double vZon = zonal.VZonal[ring] * std::sqrt(k_DragOcean / cd);
                rawE += uZon;
                rawN += vZon;
            }

            const double rawSpeed = std::hypot(rawE, rawN);
            const double tx = rhoCd * rawSpeed * rawE;
            const double ty = rhoCd * rawSpeed * rawN;
            rawTauX[i] = tx;
            rawTauY[i] = ty;

            if (!lockedToStar)
            {
                ringRawTauSum[ring] += tx;
            }
            else
            {
                const double cLat = static_cast<double>(mesh.CosLat[i]);
                globalTorqueNum += tx * cLat;
                globalTorqueDen += cLat * cLat;
            }
        }

        const double globalTorqueDelta = (globalTorqueDen > 1.0e-12) ? (globalTorqueNum / globalTorqueDen) : 0.0;

        for (size_t i = 0u; i < n; ++i)
        {
            const bool isOcean = (connected_ocean[i] != 0u);
            const double cd = isOcean ? k_DragOcean : k_DragLand;
            const double rhoCd = pc.RhoAirKgM3 * cd;
            const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
            double tauX = rawTauX[i];

            if (!lockedToStar)
            {
                const double ringMeanRaw = ringRawTauSum[ring]
                    / static_cast<double>(std::max(1, mesh.RingCellCount[ring]));
                tauX += (zonal.TauZonal[ring] - ringMeanRaw);
            }
            else
            {
                tauX -= globalTorqueDelta * static_cast<double>(mesh.CosLat[i]);
            }

            const double tauY = rawTauY[i];
            double ue = 0.0;
            double un = 0.0;

            InvertStressToWind(tauX, tauY, rhoCd, ue, un);
            out_wind_east[i] = static_cast<float>(ue);
            out_wind_north[i] = static_cast<float>(un);
            out_tau_east[i] = static_cast<float>(tauX);
            out_tau_north[i] = static_cast<float>(tauY);
        }
    }

    void AccumulateMonthlyMean(std::span<const float> month, std::span<float> out_annual) noexcept
    {
        const math::FloatVector8 monthCount = math::FloatVector8::Replicate(static_cast<float>(k_MonthCount));
        const size_t n = month.size();
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 annual = math::FloatVector8::Load(out_annual.data() + i);

            (annual + math::FloatVector8::Load(month.data() + i) / monthCount).Store(out_annual.data() + i);
        }

        for (; i < n; ++i)
        {
            out_annual[i] += month[i] / static_cast<float>(k_MonthCount);
        }
    }
}
}
