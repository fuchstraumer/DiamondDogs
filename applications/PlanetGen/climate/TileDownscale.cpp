#include "TileDownscale.hpp"
#include "ClimateConstants.hpp"
#include "ClimateMath.hpp"
#include "PatchTransforms.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr int32_t k_SeasonCount = 4;
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr double k_GeoDsBeta = 16.0;
    constexpr double k_GeoDsMaxSearchKm = 60.0;
    constexpr int32_t k_GeoDsAzimuthCount = 16;
    constexpr float k_RatioMin = 0.1f;
    constexpr float k_RatioMax = 20.0f;
    constexpr int32_t k_MaxLfpmSweeps = 128;
    constexpr float k_LfpmRelTol = 1e-4f;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr double k_EarthRadiusM = 6371000.0;

    constexpr std::array<std::array<int32_t, 3>, k_SeasonCount> k_SeasonMonths
    {
        std::array<int32_t, 3>{ 11, 0, 1 },
        std::array<int32_t, 3>{ 2, 3, 4 },
        std::array<int32_t, 3>{ 5, 6, 7 },
        std::array<int32_t, 3>{ 8, 9, 10 },
    };

    struct PadHealpixTaps
    {
        std::vector<int32_t> C0;
        std::vector<int32_t> C1;
        std::vector<int32_t> C2;
        std::vector<int32_t> C3;
        std::vector<float> W0;
        std::vector<float> W1;
        std::vector<float> W2;
        std::vector<float> W3;
    };

    struct TileTangentAxes
    {
        std::vector<float> TxX;
        std::vector<float> TxY;
        std::vector<float> TxZ;
        std::vector<float> TyX;
        std::vector<float> TyY;
        std::vector<float> TyZ;
    };

    struct SeasonPadFields
    {
        std::vector<float> TFine;
        std::vector<float> PCoarse;
        std::vector<float> Flux;
        std::vector<float> Ux;
        std::vector<float> Uy;
        std::vector<float> Ue;
        std::vector<float> Un;
        std::vector<float> PRaw;
        std::vector<float> GCoarse;
        std::vector<float> GFine;
        std::vector<float> BlurA;
        std::vector<float> BlurB;
    };

    struct LfpmGrid
    {
        int32_t PadW;
        float InvDx;
        float InvSecondsPerYear;
        const float* UxMs;
        const float* UyMs;
        const float* CoarsePMYr;
        float* WV;
        float* WC;
        const float* KC;
        const float* KF;
        const float* KD;
        const float* Beta;
    };

    struct GeoDsContext
    {
        int32_t PadW;
        int32_t PadH;
        float InvDxM;
        int32_t MaxSteps;
        std::span<const float> HighPassM;
        std::span<const float> DirX;
        std::span<const float> DirY;
        std::span<const float> DirZ;
        const TileTangentAxes& Axes;
        std::span<const float> WindEast;
        std::span<const float> WindNorth;
        std::span<const float> CoarsePMYr;
        std::array<float, k_GeoDsAzimuthCount> AzCos;
        std::array<float, k_GeoDsAzimuthCount> AzSin;
    };

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
    int32_t ResolveHealpixCorner(uint32_t order,
                                 uint32_t face,
                                 int32_t nside,
                                 int32_t ix,
                                 int32_t iy) noexcept;
    PadHealpixTaps BuildPadHealpixTaps(const TileGridInput& tile_input, uint32_t order);
    TileTangentAxes BuildTileTangentAxes(const TileGridInput& tile_input, int32_t pad_w, int32_t pad_h);
    void GatherBilinear(const PadHealpixTaps& taps,
                        std::span<const float> field,
                        std::span<float> out) noexcept;
    void GatherSeasonBilinear(const PadHealpixTaps& taps,
                              std::span<const float> monthly_field,
                              size_t coarse_n,
                              const std::array<int32_t, 3>& months,
                              std::span<float> out) noexcept;
    void GatherSeasonWindTangent(const SphereMeshFV& coarse_mesh,
                                 const ClimateStateM3& coarse_state,
                                 const PadHealpixTaps& taps,
                                 const TileTangentAxes& axes,
                                 const std::array<int32_t, 3>& months,
                                 std::span<float> out_ux,
                                 std::span<float> out_uy) noexcept;
    void SampleSeasonToPad(const SphereMeshFV& coarse_mesh,
                           const ClimateStateM3& coarse_state,
                           const TileGridInput& tile_input,
                           const PadHealpixTaps& taps,
                           const TileTangentAxes& axes,
                           std::span<const float> t_offset_pad,
                           const std::array<int32_t, 3>& months,
                           float lapse_rate_k_per_km,
                           SeasonPadFields& io_pad) noexcept;
    void RescaleAndAccumulateSeason(const TileGridInput& tile_input,
                                    int32_t season_idx,
                                    SeasonPadFields& io_pad,
                                    std::span<float> io_annual_pad,
                                    TileClimateOutput& io_out) noexcept;
    void FinalizeTileSummary(const TileGridInput& tile_input,
                             std::span<const float> g_fine_annual,
                             TileClimateOutput& io_out) noexcept;
    float UpdateLfpmCell(const LfpmGrid& grid, size_t idx) noexcept;
    float SweepLfpmDirection(const LfpmGrid& grid,
                             int32_t pad_w,
                             int32_t pad_h,
                             bool reverse_y,
                             bool reverse_x) noexcept;
    void SolveSeasonLfpmNative(int32_t pad_w,
                               int32_t pad_h,
                               double dx_m,
                               double l_c_m,
                               double l_f_m,
                               double l_l_m,
                               double l_d_m,
                               double beta0,
                               double seconds_per_year,
                               std::span<const float> t_fine_c,
                               std::span<const float> ux_ms,
                               std::span<const float> uy_ms,
                               std::span<const float> coarse_flux_m2s,
                               std::span<const float> coarse_p_m_yr,
                               std::vector<float>& out_precip_m_yr);
    float ComputeGeoDsCell(const GeoDsContext& ctx, int32_t ix, int32_t iy) noexcept;
    void SolveSeasonGeoDsHighPass(const GeoDsContext& ctx, std::vector<float>& out_precip_m_yr);
}

