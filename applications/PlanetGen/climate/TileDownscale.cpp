#include "TileDownscale.hpp"
#include "ClimateMath.hpp"
#include "PatchTransforms.hpp"
#include "ClimateConstants.hpp"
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
    constexpr double k_GustWindReactionMS = 2.5;
    constexpr double k_GeoDsBeta = 16.0;
    constexpr double k_GeoDsMaxSearchKm = 60.0;
    constexpr int32_t k_GeoDsAzimuthCount = 16;
    constexpr double k_RatioMin = 0.1;
    constexpr double k_RatioMax = 20.0;
    constexpr int32_t k_MaxLfpmSweeps = 128;
    constexpr double k_LfpmRelTol = 1e-4;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr double k_EarthRadiusM = 6371000.0;

    constexpr std::array<std::array<int32_t, 3>, k_SeasonCount> k_SeasonMonths
    {
        std::array<int32_t, 3>{ 11, 0, 1 },
        std::array<int32_t, 3>{ 2, 3, 4 },
        std::array<int32_t, 3>{ 5, 6, 7 },
        std::array<int32_t, 3>{ 8, 9, 10 },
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

    struct SeasonCoarseFields
    {
        std::vector<float> TSl;
        std::vector<float> Precip;
        std::vector<float> Flux;
        std::vector<float> WindEast;
        std::vector<float> WindNorth;
        std::vector<float> Wind3x;
        std::vector<float> Wind3y;
        std::vector<float> Wind3z;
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
        std::vector<float> PAnnual;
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
        double DxM;
        int32_t MaxSteps;
        std::span<const float> HighPassM;
        std::span<const float> DirX;
        std::span<const float> DirY;
        std::span<const float> DirZ;
        const TileTangentAxes& Axes;
        std::span<const float> WindEast;
        std::span<const float> WindNorth;
        std::span<const float> CoarsePMYr;
    };

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
    TileTangentAxes BuildTileTangentAxes(const TileGridInput& tile_input, int32_t pad_w, int32_t pad_h);
    double SampleHealpixCorner(std::span<const float> field,
                               uint32_t order,
                               uint32_t face,
                               int32_t nside,
                               int32_t ix,
                               int32_t iy) noexcept;
    double SampleHealpixBilinear(std::span<const float> field,
                                 uint32_t order,
                                 double dx,
                                 double dy,
                                 double dz) noexcept;
    void ComputeDifference(std::span<const float> a, std::span<const float> b, std::span<float> out) noexcept;
    void SampleInteriorTemperature(const SphereMeshFV& coarse_mesh,
                                   const ClimateStateM3& coarse_state,
                                   const TileGridInput& tile_input,
                                   double lapse_rate_k_per_km,
                                   TileClimateOutput& io_out) noexcept;
    void AccumulateSeasonCoarse(const SphereMeshFV& coarse_mesh,
                                const ClimateStateM3& coarse_state,
                                const std::array<int32_t, 3>& months,
                                SeasonCoarseFields& out_coarse) noexcept;
    void ProjectPadWinds(const TileTangentAxes& axes,
                         std::span<const float> u3x,
                         std::span<const float> u3y,
                         std::span<const float> u3z,
                         std::span<float> out_ux,
                         std::span<float> out_uy) noexcept;
    void SampleSeasonToPad(const SphereMeshFV& coarse_mesh,
                           const TileGridInput& tile_input,
                           const TileTangentAxes& axes,
                           const SeasonCoarseFields& coarse,
                           double lapse_rate_k_per_km,
                           SeasonPadFields& io_pad) noexcept;
    void RescaleAndAccumulateSeason(const TileGridInput& tile_input,
                                    int32_t season_idx,
                                    SeasonPadFields& io_pad,
                                    std::span<float> io_annual_pad,
                                    TileClimateOutput& io_out) noexcept;
    void FinalizeTileSummary(const TileGridInput& tile_input,
                             SeasonPadFields& io_pad,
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

    for (int32_t iy = 0; iy < padH; ++iy)
    {
        const double ty = (static_cast<double>(iy) - halfPad) * tanStep;
        const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(padW);

        for (int32_t ix = 0; ix < padW; ++ix)
        {
            const double tx = (static_cast<double>(ix) - halfPad) * tanStep;
            const math::Double3 dir = (center + east * tx + north * ty).Normalized();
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

    io_input.ElevM.resize(padCount);

    for (size_t i = 0; i < padCount; ++i)
    {
        const double elevKm = SampleHealpixBilinear(frame.ElevationAboveSeaKm,
                                                    frame.Order,
                                                    static_cast<double>(io_input.DirX[i]),
                                                    static_cast<double>(io_input.DirY[i]),
                                                    static_cast<double>(io_input.DirZ[i]));
        io_input.ElevM[i] = static_cast<float>(elevKm * 1000.0);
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
    const size_t coarseN = static_cast<size_t>(coarse_mesh.CellCount);

    const bool invalidSizes = w <= 0 || h <= 0 || halo < 0 || tile_input.DxM <= 0.0
        || tile_input.Mode == DownscaleMode::Invalid || coarseN == 0u;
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
    const double beta0 = (1.0 - lCM / lLM) * (lLM / lFM - 1.0);

    const ClimateConstants pc = MakeClimateConstants(params);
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

    SampleInteriorTemperature(coarse_mesh, coarse_state, tile_input, pc.LapseRateKPerKm, out);

    SeasonPadFields pad{};
    pad.PAnnual.assign(padCount, 0.0f);
    pad.GFine.assign(padCount, 0.0f);
    pad.BlurA.assign(padCount, 0.0f);
    pad.BlurB.assign(padCount, 0.0f);

    // High-pass elevation for GeoDS mode (F17: zero coarse double-count).
    std::vector<float> highPassElevM(padCount, 0.0f);

    if (tile_input.Mode == DownscaleMode::GeoDsHighPass)
    {
        GaussianBlur2D(padW, padH, sigmaPx, tile_input.ElevM, pad.BlurA, pad.BlurB);
        ComputeDifference(tile_input.ElevM, pad.BlurA, highPassElevM);
    }

    const double maxSearchM = std::min(k_GeoDsMaxSearchKm * 1000.0,
                                       static_cast<double>(std::max(1, halo)) * tile_input.DxM);
    const int32_t maxGeoSteps = std::max(1, static_cast<int32_t>(std::floor(maxSearchM / tile_input.DxM)));
    const double smoothCoarsePx = std::min(0.4 * rawSigmaPx, 10.0);

    std::array<SeasonPadFields, k_SeasonCount> seasonPads{};

    const auto solveSeason = [&](int32_t /*worker_idx*/, int32_t season_idx)
    {
        const size_t sIdx = static_cast<size_t>(season_idx);
        SeasonCoarseFields localCoarse{};
        localCoarse.TSl.assign(coarseN, 0.0f);
        localCoarse.Precip.assign(coarseN, 0.0f);
        localCoarse.Flux.assign(coarseN, 0.0f);
        localCoarse.WindEast.assign(coarseN, 0.0f);
        localCoarse.WindNorth.assign(coarseN, 0.0f);
        localCoarse.Wind3x.assign(coarseN, 0.0f);
        localCoarse.Wind3y.assign(coarseN, 0.0f);
        localCoarse.Wind3z.assign(coarseN, 0.0f);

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

        AccumulateSeasonCoarse(coarse_mesh, coarse_state, k_SeasonMonths[sIdx], localCoarse);
        SampleSeasonToPad(coarse_mesh, tile_input, axes, localCoarse, pc.LapseRateKPerKm, localPad);

        // Lightly smooth coarse-derived fields across half a coarse cell to eliminate HEALPix diamond facets.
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
                tile_input.DxM,
                maxGeoSteps,
                highPassElevM,
                tile_input.DirX,
                tile_input.DirY,
                tile_input.DirZ,
                axes,
                localPad.Ue,
                localPad.Un,
                localPad.PCoarse,
            };
            SolveSeasonGeoDsHighPass(geoCtx, localPad.PRaw);
        }

        // B3: smooth scale-separated Gaussian rescale (Eq. 6.1, no per-tile scalar seams).
        GaussianBlur2D(padW, padH, sigmaPx, localPad.PCoarse, localPad.GCoarse, localPad.BlurB);
        GaussianBlur2D(padW, padH, sigmaPx, localPad.PRaw, localPad.GFine, localPad.BlurB);
    };

    ParallelFor(k_SeasonCount, k_SeasonCount, solveSeason);

    for (int32_t s = 0; s < k_SeasonCount; ++s)
    {
        RescaleAndAccumulateSeason(tile_input, s, seasonPads[static_cast<size_t>(s)], pad.PAnnual, out);
    }

    GaussianBlur2D(padW, padH, sigmaPx, pad.PAnnual, pad.GFine, pad.BlurB);
    FinalizeTileSummary(tile_input, pad, out);
    out.SolveTimeMs = ElapsedMs(tStart);

    return out;
}

namespace
{
    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    TileTangentAxes BuildTileTangentAxes(const TileGridInput& tile_input, int32_t pad_w, int32_t pad_h)
    {
        const size_t padCount = static_cast<size_t>(pad_w) * static_cast<size_t>(pad_h);
        TileTangentAxes axes{};
        axes.TxX.assign(padCount, 0.0f);
        axes.TxY.assign(padCount, 0.0f);
        axes.TxZ.assign(padCount, 0.0f);
        axes.TyX.assign(padCount, 0.0f);
        axes.TyY.assign(padCount, 0.0f);
        axes.TyZ.assign(padCount, 0.0f);

        for (int32_t iy = 0; iy < pad_h; ++iy)
        {
            const size_t rowBase = static_cast<size_t>(iy) * static_cast<size_t>(pad_w);
            const size_t ymBase = static_cast<size_t>(std::max(0, iy - 1)) * static_cast<size_t>(pad_w);
            const size_t ypBase = static_cast<size_t>(std::min(pad_h - 1, iy + 1))
                * static_cast<size_t>(pad_w);

            for (int32_t ix = 0; ix < pad_w; ++ix)
            {
                const size_t idx = rowBase + static_cast<size_t>(ix);
                const size_t iXm = rowBase + static_cast<size_t>(std::max(0, ix - 1));
                const size_t iXp = rowBase + static_cast<size_t>(std::min(pad_w - 1, ix + 1));
                const size_t iYm = ymBase + static_cast<size_t>(ix);
                const size_t iYp = ypBase + static_cast<size_t>(ix);

                const math::Double3 dx{ static_cast<double>(tile_input.DirX[iXp] - tile_input.DirX[iXm]),
                                        static_cast<double>(tile_input.DirY[iXp] - tile_input.DirY[iXm]),
                                        static_cast<double>(tile_input.DirZ[iXp] - tile_input.DirZ[iXm]) };
                const math::Double3 tx = dx * (1.0 / std::max(dx.Length(), 1e-12));
                axes.TxX[idx] = static_cast<float>(tx.x);
                axes.TxY[idx] = static_cast<float>(tx.y);
                axes.TxZ[idx] = static_cast<float>(tx.z);

                const math::Double3 dy{ static_cast<double>(tile_input.DirX[iYp] - tile_input.DirX[iYm]),
                                        static_cast<double>(tile_input.DirY[iYp] - tile_input.DirY[iYm]),
                                        static_cast<double>(tile_input.DirZ[iYp] - tile_input.DirZ[iYm]) };
                const math::Double3 ty = dy * (1.0 / std::max(dy.Length(), 1e-12));
                axes.TyX[idx] = static_cast<float>(ty.x);
                axes.TyY[idx] = static_cast<float>(ty.y);
                axes.TyZ[idx] = static_cast<float>(ty.z);
            }
        }

        return axes;
    }

    double SampleHealpixCorner(std::span<const float> field,
                               uint32_t order,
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

            return static_cast<double>(field[geo::HealpixFromFacePixel(px, order)]);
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
            + (dX - baseDir) * ((rawX - cx) * stepScale)
            + (dY - baseDir) * ((rawY - cy) * stepScale);

        return static_cast<double>(field[geo::HealpixNestedIndex(approxDir, order)]);
    }

    double SampleHealpixBilinear(std::span<const float> field,
                                 uint32_t order,
                                 double dx,
                                 double dy,
                                 double dz) noexcept
    {
        const geo::HealpixFacePoint fp = geo::HealpixDirectionToFace(math::Double3{ dx, dy, dz });
        const int32_t nside = static_cast<int32_t>(1u << order);
        const double gx = fp.X * static_cast<double>(nside) - 0.5;
        const double gy = fp.Y * static_cast<double>(nside) - 0.5;
        const int32_t x0 = static_cast<int32_t>(std::floor(gx));
        const int32_t y0 = static_cast<int32_t>(std::floor(gy));
        const double tx = gx - static_cast<double>(x0);
        const double ty = gy - static_cast<double>(y0);

        const double v00 = SampleHealpixCorner(field, order, fp.Face, nside, x0, y0);
        const double v10 = SampleHealpixCorner(field, order, fp.Face, nside, x0 + 1, y0);
        const double v01 = SampleHealpixCorner(field, order, fp.Face, nside, x0, y0 + 1);
        const double v11 = SampleHealpixCorner(field, order, fp.Face, nside, x0 + 1, y0 + 1);
        const double v0 = v00 + tx * (v10 - v00);
        const double v1 = v01 + tx * (v11 - v01);

        return v0 + ty * (v1 - v0);
    }

    void ComputeDifference(std::span<const float> a, std::span<const float> b, std::span<float> out) noexcept
    {
        const size_t n = a.size();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            (math::FloatVector8::Load(a.data() + i) - math::FloatVector8::Load(b.data() + i))
                .Store(out.data() + i);
        }

        for (; i < n; ++i)
        {
            out[i] = a[i] - b[i];
        }
    }

    void SampleInteriorTemperature(const SphereMeshFV& coarse_mesh,
                                   const ClimateStateM3& coarse_state,
                                   const TileGridInput& tile_input,
                                   double lapse_rate_k_per_km,
                                   TileClimateOutput& io_out) noexcept
    {
        // B1: smoothly interpolate coarse sea-level temperature and apply lapse rate once (F19).
        const int32_t w = tile_input.Width;
        const int32_t h = tile_input.Height;
        const int32_t halo = tile_input.HaloCells;
        const int32_t padW = w + 2 * halo;

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const size_t padRow = static_cast<size_t>(iy + halo) * static_cast<size_t>(padW);
            const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);

            for (int32_t ix = 0; ix < w; ++ix)
            {
                const size_t pIdx = padRow + static_cast<size_t>(ix + halo);
                const size_t iIdx = outRow + static_cast<size_t>(ix);
                const double tSl = SampleHealpixBilinear(coarse_state.Base.TempSeaLevelC,
                                                         coarse_mesh.Order,
                                                         static_cast<double>(tile_input.DirX[pIdx]),
                                                         static_cast<double>(tile_input.DirY[pIdx]),
                                                         static_cast<double>(tile_input.DirZ[pIdx]));
                const double elevPosKm = std::max(0.0, static_cast<double>(tile_input.ElevM[pIdx]) * 0.001);
                io_out.TempSeaLevelC[iIdx] = static_cast<float>(tSl);
                io_out.TempMeanC[iIdx] = static_cast<float>(tSl - lapse_rate_k_per_km * elevPosKm);
            }
        }
    }

    void AccumulateSeasonCoarse(const SphereMeshFV& coarse_mesh,
                                const ClimateStateM3& coarse_state,
                                const std::array<int32_t, 3>& months,
                                SeasonCoarseFields& out_coarse) noexcept
    {
        const size_t n = static_cast<size_t>(coarse_mesh.CellCount);
        const math::FloatVector8 inv3 = math::FloatVector8::Replicate(1.0f / 3.0f);
        const size_t m0 = static_cast<size_t>(months[0]) * n;
        const size_t m1 = static_cast<size_t>(months[1]) * n;
        const size_t m2 = static_cast<size_t>(months[2]) * n;
        const float* tSlBase = coarse_state.Base.TempSeaLevelC.data();
        const float* tMeanBase = coarse_state.Base.TempMeanC.data();
        const float* tMon = coarse_state.Base.TempMonthlyC.data();
        const float* pMon = coarse_state.Moisture.PrecipMonthlyMYr.data();
        const float* vFlux = coarse_state.Moisture.VapourFluxMonthlyM2S.data();
        const float* cFlux = coarse_state.Moisture.CloudFluxMonthlyM2S.data();
        const float* wEast = coarse_state.Base.Winds.WindEast.data();
        const float* wNorth = coarse_state.Base.Winds.WindNorth.data();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 tOffset = math::FloatVector8::Load(tSlBase + i)
                - math::FloatVector8::Load(tMeanBase + i);
            const math::FloatVector8 tSum = math::FloatVector8::Load(tMon + m0 + i)
                + math::FloatVector8::Load(tMon + m1 + i)
                + math::FloatVector8::Load(tMon + m2 + i);
            (tOffset + tSum * inv3).Store(out_coarse.TSl.data() + i);

            const math::FloatVector8 pSum = math::FloatVector8::Load(pMon + m0 + i)
                + math::FloatVector8::Load(pMon + m1 + i)
                + math::FloatVector8::Load(pMon + m2 + i);
            (pSum * inv3).Store(out_coarse.Precip.data() + i);

            const math::FloatVector8 fSum = (math::FloatVector8::Load(vFlux + m0 + i)
                                             + math::FloatVector8::Load(cFlux + m0 + i))
                + (math::FloatVector8::Load(vFlux + m1 + i) + math::FloatVector8::Load(cFlux + m1 + i))
                + (math::FloatVector8::Load(vFlux + m2 + i) + math::FloatVector8::Load(cFlux + m2 + i));
            (fSum * inv3).Store(out_coarse.Flux.data() + i);

            const math::FloatVector8 ueSum = math::FloatVector8::Load(wEast + m0 + i)
                + math::FloatVector8::Load(wEast + m1 + i)
                + math::FloatVector8::Load(wEast + m2 + i);
            (ueSum * inv3).Store(out_coarse.WindEast.data() + i);

            const math::FloatVector8 unSum = math::FloatVector8::Load(wNorth + m0 + i)
                + math::FloatVector8::Load(wNorth + m1 + i)
                + math::FloatVector8::Load(wNorth + m2 + i);
            (unSum * inv3).Store(out_coarse.WindNorth.data() + i);
        }

        for (; i < n; ++i)
        {
            const double tOffset = static_cast<double>(tSlBase[i]) - static_cast<double>(tMeanBase[i]);
            const double inv3D = 1.0 / 3.0;
            const double tSum = static_cast<double>(tMon[m0 + i]) + static_cast<double>(tMon[m1 + i])
                + static_cast<double>(tMon[m2 + i]);
            const double pSum = static_cast<double>(pMon[m0 + i]) + static_cast<double>(pMon[m1 + i])
                + static_cast<double>(pMon[m2 + i]);
            const double fSum = static_cast<double>(vFlux[m0 + i]) + static_cast<double>(cFlux[m0 + i])
                + static_cast<double>(vFlux[m1 + i]) + static_cast<double>(cFlux[m1 + i])
                + static_cast<double>(vFlux[m2 + i]) + static_cast<double>(cFlux[m2 + i]);
            const double ueSum = static_cast<double>(wEast[m0 + i]) + static_cast<double>(wEast[m1 + i])
                + static_cast<double>(wEast[m2 + i]);
            const double unSum = static_cast<double>(wNorth[m0 + i]) + static_cast<double>(wNorth[m1 + i])
                + static_cast<double>(wNorth[m2 + i]);

            out_coarse.TSl[i] = static_cast<float>(tOffset + tSum * inv3D);
            out_coarse.Precip[i] = static_cast<float>(pSum * inv3D);
            out_coarse.Flux[i] = static_cast<float>(fSum * inv3D);
            out_coarse.WindEast[i] = static_cast<float>(ueSum * inv3D);
            out_coarse.WindNorth[i] = static_cast<float>(unSum * inv3D);
        }

        ProjectTangentToCartesian(coarse_mesh,
                                  out_coarse.WindEast,
                                  out_coarse.WindNorth,
                                  out_coarse.Wind3x,
                                  out_coarse.Wind3y,
                                  out_coarse.Wind3z);
    }

    void ProjectPadWinds(const TileTangentAxes& axes,
                         std::span<const float> u3x,
                         std::span<const float> u3y,
                         std::span<const float> u3z,
                         std::span<float> out_ux,
                         std::span<float> out_uy) noexcept
    {
        const size_t n = u3x.size();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 vx = math::FloatVector8::Load(u3x.data() + i);
            const math::FloatVector8 vy = math::FloatVector8::Load(u3y.data() + i);
            const math::FloatVector8 vz = math::FloatVector8::Load(u3z.data() + i);

            const math::FloatVector8 ux = vx.MultiplyAdd(
                math::FloatVector8::Load(axes.TxX.data() + i),
                vy.MultiplyAdd(math::FloatVector8::Load(axes.TxY.data() + i),
                               vz * math::FloatVector8::Load(axes.TxZ.data() + i)));
            const math::FloatVector8 uy = vx.MultiplyAdd(
                math::FloatVector8::Load(axes.TyX.data() + i),
                vy.MultiplyAdd(math::FloatVector8::Load(axes.TyY.data() + i),
                               vz * math::FloatVector8::Load(axes.TyZ.data() + i)));

            ux.Store(out_ux.data() + i);
            uy.Store(out_uy.data() + i);
        }

        for (; i < n; ++i)
        {
            out_ux[i] = u3x[i] * axes.TxX[i] + u3y[i] * axes.TxY[i] + u3z[i] * axes.TxZ[i];
            out_uy[i] = u3x[i] * axes.TyX[i] + u3y[i] * axes.TyY[i] + u3z[i] * axes.TyZ[i];
        }
    }

    void SampleSeasonToPad(const SphereMeshFV& coarse_mesh,
                           const TileGridInput& tile_input,
                           const TileTangentAxes& axes,
                           const SeasonCoarseFields& coarse,
                           double lapse_rate_k_per_km,
                           SeasonPadFields& io_pad) noexcept
    {
        const size_t padCount = tile_input.DirX.size();
        const uint32_t order = coarse_mesh.Order;
        std::vector<float>& u3x = io_pad.GCoarse;
        std::vector<float>& u3y = io_pad.GFine;
        std::vector<float>& u3z = io_pad.BlurA;

        for (size_t i = 0; i < padCount; ++i)
        {
            const double dx = static_cast<double>(tile_input.DirX[i]);
            const double dy = static_cast<double>(tile_input.DirY[i]);
            const double dz = static_cast<double>(tile_input.DirZ[i]);
            const double tSl = SampleHealpixBilinear(coarse.TSl, order, dx, dy, dz);
            const double elevPosKm = std::max(0.0, static_cast<double>(tile_input.ElevM[i]) * 0.001);

            io_pad.TFine[i] = static_cast<float>(tSl - lapse_rate_k_per_km * elevPosKm);
            io_pad.PCoarse[i] = static_cast<float>(
                std::max(0.0, SampleHealpixBilinear(coarse.Precip, order, dx, dy, dz)));
            io_pad.Flux[i] = static_cast<float>(
                std::max(0.0, SampleHealpixBilinear(coarse.Flux, order, dx, dy, dz)));
            io_pad.Ue[i] = static_cast<float>(SampleHealpixBilinear(coarse.WindEast, order, dx, dy, dz));
            io_pad.Un[i] = static_cast<float>(SampleHealpixBilinear(coarse.WindNorth, order, dx, dy, dz));
            u3x[i] = static_cast<float>(SampleHealpixBilinear(coarse.Wind3x, order, dx, dy, dz));
            u3y[i] = static_cast<float>(SampleHealpixBilinear(coarse.Wind3y, order, dx, dy, dz));
            u3z[i] = static_cast<float>(SampleHealpixBilinear(coarse.Wind3z, order, dx, dy, dz));
        }

        ProjectPadWinds(axes, u3x, u3y, u3z, io_pad.Ux, io_pad.Uy);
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
        const math::FloatVector8 minRatio = math::FloatVector8::Replicate(static_cast<float>(k_RatioMin));
        const math::FloatVector8 maxRatio = math::FloatVector8::Replicate(static_cast<float>(k_RatioMax));
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 quarter = math::FloatVector8::Replicate(0.25f);
        size_t i = 0;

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
            const double denom = std::max(static_cast<double>(io_pad.GFine[i]), 1e-6);
            const double ratio = std::clamp(static_cast<double>(io_pad.GCoarse[i]) / denom,
                                            k_RatioMin,
                                            k_RatioMax);
            const double rawFinal = std::max(0.0, static_cast<double>(io_pad.PRaw[i]) * ratio);
            const float pFinal = static_cast<float>(rawFinal);

            io_pad.BlurA[i] = pFinal;
            io_annual_pad[i] += 0.25f * pFinal;
        }

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const size_t padRow = static_cast<size_t>(iy + halo) * static_cast<size_t>(padW)
                + static_cast<size_t>(halo);
            const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);
            int32_t ix = 0;

            for (; ix + k_FloatLanes <= w; ix += k_FloatLanes)
            {
                const math::FloatVector8 pFinal = math::FloatVector8::Load(io_pad.BlurA.data() + padRow + ix);
                const math::FloatVector8 pCoarse =
                    math::FloatVector8::Load(io_pad.PCoarse.data() + padRow + ix);

                pFinal.Store(io_out.SeasonalPrecipMYr.data() + sBase + outRow + ix);
                const math::FloatVector8 curAnn =
                    math::FloatVector8::Load(io_out.PrecipAnnualMYr.data() + outRow + ix);
                quarter.MultiplyAdd(pFinal, curAnn)
                    .Store(io_out.PrecipAnnualMYr.data() + outRow + ix);
                const math::FloatVector8 curCoarse =
                    math::FloatVector8::Load(io_out.PrecipCoarseMYr.data() + outRow + ix);
                quarter.MultiplyAdd(pCoarse, curCoarse)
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
                             SeasonPadFields& io_pad,
                             TileClimateOutput& io_out) noexcept
    {
        const int32_t w = tile_input.Width;
        const int32_t h = tile_input.Height;
        const int32_t halo = tile_input.HaloCells;
        const int32_t padW = w + 2 * halo;
        const size_t innerCount = static_cast<size_t>(w) * static_cast<size_t>(h);

        for (int32_t iy = 0; iy < h; ++iy)
        {
            const size_t padRow = static_cast<size_t>(iy + halo) * static_cast<size_t>(padW);
            const size_t outRow = static_cast<size_t>(iy) * static_cast<size_t>(w);

            for (int32_t ix = 0; ix < w; ++ix)
            {
                const size_t pIdx = padRow + static_cast<size_t>(ix + halo);
                const size_t iIdx = outRow + static_cast<size_t>(ix);
                const double pAnn = static_cast<double>(io_out.PrecipAnnualMYr[iIdx]);
                const double gAnn = static_cast<double>(io_pad.GFine[pIdx]);
                io_out.RainAnomalyLog[iIdx] = static_cast<float>(
                    std::log(std::max(pAnn, 1e-4)) - std::log(std::max(gAnn, 1e-4)));

                double pSum = 0.0;
                double pMax = 0.0;

                for (size_t s = 0; s < static_cast<size_t>(k_SeasonCount); ++s)
                {
                    const double ps = static_cast<double>(io_out.SeasonalPrecipMYr[s * innerCount + iIdx]);
                    pSum += ps;
                    pMax = std::max(pMax, ps);
                }

                io_out.FloodRainShare[iIdx] = (pSum > 1e-6)
                    ? static_cast<float>(std::clamp(pMax / pSum, 0.25, 1.0))
                    : 0.25f;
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

        // Add L0-balanced moisture recharge (P_coarse) so flat tiles stay in equilibrium
        // instead of decaying exponentially away from the outer halo boundary.
        const float bgSourceMS = std::max(0.0f, grid.CoarsePMYr[idx]) * grid.InvSecondsPerYear;
        const float rhsV = bgSourceMS + (axP + kD) * grid.WV[iXm] + (axM + kD) * grid.WV[iXp]
            + (ayP + kD) * grid.WV[iYm] + (ayM + kD) * grid.WV[iYp];
        const float rhsC = (axP + kD) * grid.WC[iXm] + (axM + kD) * grid.WC[iXp]
            + (ayP + kD) * grid.WC[iYm] + (ayM + kD) * grid.WC[iYp];

        const float a00 = outAdv + 4.0f * kD + kC;
        const float a01 = -kC * beta;
        const float a10 = -kC;
        const float a11 = outAdv + 4.0f * kD + kC * beta + kF;
        const float invDet = 1.0f / (a00 * a11 - a01 * a10);

        const float newV = std::max(0.0f, (a11 * rhsV - a01 * rhsC) * invDet);
        const float newC = std::max(0.0f, (-a10 * rhsV + a00 * rhsC) * invDet);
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
        const float invDxSq = invDx * invDx;
        const float cloudSplit = static_cast<float>(std::clamp(l_f_m / l_l_m, 0.0, 0.5));
        const float invLc = static_cast<float>(1.0 / l_c_m);
        const float invLf = static_cast<float>(1.0 / l_f_m);
        const float dispCoeff = static_cast<float>(l_d_m) * invDxSq;

        std::vector<float> wV(count, 0.0f);
        std::vector<float> wC(count, 0.0f);
        std::vector<float> kCVec(count, 0.0f);
        std::vector<float> kFVec(count, 0.0f);
        std::vector<float> kDVec(count, 0.0f);
        std::vector<float> betaVec(count, 0.0f);

        const math::FloatVector8 zeroF = math::FloatVector8::Zero();
        const float gustSq = static_cast<float>(k_GustWindReactionMS * k_GustWindReactionMS);
        const math::FloatVector8 gustSqF = math::FloatVector8::Replicate(gustSq);
        const math::FloatVector8 splitF = math::FloatVector8::Replicate(cloudSplit);
        const math::FloatVector8 invLcF = math::FloatVector8::Replicate(invLc);
        const math::FloatVector8 invLfF = math::FloatVector8::Replicate(invLf);
        const math::FloatVector8 dispCoeffF = math::FloatVector8::Replicate(dispCoeff);
        size_t i = 0;

        for (; i + k_FloatLanes <= count; i += k_FloatLanes)
        {
            const math::FloatVector8 ux = math::FloatVector8::Load(ux_ms.data() + i);
            const math::FloatVector8 uy = math::FloatVector8::Load(uy_ms.data() + i);
            const math::FloatVector8 uEff = ux.MultiplyAdd(ux, uy.MultiplyAdd(uy, gustSqF)).Sqrt();
            const math::FloatVector8 flux = math::FloatVector8::Load(coarse_flux_m2s.data() + i).Max(zeroF);
            const math::FloatVector8 fc = flux * splitF;
            const math::FloatVector8 fv = flux - fc;

            (fv / uEff).Store(wV.data() + i);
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

        for (size_t j = 0; j < count; ++j)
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

        const float relTolF = static_cast<float>(k_LfpmRelTol);

        for (int32_t sweep = 0; sweep < k_MaxLfpmSweeps; ++sweep)
        {
            // Alternating 4-direction Gauss-Seidel sweeps handle any curved wind field without tile rotation.
            float maxRel = SweepLfpmDirection(grid, pad_w, pad_h, false, false);
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, false, true));
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, true, false));
            maxRel = std::max(maxRel, SweepLfpmDirection(grid, pad_w, pad_h, true, true));

            if (maxRel < relTolF)
            {
                break;
            }
        }

        out_precip_m_yr.resize(count);
        const math::FloatVector8 secPerYearF = math::FloatVector8::Replicate(static_cast<float>(seconds_per_year));
        size_t o = 0;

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
        const size_t idx = static_cast<size_t>(iy) * static_cast<size_t>(ctx.PadW) + static_cast<size_t>(ix);
        const double ue = static_cast<double>(ctx.WindEast[idx]);
        const double un = static_cast<double>(ctx.WindNorth[idx]);
        const double uMag = std::hypot(ue, un);

        if (uMag < 0.1)
        {
            return ctx.CoarsePMYr[idx];
        }

        // Local east/north tangent vectors to keep azimuths global (no tile rotation seam).
        const math::Double3 radial{ ctx.DirX[idx], ctx.DirY[idx], ctx.DirZ[idx] };
        const double eLen = std::hypot(-radial.y, radial.x);
        const math::Double3 east = (eLen > 1e-8)
            ? math::Double3{ -radial.y / eLen, radial.x / eLen, 0.0 }
            : math::Double3{ 1.0, 0.0, 0.0 };
        const math::Double3 north = radial.Cross(east);
        const math::Double3 tx{ ctx.Axes.TxX[idx], ctx.Axes.TxY[idx], ctx.Axes.TxZ[idx] };
        const math::Double3 ty{ ctx.Axes.TyX[idx], ctx.Axes.TyY[idx], ctx.Axes.TyZ[idx] };

        const double h0 = static_cast<double>(ctx.HighPassM[idx]);
        const double uHatE = ue / uMag;
        const double uHatN = un / uMag;
        double wSum = 0.0;
        double teiSum = 0.0;

        for (int32_t a = 0; a < k_GeoDsAzimuthCount; ++a)
        {
            const double ang = (2.0 * std::numbers::pi * static_cast<double>(a))
                / static_cast<double>(k_GeoDsAzimuthCount);
            const double de = std::cos(ang);
            const double dn = std::sin(ang);
            // Upwind weight: positive when searching into the incoming wind (-u_hat).
            const double align = -(de * uHatE + dn * uHatN);

            if (align <= 0.0)
            {
                continue;
            }

            const math::Double3 dir3 = east * de + north * dn;
            const double sx = dir3.Dot(tx);
            const double sy = dir3.Dot(ty);
            const double sNorm = std::max(std::hypot(sx, sy), 1e-8);
            const double stepX = sx / sNorm;
            const double stepY = sy / sNorm;

            double maxSlope = -1.0;

            for (int32_t st = 1; st <= ctx.MaxSteps; ++st)
            {
                const int32_t qx = std::clamp(static_cast<int32_t>(std::llround(ix + st * stepX)),
                                              0,
                                              ctx.PadW - 1);
                const int32_t qy = std::clamp(static_cast<int32_t>(std::llround(iy + st * stepY)),
                                              0,
                                              ctx.PadH - 1);
                const size_t qIdx = static_cast<size_t>(qy) * static_cast<size_t>(ctx.PadW)
                    + static_cast<size_t>(qx);
                const double slope = (h0 - static_cast<double>(ctx.HighPassM[qIdx]))
                    / (static_cast<double>(st) * ctx.DxM);
                maxSlope = std::max(maxSlope, slope);
            }

            const double w = align * align;
            wSum += w;
            teiSum += w * maxSlope;
        }

        const double tei = (wSum > 0.0) ? (teiSum / wSum) : 0.0;
        const double factor = std::clamp(std::exp(k_GeoDsBeta * tei), 0.25, 4.0);

        return static_cast<float>(static_cast<double>(ctx.CoarsePMYr[idx]) * factor);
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
