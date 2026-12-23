#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_IO_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_IO_HPP
#include "BiomeCohesion.hpp"
#include "ClimateTypes.hpp"
#include "TileDownscale.hpp"
#include <cstdint>
#include <filesystem>
#include <span>

namespace planet::climate
{
/** Loads a continuum capture frame and area-averages elevation/connected-ocean down to target_order. */
[[nodiscard]] ClimateResult<ClimateMask> LoadMaskFromContinuumFrame(const std::filesystem::path& run_dir,
                                                                    int32_t frame_index,
                                                                    uint32_t target_order);

/** Loads raw float32 elev_km and uint8 connected_ocean files matching target_order. */
[[nodiscard]] ClimateResult<ClimateMask> LoadMaskFromRawFiles(const std::filesystem::path& elev_path,
                                                              const std::filesystem::path& ocean_path,
                                                              uint32_t target_order);

/** Builds a synthetic aquaplanet mask (all connected ocean, elev = -2 km). */
[[nodiscard]] ClimateMask BuildAquaplanetMask(const SphereMeshFV& mesh);

/** Builds a synthetic ocean mask with two small continents separated by a channel. */
[[nodiscard]] ClimateMask BuildTwoIslandMask(const SphereMeshFV& mesh);

/** Writes all M2 binary .f32 fields and climate_meta.json to out_dir. */
[[nodiscard]] ClimateError WriteClimateStateM2(const std::filesystem::path& out_dir,
                                               const SphereMeshFV& mesh,
                                               const ClimateMask& mask,
                                               const GenotypeParams& params,
                                               const ClimateStateM2& state);

/** Writes all M2 + M3 binary .f32 fields (physical units, no clipping) and climate_meta.json to out_dir. */
[[nodiscard]] ClimateError WriteClimateStateM3(const std::filesystem::path& out_dir,
                                               const SphereMeshFV& mesh,
                                               const ClimateMask& mask,
                                               const GenotypeParams& params,
                                               const ClimateStateM3& state);

/** Writes M4 biome cohesion fields and micro-facies flags to out_dir. */
[[nodiscard]] ClimateError WriteBiomeCohesionState(const std::filesystem::path& out_dir,
                                                   const BiomeCohesionParams& params,
                                                   const BiomeCohesionState& state);

/** Writes M4 fine-tile downscaling outputs and tile_meta.json to out_dir. */
[[nodiscard]] ClimateError WriteTileClimateOutput(const std::filesystem::path& out_dir,
                                                  const TileGridInput& input,
                                                  const TileClimateOutput& output,
                                                  double center_lat_deg,
                                                  double center_lon_deg);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_IO_HPP
