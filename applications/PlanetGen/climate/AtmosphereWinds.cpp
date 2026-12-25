#include "AtmosphereWinds.hpp"
#include "ClimateMath.hpp"
#include "PlanetConstants.hpp"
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
    constexpr double k_HblM = 3000.0;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_ZonalAmpPa = 1000.0;
    constexpr double k_EpsOcean = 1.0 / (0.5 * 86400.0);
    constexpr double k_EpsLand = 1.0 / (0.25 * 86400.0);
    constexpr double k_MaxWindSpeedMS = 35.0;
    constexpr double k_MseSoftScaleJPerKg = 1000.0;
    constexpr double k_HighObliqGlobalThermalWeight = 0.75;
    constexpr int32_t k_LonBins = 72;
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_FloatLanes = 8;

    struct LonGrid
    {
        std::vector<int32_t> BinOfCell;
        std::vector<double> BinFracOfCell;
        std::vector<double> LatDegOfCell;
    };

    struct PressureGradient
    {
        double X;
        double Y;
    };

    struct ItczSmoothing
    {
        double SigmaBins;
        int32_t Radius;
        double HadleyDeg;
    };

    double LatitudeDeg(const SphereMeshFV& mesh, size_t cell) noexcept;
    LonGrid BuildLonGrid(const SphereMeshFV& mesh);
    ItczSmoothing BuildItczSmoothing(const GenotypeParams& params, double hadley_deg) noexcept;
    double ZonalPressureTemplate(double rel_lat_deg, double hadley_deg, int32_t band_count) noexcept;
    double ComputeAnnualZonalWeight(const SphereMeshFV& mesh,
                                    std::span<const float> temp_monthly_c) noexcept;
    void ScanMoistStaticEnergy(const SphereMeshFV& mesh,
                               const LonGrid& grid,
                               const PlanetConstants& pc,
                               std::span<const float> temp_c,
                               double rel_humidity,
                               std::vector<double>& out_ring_mean_t,
                               double& out_global_mean_t,
                               std::vector<double>& out_raw_itcz);
    void SmoothItczProfile(const ItczSmoothing& smoothing,
                           const std::vector<double>& raw_itcz,
                           std::vector<double>& out_smooth_itcz);
    double InterpolateItczDeg(const std::vector<double>& smooth_itcz, double bin_frac) noexcept;
    void FillPressureSlice(const SphereMeshFV& mesh,
                           const LonGrid& grid,
                           const PlanetConstants& pc,
                           const WindState& wind,
                           double zonal_weight,
                           double global_mean_t,
                           std::span<const float> temp_c,
                           const std::vector<double>& ring_mean_t,
                           const std::vector<double>& smooth_itcz,
                           std::span<float> out_itcz_deg,
                           std::span<float> out_pressure_pa);
    PressureGradient FitPressureGradient(const SphereMeshFV& mesh,
                                         std::span<const float> pressure_pa,
                                         double rho_air,
                                         size_t cell) noexcept;
    void GeostrophicWind(const PressureGradient& gradient,
                         double coriolis,
                         double friction,
                         double& out_east,
                         double& out_north) noexcept;
    void ComputePressureGradientAndWind(const SphereMeshFV& mesh,
                                        std::span<const uint8_t> connected_ocean,
                                        std::span<const float> pressure_pa,
                                        double rotation_rate,
                                        double rho_air,
                                        std::span<float> out_wind_east,
                                        std::span<float> out_wind_north);
    void AccumulateMonthlyMean(std::span<const float> month, std::span<float> out_annual) noexcept;
}