ClimateResult<TileGridInput> BuildGnomonicTileGrid(double center_lat_deg,
                                                   double center_lon_deg,
                                                   double size_km,
                                                   int32_t inner_size,
                                                   int32_t halo_cells,
                                                   DownscaleMode mode)
{
    if (inner_size <= 0 || halo_cells < 0 || size_km <= 0.0 || mode == DownscaleMode::Invalid)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    const double latRad = std::clamp(center_lat_deg, -89.5, 89.5) * k_DegToRad;
    const double lonRad = center_lon_deg * k_DegToRad;
    const double cosLat = std::cos(latRad);
    const double sinLat = std::sin(latRad);
    const double cosLon = std::cos(lonRad);
    const double sinLon = std::sin(lonRad);

    const math::Double3 center{ cosLat * cosLon, cosLat * sinLon, sinLat };
    const math::Double3 east{ -sinLon, cosLon, 0.0 };
    const math::Double3 north{ -sinLat * cosLon, -sinLat * sinLon, cosLat };

    const double dxM = (size_km * 1000.0) / static_cast<double>(inner_size);
    const double tanStep = dxM / k_EarthRadiusM;
    const int32_t padW = inner_size + 2 * halo_cells;
    const int32_t padH = inner_size + 2 * halo_cells;
    const size_t padCount = static_cast<size_t>(padW) * static_cast<size_t>(padH);

    TileGridInput input{};
    input.Width = inner_size;
    input.Height = inner_size;
    input.HaloCells = halo_cells;
    input.DxM = dxM;
    input.Mode = mode;
    input.DirX.resize(padCount);
    input.DirY.resize(padCount);
    input.DirZ.resize(padCount);
    input.ElevM.assign(padCount, 0.0f);

    const double halfPad = 0.5 * static_cast<double>(padW - 1);
    const math::DoubleVector laneOffsets{ 0.0, 1.0, 2.0, 3.0 };
    const math::DoubleVector halfPadV = math::DoubleVector::Replicate(halfPad);
    const math::DoubleVector tanStepV = math::DoubleVector::Replicate(tanStep);
    const math::DoubleVector eastXV = math::DoubleVector::Replicate(east.x);
    const math::DoubleVector eastYV = math::DoubleVector::Replicate(east.y);
    const math::DoubleVector eastZV = math::DoubleVector::Replicate(east.z);
    const math::DoubleVector oneV = math::DoubleVector::Replicate(1.0);

    for (int32_t iy = 0; iy < padH; ++iy)
    {
        const double ty = (static_cast<double>(iy) - halfPad) * tanStep;
        const math::Double3 rowOrigin = center + (north * ty);
        const math::DoubleVector baseXV = math::DoubleVector::Replicate(rowOrigin.x);
        const math::DoubleVector baseYV = math::DoubleVector::Replicate(rowOrigin.y);
        const math::DoubleVector baseZV = math::DoubleVector::Replicate(rowOrigin.z);
        const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(padW);
        int32_t ix = 0;

        for (; ix + k_DoubleLanes <= padW; ix += k_DoubleLanes)
        {
            const math::DoubleVector tx = (math::DoubleVector::Replicate(static_cast<double>(ix))
                                           + laneOffsets - halfPadV)
                * tanStepV;
            const math::DoubleVector vx = eastXV.MultiplyAdd(tx, baseXV);
            const math::DoubleVector vy = eastYV.MultiplyAdd(tx, baseYV);
            const math::DoubleVector vz = eastZV.MultiplyAdd(tx, baseZV);
            const math::DoubleVector invLen = oneV / vx.MultiplyAdd(vx, vy.MultiplyAdd(vy, vz * vz)).Sqrt();

            (vx * invLen).StoreFloat(input.DirX.data() + rowBase + static_cast<size_t>(ix));
            (vy * invLen).StoreFloat(input.DirY.data() + rowBase + static_cast<size_t>(ix));
            (vz * invLen).StoreFloat(input.DirZ.data() + rowBase + static_cast<size_t>(ix));
        }

        for (; ix < padW; ++ix)
        {
            const double tx = (static_cast<double>(ix) - halfPad) * tanStep;
            const math::Double3 dir = (rowOrigin + (east * tx)).Normalized();
            const size_t idx = rowBase + static_cast<size_t>(ix);
            input.DirX[idx] = static_cast<float>(dir.x);
            input.DirY[idx] = static_cast<float>(dir.y);
            input.DirZ[idx] = static_cast<float>(dir.z);
        }
    }

    return input;
}

ClimateError SampleElevFromContinuumFrame(const std::filesystem::path& run_dir,
                                          int32_t frame_index,
                                          TileGridInput& io_input)
{
    planet::patch::PatchResult<planet::patch::ContinuumFrameData> frameRes =
        planet::patch::LoadContinuumFrame(run_dir, frame_index, -1.0);

    if (!frameRes.has_value())
    {
        return ClimateError::InvalidArguments;
    }

    const planet::patch::ContinuumFrameData& frame = *frameRes;
    const int32_t padW = io_input.Width + 2 * io_input.HaloCells;
    const int32_t padH = io_input.Height + 2 * io_input.HaloCells;
    const size_t padCount = static_cast<size_t>(padW) * static_cast<size_t>(padH);

    if (io_input.DirX.size() != padCount)
    {
        return ClimateError::InvalidDimensions;
    }

    const PadHealpixTaps taps = BuildPadHealpixTaps(io_input, frame.Order);
    io_input.ElevM.resize(padCount);
    GatherBilinear(taps, frame.ElevationAboveSeaKm, io_input.ElevM);

    const math::FloatVector8 kmToM = math::FloatVector8::Replicate(1000.0f);
    size_t i = 0u;

    for (; i + k_FloatLanes <= padCount; i += k_FloatLanes)
    {
        (math::FloatVector8::Load(io_input.ElevM.data() + i) * kmToM).Store(io_input.ElevM.data() + i);
    }

    for (; i < padCount; ++i)
    {
        io_input.ElevM[i] *= 1000.0f;
    }

    return ClimateError::Success;
}

