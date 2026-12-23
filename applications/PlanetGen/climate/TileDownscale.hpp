#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_TILE_DOWNSCALE_HPP
#define DIAMOND_DOGS_PLANET_GEN_TILE_DOWNSCALE_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <filesystem>
#include <vector>

namespace planet::climate
{
enum class DownscaleMode : uint8_t
{
    Invalid = 0,
    LfpmNative = 1,
    GeoDsHighPass = 2,
};

struct TileGridInput
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
    int32_t HaloCells{ 0 };
    double DxM{ 3000.0 };
    DownscaleMode Mode{ DownscaleMode::LfpmNative };
    double CondensationLengthKm{ 25.0 };
    double FalloutLengthKm{ 25.0 };
    double DispersionLengthKm{ 10.0 };
    bool EnforceCoarseCellMean{ false };

    // Padded arrays of size (Width + 2 * HaloCells) * (Height + 2 * HaloCells).
    std::vector<float> DirX;
    std::vector<float> DirY;
    std::vector<float> DirZ;
    std::vector<float> ElevM;
};

struct TileClimateOutput
{
    int32_t Width{ 0 };
    int32_t Height{ 0 };
    double SolveTimeMs{ 0.0 };

    // Interior arrays of size Width * Height.
    std::vector<float> PrecipAnnualMYr;
    std::vector<float> PrecipCoarseMYr;
    std::vector<float> TempMeanC;
    std::vector<float> TempSeaLevelC;
    std::vector<float> FloodRainShare;
    std::vector<float> RainAnomalyLog;

    // 4 seasons (DJF, MAM, JJA, SON), row-major [season * Width * Height + cell].
    std::vector<float> SeasonalPrecipMYr;
};

/** Builds a gnomonic tangent-plane padded grid centered at (center_lat_deg, center_lon_deg). */
[[nodiscard]] ClimateResult<TileGridInput> BuildGnomonicTileGrid(double center_lat_deg,
                                                                 double center_lon_deg,
                                                                 double size_km,
                                                                 int32_t inner_size,
                                                                 int32_t halo_cells,
                                                                 DownscaleMode mode);

/** Samples fine terrain elevation (in meters) from a continuum capture frame onto io_input.ElevM. */
[[nodiscard]] ClimateError SampleElevFromContinuumFrame(const std::filesystem::path& run_dir,
                                                      int32_t frame_index,
                                                      TileGridInput& io_input);

/** Downscales coarse M3 global climate onto a padded tile grid without per-tile rotation or scalar seams. */
[[nodiscard]] ClimateResult<TileClimateOutput> DownscaleTileClimate(const SphereMeshFV& coarse_mesh,
                                                                    const ClimateStateM3& coarse_state,
                                                                    const GenotypeParams& params,
                                                                    const TileGridInput& tile_input);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_TILE_DOWNSCALE_HPP