double ComputeHadleyWidthDeg(double rotation_rate_rad_s) noexcept
{
    const double omega = std::max(std::abs(rotation_rate_rad_s), 1.0e-12);

    return std::min(30.0 * std::sqrt(k_EarthOmega / omega), 90.0);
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

    WindState out{};
    out.MonthCount = k_MonthCount;
    out.HadleyWidthDeg = ComputeHadleyWidthDeg(params.RotationRateRadS);
    out.BandCount = ComputeBandCount(params.RotationRateRadS);
    out.AnnualWindEast.assign(n, 0.0f);
    out.AnnualWindNorth.assign(n, 0.0f);

    const PlanetConstants pc = MakePlanetConstants(params);
    std::vector<float> pressure(n, 0.0f);

    if (pc.Spin != SpinMode::LockedToStar)
    {
        for (size_t i = 0; i < n; ++i)
        {
            const double zonal = ZonalPressureTemplate(LatitudeDeg(mesh, i),
                                                       out.HadleyWidthDeg,
                                                       out.BandCount);
            pressure[i] = static_cast<float>(zonal);
        }
    }

    ComputePressureGradientAndWind(mesh,
                                   mask.ConnectedOcean,
                                   pressure,
                                   params.RotationRateRadS,
                                   pc.RhoAirKgM3,
                                   out.AnnualWindEast,
                                   out.AnnualWindNorth);

    return out;
}

ClimateResult<WindState> ComputeMonthlyWinds(const SphereMeshFV& mesh,
                                             const ClimateMask& mask,
                                             std::span<const float> temp_monthly_c,
                                             const GenotypeParams& params)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const size_t monthStride = n * static_cast<size_t>(k_MonthCount);

    if (mesh.CellCount <= 0 || mask.ConnectedOcean.size() != n || temp_monthly_c.size() != monthStride)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    WindState out{};
    out.MonthCount = k_MonthCount;
    out.HadleyWidthDeg = ComputeHadleyWidthDeg(params.RotationRateRadS);
    out.BandCount = ComputeBandCount(params.RotationRateRadS);
    out.ItczLatDeg.assign(monthStride, 0.0f);
    out.PressurePa.assign(monthStride, 0.0f);
    out.WindEast.assign(monthStride, 0.0f);
    out.WindNorth.assign(monthStride, 0.0f);
    out.AnnualWindEast.assign(n, 0.0f);
    out.AnnualWindNorth.assign(n, 0.0f);

    const PlanetConstants pc = MakePlanetConstants(params);
    const LonGrid grid = BuildLonGrid(mesh);
    const ItczSmoothing smoothing = BuildItczSmoothing(params, out.HadleyWidthDeg);
    const double zonalWeight = ComputeAnnualZonalWeight(mesh, temp_monthly_c);

    std::vector<double> ringMeanT(static_cast<size_t>(mesh.RingCount));
    std::vector<double> rawItcz(static_cast<size_t>(k_LonBins));
    std::vector<double> smoothItcz(static_cast<size_t>(k_LonBins));

    for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
    {
        const size_t base = m * n;
        const std::span<const float> tempSlice = temp_monthly_c.subspan(base, n);
        const std::span<float> itczSlice(out.ItczLatDeg.data() + base, n);
        const std::span<float> pSlice(out.PressurePa.data() + base, n);
        const std::span<float> ueSlice(out.WindEast.data() + base, n);
        const std::span<float> unSlice(out.WindNorth.data() + base, n);
        double globalMeanT = 0.0;

        ScanMoistStaticEnergy(mesh,
                              grid,
                              pc,
                              tempSlice,
                              params.RelHumidity,
                              ringMeanT,
                              globalMeanT,
                              rawItcz);
        SmoothItczProfile(smoothing, rawItcz, smoothItcz);
        FillPressureSlice(mesh,
                          grid,
                          pc,
                          out,
                          zonalWeight,
                          globalMeanT,
                          tempSlice,
                          ringMeanT,
                          smoothItcz,
                          itczSlice,
                          pSlice);
        ComputePressureGradientAndWind(mesh,
                                       mask.ConnectedOcean,
                                       pSlice,
                                       params.RotationRateRadS,
                                       pc.RhoAirKgM3,
                                       ueSlice,
                                       unSlice);
        AccumulateMonthlyMean(ueSlice, out.AnnualWindEast);
        AccumulateMonthlyMean(unSlice, out.AnnualWindNorth);
    }

    return out;
}