ClimateResult<TileClimateOutput> DownscaleTileClimate(const SphereMeshFV& coarse_mesh,
                                                      const ClimateStateM3& coarse_state,
                                                      const GenotypeParams& params,
                                                      const TileGridInput& tile_input)
{
    const auto tStart = std::chrono::steady_clock::now();
    const int32_t w = tile_input.Width;
    const int32_t h = tile_input.Height;
    const int32_t halo = tile_input.HaloCells;
    const int32_t padW = w + 2 * halo;
    const int32_t padH = h + 2 * halo;
    const size_t padCount = static_cast<size_t>(padW) * static_cast<size_t>(padH);
    const size_t innerCount = static_cast<size_t>(w) * static_cast<size_t>(h);

    const bool invalidSizes = w <= 0 || h <= 0 || halo < 0 || tile_input.DxM <= 0.0
        || tile_input.Mode == DownscaleMode::Invalid || coarse_mesh.CellCount <= 0;
    const bool badBuffers = tile_input.DirX.size() != padCount || tile_input.DirY.size() != padCount
        || tile_input.DirZ.size() != padCount || tile_input.ElevM.size() != padCount;

    if (invalidSizes || badBuffers)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const double rawSigmaPx = std::max(coarse_mesh.DxM / tile_input.DxM, 1.0);
    const double sigmaPx = std::min(rawSigmaPx, std::max(2.0, 0.5 * static_cast<double>(halo)));
    const double lCM = std::max(tile_input.CondensationLengthKm, 1.0) * 1000.0;
    const double lFM = std::max(tile_input.FalloutLengthKm, 1.0) * 1000.0;
    const double reachKm = params.ContinentalityLengthKm * std::max(params.RainReachScale, 0.01);
    const double lLM = std::max(reachKm, tile_input.CondensationLengthKm + 1.0) * 1000.0;
    const double lDM = std::max(tile_input.DispersionLengthKm, 0.0) * 1000.0;
    const double beta0 = ComputeLfpmBeta0(lCM, lFM, lLM);
    const ClimateConstants pc = MakeClimateConstants(params);
    const float lapseRateF = static_cast<float>(pc.LapseRateKPerKm);

    const PadHealpixTaps taps = BuildPadHealpixTaps(tile_input, coarse_mesh.Order);
    const TileTangentAxes axes = BuildTileTangentAxes(tile_input, padW, padH);

    TileClimateOutput out{};
    out.Width = w;
    out.Height = h;
    out.PrecipAnnualMYr.assign(innerCount, 0.0f);
    out.PrecipCoarseMYr.assign(innerCount, 0.0f);
    out.TempMeanC.assign(innerCount, 0.0f);
    out.TempSeaLevelC.assign(innerCount, 0.0f);
    out.FloodRainShare.assign(innerCount, 0.25f);
    out.RainAnomalyLog.assign(innerCount, 0.0f);
    out.SeasonalPrecipMYr.assign(innerCount * static_cast<size_t>(k_SeasonCount), 0.0f);

    // Pre-sample sea-level and mean temperatures onto the pad once (F19 single lapse application).
    std::vector<float> tSlPad(padCount, 0.0f);
    std::vector<float> tMeanPad(padCount, 0.0f);
    std::vector<float> tOffsetPad(padCount, 0.0f);
    GatherBilinear(taps, coarse_state.Base.TempSeaLevelC, tSlPad);
    GatherBilinear(taps, coarse_state.Base.TempMeanC, tMeanPad);

    size_t pIdx = 0u;

    for (; pIdx + k_FloatLanes <= padCount; pIdx += k_FloatLanes)
    {
        (math::FloatVector8::Load(tSlPad.data() + pIdx)
         - math::FloatVector8::Load(tMeanPad.data() + pIdx))
            .Store(tOffsetPad.data() + pIdx);
    }

    for (; pIdx < padCount; ++pIdx)
    {
        tOffsetPad[pIdx] = tSlPad[pIdx] - tMeanPad[pIdx];
    }

    const math::FloatVector8 zeroF = math::FloatVector8::Zero();
    const math::FloatVector8 lapsePerMF = math::FloatVector8::Replicate(lapseRateF * 0.001f);

    for (int32_t iy = 0; iy < h; ++iy)
    {
        const size_t padRow = (static_cast<size_t>(iy + halo) * static_cast<size_t>(padW))
            + static_cast<size_t>(halo);
        const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);
        int32_t ix = 0;

        for (; ix + k_FloatLanes <= w; ix += k_FloatLanes)
        {
            const math::FloatVector8 tSl = math::FloatVector8::Load(tSlPad.data() + padRow + ix);
            const math::FloatVector8 elevPos =
                math::FloatVector8::Load(tile_input.ElevM.data() + padRow + ix).Max(zeroF);

            tSl.Store(out.TempSeaLevelC.data() + outRow + ix);
            (tSl - (elevPos * lapsePerMF)).Store(out.TempMeanC.data() + outRow + ix);
        }

        for (; ix < w; ++ix)
        {
            const float tSl = tSlPad[padRow + static_cast<size_t>(ix)];
            const float elevPosM = std::max(0.0f, tile_input.ElevM[padRow + static_cast<size_t>(ix)]);
            out.TempSeaLevelC[outRow + static_cast<size_t>(ix)] = tSl;
            out.TempMeanC[outRow + static_cast<size_t>(ix)] = tSl - (lapseRateF * 0.001f * elevPosM);
        }
    }

    std::vector<float> annualPad(padCount, 0.0f);
    std::vector<float> gFineAnnual(padCount, 0.0f);
    std::vector<float> blurScratch(padCount, 0.0f);
    std::vector<float> highPassElevM(padCount, 0.0f);
    std::array<float, k_GeoDsAzimuthCount> azCos{};
    std::array<float, k_GeoDsAzimuthCount> azSin{};

    if (tile_input.Mode == DownscaleMode::GeoDsHighPass)
    {
        GaussianBlur2D(padW, padH, sigmaPx, tile_input.ElevM, gFineAnnual, blurScratch);
        size_t i = 0u;

        for (; i + k_FloatLanes <= padCount; i += k_FloatLanes)
        {
            (math::FloatVector8::Load(tile_input.ElevM.data() + i)
             - math::FloatVector8::Load(gFineAnnual.data() + i))
                .Store(highPassElevM.data() + i);
        }

        for (; i < padCount; ++i)
        {
            highPassElevM[i] = tile_input.ElevM[i] - gFineAnnual[i];
        }

        for (int32_t a = 0; a < k_GeoDsAzimuthCount; ++a)
        {
            const double ang = (2.0 * std::numbers::pi * static_cast<double>(a))
                / static_cast<double>(k_GeoDsAzimuthCount);
            azCos[static_cast<size_t>(a)] = static_cast<float>(std::cos(ang));
            azSin[static_cast<size_t>(a)] = static_cast<float>(std::sin(ang));
        }
    }

    const double maxSearchM = std::min(k_GeoDsMaxSearchKm * 1000.0,
                                       static_cast<double>(std::max(1, halo)) * tile_input.DxM);
    const int32_t maxGeoSteps = std::max(1, static_cast<int32_t>(std::floor(maxSearchM / tile_input.DxM)));
    const double smoothCoarsePx = std::min(0.4 * rawSigmaPx, 10.0);

    std::array<SeasonPadFields, k_SeasonCount> seasonPads{};

    const auto solveSeason = [&](int32_t /*worker_idx*/, int32_t season_idx)
    {
        const size_t sIdx = static_cast<size_t>(season_idx);
        SeasonPadFields& localPad = seasonPads[sIdx];
        localPad.TFine.assign(padCount, 0.0f);
        localPad.PCoarse.assign(padCount, 0.0f);
        localPad.Flux.assign(padCount, 0.0f);
        localPad.Ux.assign(padCount, 0.0f);
        localPad.Uy.assign(padCount, 0.0f);
        localPad.Ue.assign(padCount, 0.0f);
        localPad.Un.assign(padCount, 0.0f);
        localPad.PRaw.assign(padCount, 0.0f);
        localPad.GCoarse.assign(padCount, 0.0f);
        localPad.GFine.assign(padCount, 0.0f);
        localPad.BlurA.assign(padCount, 0.0f);
        localPad.BlurB.assign(padCount, 0.0f);

        SampleSeasonToPad(coarse_mesh,
                          coarse_state,
                          tile_input,
                          taps,
                          axes,
                          tOffsetPad,
                          k_SeasonMonths[sIdx],
                          lapseRateF,
                          localPad);

        if (smoothCoarsePx >= 1.0)
        {
            GaussianBlur2D(padW, padH, smoothCoarsePx, localPad.PCoarse, localPad.BlurA, localPad.BlurB);
            localPad.PCoarse.swap(localPad.BlurA);
            GaussianBlur2D(padW, padH, smoothCoarsePx, localPad.Flux, localPad.BlurA, localPad.BlurB);
            localPad.Flux.swap(localPad.BlurA);
        }

        if (tile_input.Mode == DownscaleMode::LfpmNative)
        {
            SolveSeasonLfpmNative(padW,
                                  padH,
                                  tile_input.DxM,
                                  lCM,
                                  lFM,
                                  lLM,
                                  lDM,
                                  beta0,
                                  pc.YearSeconds,
                                  localPad.TFine,
                                  localPad.Ux,
                                  localPad.Uy,
                                  localPad.Flux,
                                  localPad.PCoarse,
                                  localPad.PRaw);
        }
        else
        {
            const GeoDsContext geoCtx
            {
                padW,
                padH,
                static_cast<float>(1.0 / tile_input.DxM),
                maxGeoSteps,
                highPassElevM,
                tile_input.DirX,
                tile_input.DirY,
                tile_input.DirZ,
                axes,
                localPad.Ue,
                localPad.Un,
                localPad.PCoarse,
                azCos,
                azSin,
            };
            SolveSeasonGeoDsHighPass(geoCtx, localPad.PRaw);
        }

        GaussianBlur2D(padW, padH, sigmaPx, localPad.PCoarse, localPad.GCoarse, localPad.BlurB);
        GaussianBlur2D(padW, padH, sigmaPx, localPad.PRaw, localPad.GFine, localPad.BlurB);
    };

    ParallelFor(k_SeasonCount, k_SeasonCount, solveSeason);

    for (int32_t s = 0; s < k_SeasonCount; ++s)
    {
        RescaleAndAccumulateSeason(tile_input, s, seasonPads[static_cast<size_t>(s)], annualPad, out);
    }

    GaussianBlur2D(padW, padH, sigmaPx, annualPad, gFineAnnual, blurScratch);
    FinalizeTileSummary(tile_input, gFineAnnual, out);
    out.SolveTimeMs = ElapsedMs(tStart);

    return out;
}

namespace
{
    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    int32_t ResolveHealpixCorner(uint32_t order,
                                 uint32_t face,
                                 int32_t nside,
                                 int32_t ix,
                                 int32_t iy) noexcept
    {
        if (ix >= 0 && ix < nside && iy >= 0 && iy < nside)
        {
            const geo::HealpixFacePixel px
            {
                .Face = face,
                .X = static_cast<uint32_t>(ix),
                .Y = static_cast<uint32_t>(iy),
            };
            return static_cast<int32_t>(geo::HealpixFromFacePixel(px, order));
        }

        // Seam-free fallback across face boundaries using exact spherical direction.
        const double invNside = 1.0 / static_cast<double>(nside);
        const double rawX = (static_cast<double>(ix) + 0.5) * invNside;
        const double rawY = (static_cast<double>(iy) + 0.5) * invNside;
        const double cx = std::clamp(rawX, 0.0, 1.0);
        const double cy = std::clamp(rawY, 0.0, 1.0);
        const math::Double3 baseDir = geo::HealpixFaceToDirection(geo::HealpixFacePoint{ face, cx, cy });
        const math::Double3 dX = geo::HealpixFaceToDirection(
            geo::HealpixFacePoint{ face, std::clamp(cx + invNside, 0.0, 1.0), cy });
        const math::Double3 dY = geo::HealpixFaceToDirection(
            geo::HealpixFacePoint{ face, cx, std::clamp(cy + invNside, 0.0, 1.0) });
        const double stepScale = static_cast<double>(nside);
        const math::Double3 approxDir = baseDir
            + ((dX - baseDir) * ((rawX - cx) * stepScale))
            + ((dY - baseDir) * ((rawY - cy) * stepScale));

        return static_cast<int32_t>(geo::HealpixNestedIndex(approxDir, order));
    }