HeatWind ComputeHeatWind(const SphereMeshFV& mesh,
                         std::span<const uint8_t> connected_ocean,
                         const WindState& winds,
                         double rotation_rate_rad_s)
{
    // GeostrophicWind is W = (eps * G - f * (n x G)) / (eps^2 + f^2). Its second term, solved for W, is
    // f * (f * W - eps * (n x W)) / (eps^2 + f^2), and it stays exact for a monthly mean.
    const size_t n = winds.AnnualWindEast.size();
    HeatWind out{};
    out.East.resize(n);
    out.North.resize(n);

    const math::FloatVector8 twoOmega =
        math::FloatVector8::Replicate(static_cast<float>(2.0 * rotation_rate_rad_s));
    const math::FloatVector8 epsOcean = math::FloatVector8::Replicate(static_cast<float>(k_EpsOcean));
    const math::FloatVector8 epsLand = math::FloatVector8::Replicate(static_cast<float>(k_EpsLand));

    for (size_t i = 0; i < n; i += k_FloatLanes)
    {
        const math::VectorMask8 ocean = math::VectorMask8::LoadBytes(connected_ocean.data() + i);
        const math::FloatVector8 friction = math::Select(ocean, epsLand, epsOcean);
        const math::FloatVector8 coriolis = twoOmega * math::FloatVector8::Load(mesh.SinLat.data() + i);
        const math::FloatVector8 east = math::FloatVector8::Load(winds.AnnualWindEast.data() + i);
        const math::FloatVector8 north = math::FloatVector8::Load(winds.AnnualWindNorth.data() + i);
        const math::FloatVector8 scale = coriolis / (friction * friction + coriolis * coriolis);

        (scale * (coriolis * east + friction * north)).Store(out.East.data() + i);
        (scale * (coriolis * north - friction * east)).Store(out.North.data() + i);
    }

    return out;
}

namespace
{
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

        for (size_t i = 0; i < n; ++i)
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

    double ZonalPressureTemplate(double rel_lat_deg, double hadley_deg, int32_t band_count) noexcept
    {
        // Trough at rel_lat = 0 (ITCZ), subtropical highs at +-hadley_deg, alternating bands beyond.
        const double halfWaveDeg = std::max(hadley_deg, 10.0);
        const double phase = std::numbers::pi * (rel_lat_deg / halfWaveDeg);
        const double envelopeScaleDeg = std::max(halfWaveDeg * static_cast<double>(band_count), 30.0);
        const double envelopeArg = rel_lat_deg / envelopeScaleDeg;
        const double envelope = std::exp(-0.08 * envelopeArg * envelopeArg);

        return -k_ZonalAmpPa * std::cos(phase) * envelope;
    }

    double ComputeAnnualZonalWeight(const SphereMeshFV& mesh,
                                    std::span<const float> temp_monthly_c) noexcept
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        double eqSum = 0.0;
        double poleSum = 0.0;
        int32_t eqCnt = 0;
        int32_t poleCnt = 0;