    PadHealpixTaps BuildPadHealpixTaps(const TileGridInput& tile_input, uint32_t order)
    {
        const size_t padCount = tile_input.DirX.size();
        const int32_t nside = static_cast<int32_t>(1u << order);
        const double nsideD = static_cast<double>(nside);

        PadHealpixTaps taps{};
        taps.C0.resize(padCount);
        taps.C1.resize(padCount);
        taps.C2.resize(padCount);
        taps.C3.resize(padCount);
        taps.W0.resize(padCount);
        taps.W1.resize(padCount);
        taps.W2.resize(padCount);
        taps.W3.resize(padCount);

        for (size_t i = 0u; i < padCount; ++i)
        {
            const math::Double3 dir{ tile_input.DirX[i], tile_input.DirY[i], tile_input.DirZ[i] };
            const geo::HealpixFacePoint fp = geo::HealpixDirectionToFace(dir);
            const double gx = (fp.X * nsideD) - 0.5;
            const double gy = (fp.Y * nsideD) - 0.5;
            const int32_t x0 = static_cast<int32_t>(std::floor(gx));
            const int32_t y0 = static_cast<int32_t>(std::floor(gy));
            const float tx = static_cast<float>(gx - static_cast<double>(x0));
            const float ty = static_cast<float>(gy - static_cast<double>(y0));
            const float omx = 1.0f - tx;
            const float omy = 1.0f - ty;

            taps.C0[i] = ResolveHealpixCorner(order, fp.Face, nside, x0, y0);
            taps.C1[i] = ResolveHealpixCorner(order, fp.Face, nside, x0 + 1, y0);
            taps.C2[i] = ResolveHealpixCorner(order, fp.Face, nside, x0, y0 + 1);
            taps.C3[i] = ResolveHealpixCorner(order, fp.Face, nside, x0 + 1, y0 + 1);
            taps.W0[i] = omx * omy;
            taps.W1[i] = tx * omy;
            taps.W2[i] = omx * ty;
            taps.W3[i] = tx * ty;
        }

        return taps;
    }

    TileTangentAxes BuildTileTangentAxes(const TileGridInput& tile_input, int32_t pad_w, int32_t pad_h)
    {
        const size_t padCount = static_cast<size_t>(pad_w) * static_cast<size_t>(pad_h);
        TileTangentAxes axes{};
        axes.TxX.resize(padCount);
        axes.TxY.resize(padCount);
        axes.TxZ.resize(padCount);
        axes.TyX.resize(padCount);
        axes.TyY.resize(padCount);
        axes.TyZ.resize(padCount);

        const math::FloatVector8 epsV = math::FloatVector8::Replicate(1e-12f);
        const math::FloatVector8 oneV = math::FloatVector8::Replicate(1.0f);

        for (int32_t iy = 0; iy < pad_h; ++iy)
        {
            const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(pad_w);
            const size_t ymBase = static_cast<size_t>(std::max(0, iy - 1)) * static_cast<size_t>(pad_w);
            const size_t ypBase = static_cast<size_t>(std::min(pad_h - 1, iy + 1))
                * static_cast<size_t>(pad_w);

            const auto storeScalar = [&](int32_t ix)
            {
                const size_t idx = rowBase + static_cast<size_t>(ix);
                const size_t iXm = rowBase + static_cast<size_t>(std::max(0, ix - 1));
                const size_t iXp = rowBase + static_cast<size_t>(std::min(pad_w - 1, ix + 1));
                const size_t iYm = ymBase + static_cast<size_t>(ix);
                const size_t iYp = ypBase + static_cast<size_t>(ix);

                const float dxx = tile_input.DirX[iXp] - tile_input.DirX[iXm];
                const float dxy = tile_input.DirY[iXp] - tile_input.DirY[iXm];
                const float dxz = tile_input.DirZ[iXp] - tile_input.DirZ[iXm];
                const float invX = 1.0f / std::max(std::sqrt((dxx * dxx) + (dxy * dxy) + (dxz * dxz)), 1e-12f);
                axes.TxX[idx] = dxx * invX;
                axes.TxY[idx] = dxy * invX;
                axes.TxZ[idx] = dxz * invX;

                const float dyx = tile_input.DirX[iYp] - tile_input.DirX[iYm];
                const float dyy = tile_input.DirY[iYp] - tile_input.DirY[iYm];
                const float dyz = tile_input.DirZ[iYp] - tile_input.DirZ[iYm];
                const float invY = 1.0f / std::max(std::sqrt((dyx * dyx) + (dyy * dyy) + (dyz * dyz)), 1e-12f);
                axes.TyX[idx] = dyx * invY;
                axes.TyY[idx] = dyy * invY;
                axes.TyZ[idx] = dyz * invY;
            };

            storeScalar(0);
            int32_t ix = 1;

            for (; ix + k_FloatLanes <= pad_w - 1; ix += k_FloatLanes)
            {
                const size_t base = rowBase + static_cast<size_t>(ix);
                const math::FloatVector8 dxx = math::FloatVector8::Load(tile_input.DirX.data() + base + 1u)
                    - math::FloatVector8::Load(tile_input.DirX.data() + base - 1u);
                const math::FloatVector8 dxy = math::FloatVector8::Load(tile_input.DirY.data() + base + 1u)
                    - math::FloatVector8::Load(tile_input.DirY.data() + base - 1u);
                const math::FloatVector8 dxz = math::FloatVector8::Load(tile_input.DirZ.data() + base + 1u)
                    - math::FloatVector8::Load(tile_input.DirZ.data() + base - 1u);
                const math::FloatVector8 invX = oneV
                    / dxx.MultiplyAdd(dxx, dxy.MultiplyAdd(dxy, dxz * dxz)).Sqrt().Max(epsV);

                (dxx * invX).Store(axes.TxX.data() + base);
                (dxy * invX).Store(axes.TxY.data() + base);
                (dxz * invX).Store(axes.TxZ.data() + base);

                const math::FloatVector8 dyx = math::FloatVector8::Load(tile_input.DirX.data() + ypBase + ix)
                    - math::FloatVector8::Load(tile_input.DirX.data() + ymBase + ix);
                const math::FloatVector8 dyy = math::FloatVector8::Load(tile_input.DirY.data() + ypBase + ix)
                    - math::FloatVector8::Load(tile_input.DirY.data() + ymBase + ix);
                const math::FloatVector8 dyz = math::FloatVector8::Load(tile_input.DirZ.data() + ypBase + ix)
                    - math::FloatVector8::Load(tile_input.DirZ.data() + ymBase + ix);
                const math::FloatVector8 invY = oneV
                    / dyx.MultiplyAdd(dyx, dyy.MultiplyAdd(dyy, dyz * dyz)).Sqrt().Max(epsV);

                (dyx * invY).Store(axes.TyX.data() + base);
                (dyy * invY).Store(axes.TyY.data() + base);
                (dyz * invY).Store(axes.TyZ.data() + base);
            }

            for (; ix < pad_w; ++ix)
            {
                storeScalar(ix);
            }
        }

        return axes;
    }

    void GatherBilinear(const PadHealpixTaps& taps,
                        std::span<const float> field,
                        std::span<float> out) noexcept
    {
        const size_t n = out.size();
        const float* src = field.data();
        size_t i = 0u;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 v0 = math::FloatVector8::Gather(src, math::IntVector8::Load(taps.C0.data() + i));
            const math::FloatVector8 v1 = math::FloatVector8::Gather(src, math::IntVector8::Load(taps.C1.data() + i));
            const math::FloatVector8 v2 = math::FloatVector8::Gather(src, math::IntVector8::Load(taps.C2.data() + i));
            const math::FloatVector8 v3 = math::FloatVector8::Gather(src, math::IntVector8::Load(taps.C3.data() + i));

            const math::FloatVector8 sum = v0.MultiplyAdd(
                math::FloatVector8::Load(taps.W0.data() + i),
                v1.MultiplyAdd(math::FloatVector8::Load(taps.W1.data() + i),
                               v2.MultiplyAdd(math::FloatVector8::Load(taps.W2.data() + i),
                                              v3 * math::FloatVector8::Load(taps.W3.data() + i))));
            sum.Store(out.data() + i);
        }