        for (size_t i = 0; i < n; ++i)
        {
            const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));

            if (absSin < 0.25)
            {
                for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
                {
                    eqSum += static_cast<double>(temp_monthly_c[m * n + i]);
                }

                ++eqCnt;
            }
            else if (absSin > 0.85)
            {
                for (size_t m = 0; m < static_cast<size_t>(k_MonthCount); ++m)
                {
                    poleSum += static_cast<double>(temp_monthly_c[m * n + i]);
                }

                ++poleCnt;
            }
        }

        if (eqCnt == 0 || poleCnt == 0)
        {
            return 1.0;
        }

        const double eqMean = eqSum / static_cast<double>(eqCnt * k_MonthCount);
        const double poleMean = poleSum / static_cast<double>(poleCnt * k_MonthCount);
        const double eqMinusPole = eqMean - poleMean;
        const double t = std::clamp((eqMinusPole + 12.0) / 16.0, 0.0, 1.0);
        const double smooth = t * t * (3.0 - 2.0 * t);

        return 0.15 + 0.85 * smooth;
    }

    void ScanMoistStaticEnergy(const SphereMeshFV& mesh,
                               const LonGrid& grid,
                               const PlanetConstants& pc,
                               std::span<const float> temp_c,
                               double rel_humidity,
                               std::vector<double>& out_ring_mean_t,
                               double& out_global_mean_t,
                               std::vector<double>& out_raw_itcz)
    {
        const size_t n = temp_c.size();
        std::vector<double> mseOfCell(n, 0.0);
        std::vector<double> maxMse(static_cast<size_t>(k_LonBins), -1.0e30);
        std::ranges::fill(out_ring_mean_t, 0.0);
        std::ranges::fill(out_raw_itcz, 0.0);
        double globalSum = 0.0;

        // The input is sea-level-reduced temperature T_sl, so no extra lapse term is added.
        for (size_t i = 0; i < n; ++i)
        {
            const double tSlC = static_cast<double>(temp_c[i]);
            const double humidity = SaturationSpecificHumidity(tSlC,
                                                               pc.SurfacePressurePa,
                                                               pc.WaterAirMolarRatio);
            const double mse = pc.SpecificHeatCp * (tSlC + 273.15) + k_Lv * rel_humidity * humidity;
            const size_t bin = static_cast<size_t>(grid.BinOfCell[i]);

            mseOfCell[i] = mse;
            globalSum += tSlC;
            out_ring_mean_t[static_cast<size_t>(mesh.RingIndex[i])] += tSlC;
            maxMse[bin] = std::max(maxMse[bin], mse);
        }

        out_global_mean_t = (n > 0u) ? (globalSum / static_cast<double>(n)) : 0.0;

        for (size_t r = 0; r < out_ring_mean_t.size(); ++r)
        {
            out_ring_mean_t[r] /= static_cast<double>(std::max(1, mesh.RingCellCount[r]));
        }

        // Smooth softmax-weighted MSE latitude avoids discontinuous cross-hemisphere argmax jumps.
        std::vector<double> latNum(static_cast<size_t>(k_LonBins), 0.0);
        std::vector<double> latDen(static_cast<size_t>(k_LonBins), 0.0);

        for (size_t i = 0; i < n; ++i)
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

        for (size_t b = 0; b < static_cast<size_t>(k_LonBins); ++b)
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
        // Interpolate between adjacent longitude bin centers with periodic wrap.
        const double binFloor = std::floor(bin_frac);
        const double frac = bin_frac - binFloor;
        const int32_t b0 = (static_cast<int32_t>(binFloor) % k_LonBins + k_LonBins) % k_LonBins;
        const int32_t b1 = (b0 + 1) % k_LonBins;
        const double itcz0 = smooth_itcz[static_cast<size_t>(b0)];
        const double itcz1 = smooth_itcz[static_cast<size_t>(b1)];

        return itcz0 + frac * (itcz1 - itcz0);
    }

    void FillPressureSlice(const SphereMeshFV& mesh,
                           const LonGrid& grid,
                           const PlanetConstants& pc,
                           const WindState& wind,
                           double zonal_weight,
                           double global_mean_t,
                           std::span<const float> temp_c,
                           const std::vector<double>& ring_mean_t,
                           const std::vector<double>& smooth_itcz,
                           std::span<float> out_itcz_deg,
                           std::span<float> out_pressure_pa)
    {
        const double globalBlend = (1.0 - zonal_weight) * k_HighObliqGlobalThermalWeight;
        const double thermalLowPaPerK = (pc.RhoAirKgM3 * pc.GravityMS2 * k_HblM) / pc.ReferenceTempK;

        for (size_t i = 0; i < temp_c.size(); ++i)
        {
            const double itczDeg = InterpolateItczDeg(smooth_itcz, grid.BinFracOfCell[i]);
            const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));
            const double pT = std::clamp((absSin - 0.80) / 0.18, 0.0, 1.0);
            const double polarTaper = 1.0 - (pT * pT * (3.0 - 2.0 * pT));
            // Taper longitude-varying ITCZ shift to 0 near both poles so pZonal stays single-valued.
            const double itczEff = itczDeg * polarTaper;
            const double ringMean = ring_mean_t[static_cast<size_t>(mesh.RingIndex[i])];
            const double tVal = static_cast<double>(temp_c[i]);
            const double tAnomRing = std::clamp(tVal - ringMean, -25.0, 25.0);
            const double tAnomGlobal = std::clamp(tVal - global_mean_t, -35.0, 35.0);
            const double tAnom = (1.0 - globalBlend) * tAnomRing + globalBlend * tAnomGlobal;
            const double pThermal = -thermalLowPaPerK * tAnom;
            double pZonal = 0.0;

            if (pc.Spin != SpinMode::LockedToStar)
            {
                pZonal = zonal_weight * ZonalPressureTemplate(grid.LatDegOfCell[i] - itczEff,
                                                              wind.HadleyWidthDeg,
                                                              wind.BandCount);
            }

            out_itcz_deg[i] = static_cast<float>(itczDeg);
            out_pressure_pa[i] = static_cast<float>(pZonal + pThermal);
        }
    }

    PressureGradient FitPressureGradient(const SphereMeshFV& mesh,
                                         std::span<const float> pressure_pa,
                                         double rho_air,
                                         size_t cell) noexcept
    {
        const double p0 = static_cast<double>(pressure_pa[cell]);
        double a00 = 0.0;
        double a01 = 0.0;
        double a11 = 0.0;
        double b0 = 0.0;
        double b1 = 0.0;

        for (size_t e = 0; e < 4; ++e)
        {
            const int32_t neighbor = mesh.EdgeNbr[e][cell];
            const EdgeTangent chord = ProjectChordToTangent(mesh, static_cast<int32_t>(cell), neighbor);
            const double dx = chord.East * mesh.RadiusM;
            const double dy = chord.North * mesh.RadiusM;
            const double dp = static_cast<double>(pressure_pa[static_cast<size_t>(neighbor)]) - p0;
            const double w = 1.0 / std::max(dx * dx + dy * dy, 1.0);
            a00 += w * dx * dx;
            a01 += w * dx * dy;
            a11 += w * dy * dy;
            b0 += w * dx * dp;
            b1 += w * dy * dp;
        }

        const double det = a00 * a11 - a01 * a01;

        if (det <= 1e-18)
        {
            return PressureGradient{ 0.0, 0.0 };
        }

        const double dpdx = (a11 * b0 - a01 * b1) / det;
        const double dpdy = (-a01 * b0 + a00 * b1) / det;

        return PressureGradient{ -dpdx / rho_air, -dpdy / rho_air };
    }

    void GeostrophicWind(const PressureGradient& gradient,
                         double coriolis,
                         double friction,
                         double& out_east,
                         double& out_north) noexcept
    {
        const double denom = friction * friction + coriolis * coriolis;

        // u = (eps * G - f * (n x G)) / (eps^2 + f^2), with n x G = (-gy, gx).
        double ue = (friction * gradient.X + coriolis * gradient.Y) / denom;
        double un = (friction * gradient.Y - coriolis * gradient.X) / denom;
        const double speed = std::hypot(ue, un);

        if (speed > k_MaxWindSpeedMS)
        {
            const double scale = k_MaxWindSpeedMS / speed;
            ue *= scale;
            un *= scale;
        }

        out_east = ue;
        out_north = un;
    }

    void ComputePressureGradientAndWind(const SphereMeshFV& mesh,
                                        std::span<const uint8_t> connected_ocean,
                                        std::span<const float> pressure_pa,
                                        double rotation_rate,
                                        double rho_air,
                                        std::span<float> out_wind_east,
                                        std::span<float> out_wind_north)
    {
        for (size_t i = 0; i < static_cast<size_t>(mesh.CellCount); ++i)
        {
            const PressureGradient gradient = FitPressureGradient(mesh, pressure_pa, rho_air, i);
            const double coriolis = 2.0 * rotation_rate * static_cast<double>(mesh.SinLat[i]);
            const double friction = (connected_ocean[i] != 0u) ? k_EpsOcean : k_EpsLand;
            double ue = 0.0;
            double un = 0.0;

            GeostrophicWind(gradient, coriolis, friction, ue, un);
            out_wind_east[i] = static_cast<float>(ue);
            out_wind_north[i] = static_cast<float>(un);
        }
    }

    void AccumulateMonthlyMean(std::span<const float> month, std::span<float> out_annual) noexcept
    {
        const math::FloatVector8 monthCount = math::FloatVector8::Replicate(static_cast<float>(k_MonthCount));
        const size_t n = month.size();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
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