        for (; i < n; ++i)
        {
            out[i] = (src[taps.C0[i]] * taps.W0[i]) + (src[taps.C1[i]] * taps.W1[i])
                + (src[taps.C2[i]] * taps.W2[i]) + (src[taps.C3[i]] * taps.W3[i]);
        }
    }

    void GatherSeasonBilinear(const PadHealpixTaps& taps,
                              std::span<const float> monthly_field,
                              size_t coarse_n,
                              const std::array<int32_t, 3>& months,
                              std::span<float> out) noexcept
    {
        const size_t n = out.size();
        const float* s0 = monthly_field.data() + (static_cast<size_t>(months[0]) * coarse_n);
        const float* s1 = monthly_field.data() + (static_cast<size_t>(months[1]) * coarse_n);
        const float* s2 = monthly_field.data() + (static_cast<size_t>(months[2]) * coarse_n);
        const math::FloatVector8 inv3 = math::FloatVector8::Replicate(1.0f / 3.0f);
        size_t i = 0u;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::IntVector8 c0 = math::IntVector8::Load(taps.C0.data() + i);
            const math::IntVector8 c1 = math::IntVector8::Load(taps.C1.data() + i);
            const math::IntVector8 c2 = math::IntVector8::Load(taps.C2.data() + i);
            const math::IntVector8 c3 = math::IntVector8::Load(taps.C3.data() + i);

            const math::FloatVector8 v0 = (math::FloatVector8::Gather(s0, c0)
                                           + math::FloatVector8::Gather(s1, c0))
                + math::FloatVector8::Gather(s2, c0);
            const math::FloatVector8 v1 = (math::FloatVector8::Gather(s0, c1)
                                           + math::FloatVector8::Gather(s1, c1))
                + math::FloatVector8::Gather(s2, c1);
            const math::FloatVector8 v2 = (math::FloatVector8::Gather(s0, c2)
                                           + math::FloatVector8::Gather(s1, c2))
                + math::FloatVector8::Gather(s2, c2);
            const math::FloatVector8 v3 = (math::FloatVector8::Gather(s0, c3)
                                           + math::FloatVector8::Gather(s1, c3))
                + math::FloatVector8::Gather(s2, c3);

            const math::FloatVector8 sum = v0.MultiplyAdd(
                math::FloatVector8::Load(taps.W0.data() + i),
                v1.MultiplyAdd(math::FloatVector8::Load(taps.W1.data() + i),
                               v2.MultiplyAdd(math::FloatVector8::Load(taps.W2.data() + i),
                                              v3 * math::FloatVector8::Load(taps.W3.data() + i))));
            (sum * inv3).Store(out.data() + i);
        }

        for (; i < n; ++i)
        {
            const int32_t c0 = taps.C0[i];
            const int32_t c1 = taps.C1[i];
            const int32_t c2 = taps.C2[i];
            const int32_t c3 = taps.C3[i];
            const float sum = ((s0[c0] + s1[c0] + s2[c0]) * taps.W0[i])
                + ((s0[c1] + s1[c1] + s2[c1]) * taps.W1[i])
                + ((s0[c2] + s1[c2] + s2[c2]) * taps.W2[i])
                + ((s0[c3] + s1[c3] + s2[c3]) * taps.W3[i]);
            out[i] = sum * (1.0f / 3.0f);
        }
    }

    void GatherSeasonWindTangent(const SphereMeshFV& coarse_mesh,
                                 const ClimateStateM3& coarse_state,
                                 const PadHealpixTaps& taps,
                                 const TileTangentAxes& axes,
                                 const std::array<int32_t, 3>& months,
                                 std::span<float> out_ux,
                                 std::span<float> out_uy) noexcept
    {
        const size_t n = out_ux.size();
        const size_t coarseN = static_cast<size_t>(coarse_mesh.CellCount);
        const float* ue0 = coarse_state.Base.Winds.WindEast.data() + (static_cast<size_t>(months[0]) * coarseN);
        const float* ue1 = coarse_state.Base.Winds.WindEast.data() + (static_cast<size_t>(months[1]) * coarseN);
        const float* ue2 = coarse_state.Base.Winds.WindEast.data() + (static_cast<size_t>(months[2]) * coarseN);
        const float* un0 = coarse_state.Base.Winds.WindNorth.data() + (static_cast<size_t>(months[0]) * coarseN);
        const float* un1 = coarse_state.Base.Winds.WindNorth.data() + (static_cast<size_t>(months[1]) * coarseN);
        const float* un2 = coarse_state.Base.Winds.WindNorth.data() + (static_cast<size_t>(months[2]) * coarseN);
        const float* ex = coarse_mesh.EastX.data();
        const float* ey = coarse_mesh.EastY.data();
        const float* ez = coarse_mesh.EastZ.data();
        const float* nx = coarse_mesh.NorthX.data();
        const float* ny = coarse_mesh.NorthY.data();
        const float* nz = coarse_mesh.NorthZ.data();
        const math::FloatVector8 inv3 = math::FloatVector8::Replicate(1.0f / 3.0f);
        const std::array<const int32_t*, 4> cornerPtrs{ taps.C0.data(), taps.C1.data(), taps.C2.data(), taps.C3.data() };
        const std::array<const float*, 4> weightPtrs{ taps.W0.data(), taps.W1.data(), taps.W2.data(), taps.W3.data() };
        size_t i = 0u;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            math::FloatVector8 wx = math::FloatVector8::Zero();
            math::FloatVector8 wy = math::FloatVector8::Zero();
            math::FloatVector8 wz = math::FloatVector8::Zero();

            for (size_t k = 0u; k < 4u; ++k)
            {
                const math::IntVector8 idx = math::IntVector8::Load(cornerPtrs[k] + i);
                const math::FloatVector8 w = math::FloatVector8::Load(weightPtrs[k] + i);
                const math::FloatVector8 ue = ((math::FloatVector8::Gather(ue0, idx)
                                                + math::FloatVector8::Gather(ue1, idx))
                                               + math::FloatVector8::Gather(ue2, idx))
                    * inv3;
                const math::FloatVector8 un = ((math::FloatVector8::Gather(un0, idx)
                                                + math::FloatVector8::Gather(un1, idx))
                                               + math::FloatVector8::Gather(un2, idx))
                    * inv3;

                wx = w.MultiplyAdd(ue.MultiplyAdd(math::FloatVector8::Gather(ex, idx),
                                                  un * math::FloatVector8::Gather(nx, idx)),
                                   wx);
                wy = w.MultiplyAdd(ue.MultiplyAdd(math::FloatVector8::Gather(ey, idx),
                                                  un * math::FloatVector8::Gather(ny, idx)),
                                   wy);
                wz = w.MultiplyAdd(ue.MultiplyAdd(math::FloatVector8::Gather(ez, idx),
                                                  un * math::FloatVector8::Gather(nz, idx)),
                                   wz);
            }

            wx.MultiplyAdd(math::FloatVector8::Load(axes.TxX.data() + i),
                           wy.MultiplyAdd(math::FloatVector8::Load(axes.TxY.data() + i),
                                          wz * math::FloatVector8::Load(axes.TxZ.data() + i)))
                .Store(out_ux.data() + i);
            wx.MultiplyAdd(math::FloatVector8::Load(axes.TyX.data() + i),
                           wy.MultiplyAdd(math::FloatVector8::Load(axes.TyY.data() + i),
                                          wz * math::FloatVector8::Load(axes.TyZ.data() + i)))
                .Store(out_uy.data() + i);
        }

        for (; i < n; ++i)
        {
            float wx = 0.0f;
            float wy = 0.0f;
            float wz = 0.0f;

            for (size_t k = 0u; k < 4u; ++k)
            {
                const int32_t c = cornerPtrs[k][i];
                const float w = weightPtrs[k][i];
                const float ue = (ue0[c] + ue1[c] + ue2[c]) * (1.0f / 3.0f);
                const float un = (un0[c] + un1[c] + un2[c]) * (1.0f / 3.0f);
                wx += w * ((ue * ex[c]) + (un * nx[c]));
                wy += w * ((ue * ey[c]) + (un * ny[c]));
                wz += w * ((ue * ez[c]) + (un * nz[c]));
            }

            out_ux[i] = (wx * axes.TxX[i]) + (wy * axes.TxY[i]) + (wz * axes.TxZ[i]);
            out_uy[i] = (wx * axes.TyX[i]) + (wy * axes.TyY[i]) + (wz * axes.TyZ[i]);
        }
    }

    void SampleSeasonToPad(const SphereMeshFV& coarse_mesh,
                           const ClimateStateM3& coarse_state,
                           const TileGridInput& tile_input,
                           const PadHealpixTaps& taps,
                           const TileTangentAxes& axes,
                           std::span<const float> t_offset_pad,
                           const std::array<int32_t, 3>& months,
                           float lapse_rate_k_per_km,
                           SeasonPadFields& io_pad) noexcept
    {
        const size_t coarseN = static_cast<size_t>(coarse_mesh.CellCount);
        const size_t padCount = tile_input.DirX.size();

        GatherSeasonBilinear(taps, coarse_state.Base.TempMonthlyC, coarseN, months, io_pad.TFine);
        GatherSeasonBilinear(taps, coarse_state.Moisture.PrecipMonthlyMYr, coarseN, months, io_pad.PCoarse);
        GatherSeasonBilinear(taps, coarse_state.Moisture.VapourFluxMonthlyM2S, coarseN, months, io_pad.Flux);
        GatherSeasonBilinear(taps, coarse_state.Moisture.CloudFluxMonthlyM2S, coarseN, months, io_pad.BlurA);
        GatherSeasonBilinear(taps, coarse_state.Base.Winds.WindEast, coarseN, months, io_pad.Ue);
        GatherSeasonBilinear(taps, coarse_state.Base.Winds.WindNorth, coarseN, months, io_pad.Un);
        GatherSeasonWindTangent(coarse_mesh, coarse_state, taps, axes, months, io_pad.Ux, io_pad.Uy);

        const math::FloatVector8 zeroF = math::FloatVector8::Zero();
        const math::FloatVector8 lapsePerMF = math::FloatVector8::Replicate(lapse_rate_k_per_km * 0.001f);
        size_t i = 0u;

        for (; i + k_FloatLanes <= padCount; i += k_FloatLanes)
        {
            const math::FloatVector8 tSl = math::FloatVector8::Load(t_offset_pad.data() + i)
                + math::FloatVector8::Load(io_pad.TFine.data() + i);
            const math::FloatVector8 elevPos = math::FloatVector8::Load(tile_input.ElevM.data() + i).Max(zeroF);

            (tSl - (elevPos * lapsePerMF)).Store(io_pad.TFine.data() + i);
            math::FloatVector8::Load(io_pad.PCoarse.data() + i).Max(zeroF).Store(io_pad.PCoarse.data() + i);
            (math::FloatVector8::Load(io_pad.Flux.data() + i)
             + math::FloatVector8::Load(io_pad.BlurA.data() + i))
                .Max(zeroF)
                .Store(io_pad.Flux.data() + i);
        }

        for (; i < padCount; ++i)
        {
            const float elevPosM = std::max(0.0f, tile_input.ElevM[i]);
            io_pad.TFine[i] = (t_offset_pad[i] + io_pad.TFine[i]) - (lapse_rate_k_per_km * 0.001f * elevPosM);
            io_pad.PCoarse[i] = std::max(0.0f, io_pad.PCoarse[i]);
            io_pad.Flux[i] = std::max(0.0f, io_pad.Flux[i] + io_pad.BlurA[i]);
        }
    }

    void RescaleAndAccumulateSeason(const TileGridInput& tile_input,
                                    int32_t season_idx,
                                    SeasonPadFields& io_pad,
                                    std::span<float> io_annual_pad,
                                    TileClimateOutput& io_out) noexcept
    {
        const int32_t w = tile_input.Width;
        const int32_t h = tile_input.Height;
        const int32_t halo = tile_input.HaloCells;
        const int32_t padW = w + 2 * halo;
        const size_t padCount = io_pad.PRaw.size();
        const size_t innerCount = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t sBase = static_cast<size_t>(season_idx) * innerCount;

        const math::FloatVector8 minDenom = math::FloatVector8::Replicate(1e-6f);
        const math::FloatVector8 minRatio = math::FloatVector8::Replicate(k_RatioMin);
        const math::FloatVector8 maxRatio = math::FloatVector8::Replicate(k_RatioMax);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 quarter = math::FloatVector8::Replicate(0.25f);
        size_t i = 0u;

        for (; i + k_FloatLanes <= padCount; i += k_FloatLanes)
        {
            const math::FloatVector8 denom = math::FloatVector8::Load(io_pad.GFine.data() + i).Max(minDenom);
            const math::FloatVector8 ratio = (math::FloatVector8::Load(io_pad.GCoarse.data() + i) / denom)
                .Max(minRatio)
                .Min(maxRatio);
            const math::FloatVector8 pFinal = (math::FloatVector8::Load(io_pad.PRaw.data() + i) * ratio)
                .Max(zero);

            pFinal.Store(io_pad.BlurA.data() + i);
            quarter.MultiplyAdd(pFinal, math::FloatVector8::Load(io_annual_pad.data() + i))
                .Store(io_annual_pad.data() + i);
        }

        for (; i < padCount; ++i)
        {
            const float denom = std::max(io_pad.GFine[i], 1e-6f);
            const float ratio = std::clamp(io_pad.GCoarse[i] / denom, k_RatioMin, k_RatioMax);
            const float pFinal = std::max(0.0f, io_pad.PRaw[i] * ratio);

            io_pad.BlurA[i] = pFinal;
            io_annual_pad[i] += 0.25f * pFinal;
        }

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const size_t padRow = (static_cast<size_t>(iy + halo) * static_cast<size_t>(padW))
                + static_cast<size_t>(halo);
            const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);
            int32_t ix = 0;

            for (; ix + k_FloatLanes <= w; ix += k_FloatLanes)
            {
                const math::FloatVector8 pFinal = math::FloatVector8::Load(io_pad.BlurA.data() + padRow + ix);
                const math::FloatVector8 pCoarse =
                    math::FloatVector8::Load(io_pad.PCoarse.data() + padRow + ix);

                pFinal.Store(io_out.SeasonalPrecipMYr.data() + sBase + outRow + ix);
                quarter.MultiplyAdd(pFinal,
                                    math::FloatVector8::Load(io_out.PrecipAnnualMYr.data() + outRow + ix))
                    .Store(io_out.PrecipAnnualMYr.data() + outRow + ix);
                quarter.MultiplyAdd(pCoarse,
                                    math::FloatVector8::Load(io_out.PrecipCoarseMYr.data() + outRow + ix))
                    .Store(io_out.PrecipCoarseMYr.data() + outRow + ix);
            }

            for (; ix < w; ++ix)
            {
                const size_t pIdx = padRow + static_cast<size_t>(ix);
                const size_t iIdx = outRow + static_cast<size_t>(ix);
                const float pFinal = io_pad.BlurA[pIdx];

                io_out.SeasonalPrecipMYr[sBase + iIdx] = pFinal;
                io_out.PrecipAnnualMYr[iIdx] += 0.25f * pFinal;
                io_out.PrecipCoarseMYr[iIdx] += 0.25f * io_pad.PCoarse[pIdx];
            }
        }
    }

    void FinalizeTileSummary(const TileGridInput& tile_input,
                             std::span<const float> g_fine_annual,
                             TileClimateOutput& io_out) noexcept
    {
        const int32_t w = tile_input.Width;
        const int32_t h = tile_input.Height;
        const int32_t halo = tile_input.HaloCells;
        const int32_t padW = w + 2 * halo;
        const size_t innerCount = static_cast<size_t>(w) * static_cast<size_t>(h);
        const float* s0 = io_out.SeasonalPrecipMYr.data();
        const float* s1 = s0 + innerCount;
        const float* s2 = s1 + innerCount;
        const float* s3 = s2 + innerCount;

        const math::FloatVector8 minSum = math::FloatVector8::Replicate(1e-6f);
        const math::FloatVector8 minAnn = math::FloatVector8::Replicate(1e-4f);
        const math::FloatVector8 ln2 = math::FloatVector8::Replicate(static_cast<float>(std::numbers::ln2));
        const math::FloatVector8 quarter = math::FloatVector8::Replicate(0.25f);
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const size_t padRow = (static_cast<size_t>(iy + halo) * static_cast<size_t>(padW))
                + static_cast<size_t>(halo);
            const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);
            int32_t ix = 0;

            for (; ix + k_FloatLanes <= w; ix += k_FloatLanes)
            {
                const size_t base = outRow + static_cast<size_t>(ix);
                const math::FloatVector8 p0 = math::FloatVector8::Load(s0 + base);
                const math::FloatVector8 p1 = math::FloatVector8::Load(s1 + base);
                const math::FloatVector8 p2 = math::FloatVector8::Load(s2 + base);
                const math::FloatVector8 p3 = math::FloatVector8::Load(s3 + base);
                const math::FloatVector8 pSum = (p0 + p1) + (p2 + p3);
                const math::FloatVector8 pMax = p0.Max(p1).Max(p2.Max(p3));
                const math::FloatVector8 share = (pMax / pSum.Max(minSum)).Max(quarter).Min(one);
                const math::VectorMask8 validMask = pSum.CompareGreater(minSum);

                math::Select(validMask, quarter, share).Store(io_out.FloodRainShare.data() + base);

                const math::FloatVector8 pAnn =
                    math::FloatVector8::Load(io_out.PrecipAnnualMYr.data() + base).Max(minAnn);
                const math::FloatVector8 gAnn =
                    math::FloatVector8::Load(g_fine_annual.data() + padRow + ix).Max(minAnn);

                ((pAnn.Log2() - gAnn.Log2()) * ln2).Store(io_out.RainAnomalyLog.data() + base);
            }

            for (; ix < w; ++ix)
            {
                const size_t pIdx = padRow + static_cast<size_t>(ix);
                const size_t iIdx = outRow + static_cast<size_t>(ix);
                const float pSum = s0[iIdx] + s1[iIdx] + s2[iIdx] + s3[iIdx];
                const float pMax = std::max({ s0[iIdx], s1[iIdx], s2[iIdx], s3[iIdx] });
                io_out.FloodRainShare[iIdx] = (pSum > 1e-6f)
                    ? std::clamp(pMax / pSum, 0.25f, 1.0f)
                    : 0.25f;
                const float pAnn = std::max(io_out.PrecipAnnualMYr[iIdx], 1e-4f);
                const float gAnn = std::max(g_fine_annual[pIdx], 1e-4f);
                io_out.RainAnomalyLog[iIdx] = std::log(pAnn) - std::log(gAnn);
            }
        }
    }

    float UpdateLfpmCell(const LfpmGrid& grid, size_t idx) noexcept
    {
        const float ux = grid.UxMs[idx];
        const float uy = grid.UyMs[idx];
        const float axP = std::max(ux, 0.0f) * grid.InvDx;
        const float axM = std::max(-ux, 0.0f) * grid.InvDx;
        const float ayP = std::max(uy, 0.0f) * grid.InvDx;
        const float ayM = std::max(-uy, 0.0f) * grid.InvDx;
        const float outAdv = axP + axM + ayP + ayM;
        const float kC = grid.KC[idx];
        const float kF = grid.KF[idx];
        const float kD = grid.KD[idx];
        const float beta = grid.Beta[idx];

        const size_t stride = static_cast<size_t>(grid.PadW);
        const size_t iXm = idx - 1u;
        const size_t iXp = idx + 1u;
        const size_t iYm = idx - stride;
        const size_t iYp = idx + stride;

        // L0-balanced moisture recharge keeps flat tiles in equilibrium across the interior.
        const float bgSourceMS = std::max(0.0f, grid.CoarsePMYr[idx]) * grid.InvSecondsPerYear;
        const float rhsV = bgSourceMS + ((axP + kD) * grid.WV[iXm]) + ((axM + kD) * grid.WV[iXp])
            + ((ayP + kD) * grid.WV[iYm]) + ((ayM + kD) * grid.WV[iYp]);
        const float rhsC = ((axP + kD) * grid.WC[iXm]) + ((axM + kD) * grid.WC[iXp])
            + ((ayP + kD) * grid.WC[iYm]) + ((ayM + kD) * grid.WC[iYp]);

        const float a00 = outAdv + (4.0f * kD) + kC;
        const float a01 = -kC * beta;
        const float a10 = -kC;
        const float a11 = outAdv + (4.0f * kD) + (kC * beta) + kF;
        const float invDet = 1.0f / ((a00 * a11) - (a01 * a10));

        const float newV = std::max(0.0f, ((a11 * rhsV) - (a01 * rhsC)) * invDet);
        const float newC = std::max(0.0f, ((-a10 * rhsV) + (a00 * rhsC)) * invDet);
        const float delta = std::abs(newV - grid.WV[idx]) + std::abs(newC - grid.WC[idx]);
        const float mag = std::max(newV + newC, 1e-8f);
        grid.WV[idx] = newV;
        grid.WC[idx] = newC;

        return delta / mag;
    }

    float SweepLfpmDirection(const LfpmGrid& grid,
                             int32_t pad_w,
                             int32_t pad_h,
                             bool reverse_y,
                             bool reverse_x) noexcept
    {
        const int32_t yStart = reverse_y ? (pad_h - 2) : 1;
        const int32_t yEnd = reverse_y ? 0 : (pad_h - 1);
        const int32_t yStep = reverse_y ? -1 : 1;
        const int32_t xStart = reverse_x ? (pad_w - 2) : 1;
        const int32_t xEnd = reverse_x ? 0 : (pad_w - 1);
        const int32_t xStep = reverse_x ? -1 : 1;
        float maxRel = 0.0f;

        for (int32_t iy = yStart; iy != yEnd; iy += yStep)
        {
            const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(pad_w);

            for (int32_t ix = xStart; ix != xEnd; ix += xStep)
            {
                maxRel = std::max(maxRel, UpdateLfpmCell(grid, rowBase + static_cast<size_t>(ix)));
            }
        }

        return maxRel;
    }

    void SolveSeasonLfpmNative(int32_t pad_w,
                               int32_t pad_h,
                               double dx_m,
                               double l_c_m,
                               double l_f_m,
                               double l_l_m,
                               double l_d_m,
                               double beta0,
                               double seconds_per_year,
                               std::span<const float> t_fine_c,
                               std::span<const float> ux_ms,
                               std::span<const float> uy_ms,
                               std::span<const float> coarse_flux_m2s,
                               std::span<const float> coarse_p_m_yr,
                               std::vector<float>& out_precip_m_yr)
    {
        const size_t count = static_cast<size_t>(pad_w) * static_cast<size_t>(pad_h);
        const float invDx = static_cast<float>(1.0 / dx_m);
        const float cloudSplit = static_cast<float>(std::clamp(l_f_m / l_l_m, 0.0, 0.5));
        const float invLc = static_cast<float>(1.0 / l_c_m);
        const float invLf = static_cast<float>(1.0 / l_f_m);
        const float dispCoeff = static_cast<float>(l_d_m) * invDx * invDx;
        const float gustSq = static_cast<float>(LfpmPhysicsConstants::k_GustWindReactionMS
                                                * LfpmPhysicsConstants::k_GustWindReactionMS);

        std::vector<float> wV(count, 0.0f);
        std::vector<float> wC(count, 0.0f);
        std::vector<float> kCVec(count, 0.0f);
        std::vector<float> kFVec(count, 0.0f);
        std::vector<float> kDVec(count, 0.0f);
        std::vector<float> betaVec(count, 0.0f);

        const math::FloatVector8 zeroF = math::FloatVector8::Zero();
        const math::FloatVector8 gustSqF = math::FloatVector8::Replicate(gustSq);
        const math::FloatVector8 splitF = math::FloatVector8::Replicate(cloudSplit);
        const math::FloatVector8 invLcF = math::FloatVector8::Replicate(invLc);
        const math::FloatVector8 invLfF = math::FloatVector8::Replicate(invLf);
        const math::FloatVector8 dispCoeffF = math::FloatVector8::Replicate(dispCoeff);
        size_t i = 0u;

        for (; i + k_FloatLanes <= count; i += k_FloatLanes)
        {
            const math::FloatVector8 ux = math::FloatVector8::Load(ux_ms.data() + i);
            const math::FloatVector8 uy = math::FloatVector8::Load(uy_ms.data() + i);
            const math::FloatVector8 uEff = ux.MultiplyAdd(ux, uy.MultiplyAdd(uy, gustSqF)).Sqrt();
            const math::FloatVector8 flux = math::FloatVector8::Load(coarse_flux_m2s.data() + i).Max(zeroF);
            const math::FloatVector8 fc = flux * splitF;

            ((flux - fc) / uEff).Store(wV.data() + i);
            (fc / uEff).Store(wC.data() + i);
            (uEff * invLcF).Store(kCVec.data() + i);
            (uEff * invLfF).Store(kFVec.data() + i);
            (uEff * dispCoeffF).Store(kDVec.data() + i);
        }

        for (; i < count; ++i)
        {
            const float ux = ux_ms[i];
            const float uy = uy_ms[i];
            const float uEff = std::sqrt((ux * ux) + (uy * uy) + gustSq);
            const float flux = std::max(0.0f, coarse_flux_m2s[i]);
            const float fc = flux * cloudSplit;
            wV[i] = (flux - fc) / uEff;
            wC[i] = fc / uEff;
            kCVec[i] = uEff * invLc;
            kFVec[i] = uEff * invLf;
            kDVec[i] = uEff * dispCoeff;
        }

        for (size_t j = 0u; j < count; ++j)
        {
            betaVec[j] = static_cast<float>(ComputeBeta(static_cast<double>(t_fine_c[j]), beta0));
        }

        const LfpmGrid grid
        {
            .PadW = pad_w,
            .InvDx = invDx,
            .InvSecondsPerYear = static_cast<float>(1.0 / seconds_per_year),
            .UxMs = ux_ms.data(),
            .UyMs = uy_ms.data(),
            .CoarsePMYr = coarse_p_m_yr.data(),
            .WV = wV.data(),
            .WC = wC.data(),
            .KC = kCVec.data(),
            .KF = kFVec.data(),
            .KD = kDVec.data(),
            .Beta = betaVec.data(),
        };

        for (int32_t sweep = 0; sweep < k_MaxLfpmSweeps; ++sweep)
        {
            float maxRel = SweepLfpmDirection(grid, pad_w, pad_h, false, false);
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, false, true));
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, true, false));
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, true, true));

            if (maxRel < k_LfpmRelTol)
            {
                break;
            }
        }

        out_precip_m_yr.resize(count);
        const math::FloatVector8 secPerYearF =
            math::FloatVector8::Replicate(static_cast<float>(seconds_per_year));
        size_t o = 0u;

        for (; o + k_FloatLanes <= count; o += k_FloatLanes)
        {
            const math::FloatVector8 kF = math::FloatVector8::Load(kFVec.data() + o);
            const math::FloatVector8 wcPos = math::FloatVector8::Load(wC.data() + o).Max(zeroF);

            (kF * wcPos * secPerYearF).Store(out_precip_m_yr.data() + o);
        }

        for (; o < count; ++o)
        {
            out_precip_m_yr[o] = kFVec[o] * std::max(0.0f, wC[o]) * static_cast<float>(seconds_per_year);
        }
    }

    float ComputeGeoDsCell(const GeoDsContext& ctx, int32_t ix, int32_t iy) noexcept
    {
        const size_t idx = (static_cast<size_t>(iy) * static_cast<size_t>(ctx.PadW))
            + static_cast<size_t>(ix);
        const float ue = ctx.WindEast[idx];
        const float un = ctx.WindNorth[idx];
        const float uMag = std::hypot(ue, un);

        if (uMag < 0.1f)
        {
            return ctx.CoarsePMYr[idx];
        }

        const float rx = ctx.DirX[idx];
        const float ry = ctx.DirY[idx];
        const float rz = ctx.DirZ[idx];
        const float eLen = std::hypot(-ry, rx);
        const float ex = (eLen > 1e-6f) ? (-ry / eLen) : 1.0f;
        const float ey = (eLen > 1e-6f) ? (rx / eLen) : 0.0f;
        const float nx = -rz * ey;
        const float ny = rz * ex;
        const float nz = (rx * ey) - (ry * ex);

        const float txX = ctx.Axes.TxX[idx];
        const float txY = ctx.Axes.TxY[idx];
        const float txZ = ctx.Axes.TxZ[idx];
        const float tyX = ctx.Axes.TyX[idx];
        const float tyY = ctx.Axes.TyY[idx];
        const float tyZ = ctx.Axes.TyZ[idx];

        const float h0 = ctx.HighPassM[idx];
        const float invUMag = 1.0f / uMag;
        const float uHatE = ue * invUMag;
        const float uHatN = un * invUMag;
        float wSum = 0.0f;
        float teiSum = 0.0f;

        for (int32_t a = 0; a < k_GeoDsAzimuthCount; ++a)
        {
            const float de = ctx.AzCos[static_cast<size_t>(a)];
            const float dn = ctx.AzSin[static_cast<size_t>(a)];
            const float align = -((de * uHatE) + (dn * uHatN));

            if (align <= 0.0f)
            {
                continue;
            }

            const float d3x = (ex * de) + (nx * dn);
            const float d3y = (ey * de) + (ny * dn);
            const float d3z = nz * dn;
            const float sx = (d3x * txX) + (d3y * txY) + (d3z * txZ);
            const float sy = (d3x * tyX) + (d3y * tyY) + (d3z * tyZ);
            const float invSNorm = 1.0f / std::max(std::hypot(sx, sy), 1e-6f);
            const float stepX = sx * invSNorm;
            const float stepY = sy * invSNorm;
            float maxSlope = -1.0f;

            for (int32_t st = 1; st <= ctx.MaxSteps; ++st)
            {
                const float stF = static_cast<float>(st);
                const int32_t qx = std::clamp(static_cast<int32_t>(std::lround(static_cast<float>(ix)
                                                                               + (stF * stepX))),
                                              0,
                                              ctx.PadW - 1);
                const int32_t qy = std::clamp(static_cast<int32_t>(std::lround(static_cast<float>(iy)
                                                                               + (stF * stepY))),
                                              0,
                                              ctx.PadH - 1);
                const size_t qIdx = (static_cast<size_t>(qy) * static_cast<size_t>(ctx.PadW))
                    + static_cast<size_t>(qx);
                const float slope = ((h0 - ctx.HighPassM[qIdx]) * ctx.InvDxM) / stF;
                maxSlope = std::max(maxSlope, slope);
            }

            const float w = align * align;
            wSum += w;
            teiSum += w * maxSlope;
        }

        const float tei = (wSum > 0.0f) ? (teiSum / wSum) : 0.0f;
        const float factor = std::clamp(std::exp(static_cast<float>(k_GeoDsBeta) * tei), 0.25f, 4.0f);

        return ctx.CoarsePMYr[idx] * factor;
    }

    void SolveSeasonGeoDsHighPass(const GeoDsContext& ctx, std::vector<float>& out_precip_m_yr)
    {
        const size_t count = static_cast<size_t>(ctx.PadW) * static_cast<size_t>(ctx.PadH);
        out_precip_m_yr.resize(count);

        for (int32_t iy = 0; iy < ctx.PadH; ++iy)
        {
            const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(ctx.PadW);

            for (int32_t ix = 0; ix < ctx.PadW; ++ix)
            {
                out_precip_m_yr[rowBase + static_cast<size_t>(ix)] = ComputeGeoDsCell(ctx, ix, iy);
            }
        }
    }
}
}
