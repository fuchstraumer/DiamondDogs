#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_PATCH_TRANSFORMS_HPP
#define DIAMOND_DOGS_PLANET_GEN_PATCH_TRANSFORMS_HPP
#include "PatchTypes.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

// Pure, stateless CPU data transforms for L0 continuum -> L1 erosion patch extraction.
// Each transform takes explicit inputs and returns explicit outputs with no GPU or RHI dependency,
// so the same functions drive both the standalone CLI and ContentCompiler recipe kinds.
namespace planet::patch
{
    // Transform 1: loads a continuum capture frame (and frame - 1 for Eulerian dh/dt) from raw_frames.json + .f32 files.
    // Pass frame_index >= 0 to select by index, or frame_index < 0 to pick the frame closest to target_t_my.
    [[nodiscard]] PatchResult<ContinuumFrameData> LoadContinuumFrame(const std::filesystem::path& run_dir,
                                                                     int32_t frame_index,
                                                                     double target_t_my);

    // Transform 2a: global L0 connected-ocean flood on nested HEALPix.
    // Seeds from deep oceanic crust (thickness <= sea_basin_thick_km and elev < 0), or the lowest cell if none exist,
    // and BFS-floods across 8-connected HEALPix neighbors with elev < 0.
    // Enclosed below-sea continental rift basins return 0 (land / inland basin) instead of 1 (ocean).
    [[nodiscard]] ConnectedOceanStats FloodConnectedOceanSphere(uint32_t healpix_order,
                                                                std::span<const float> thickness_km,
                                                                std::span<const float> elev_above_sea_km,
                                                                float sea_basin_thick_km,
                                                                std::vector<uint8_t>& out_connected_ocean);

    // Transform 2b: 2D gnomonic patch connected-ocean flood.
    // Keeps only ocean cells (ocean_mask > 0.5) 4-connected to the outer border of the patch.
    [[nodiscard]] ConnectedOceanStats FloodConnectedOceanPatch(int32_t width,
                                                               int32_t height,
                                                               std::span<const float> ocean_mask,
                                                               std::vector<float>& out_connected_ocean);

    // Keeps the uplift that goes on in the next frame too: the smaller of the two rates where they have one sign, else 0. The
    // rate is the height change of a fixed cell, so a range that moves through the cell looks like fast uplift for one frame.
    void KeepLastingUplift(std::span<const float> next_rate, std::span<float> io_uplift);

    // Transform 2c: the ocean mask of the planet has cells of about 25 km. This moves its edge to the shore of the patch:
    // ground below the sea becomes ocean when a way of at most reach_px over such ground leads to the mask.
    void GrowOceanToShore(int32_t width,
                          int32_t height,
                          std::span<const float> start_m,
                          int32_t reach_px,
                          std::span<float> io_ocean);

    // Transform 2d: how cracked the rock at the surface is (log10 of joints per metre), for the cells under the patch; the others get
    // the rock of a young belt. Empty when the run does not have the channels.
    [[nodiscard]] PatchResult<std::vector<float>> LoadRockCracks(const std::filesystem::path& run_dir,
                                                                 const ContinuumFrameData& frame,
                                                                 const PatchGridSpec& spec);

    // Transform 3: gnomonic tangent-plane resampling from HEALPix (bilinear + half-cell Gaussian smoothing,
    // nematic double-angle fold strike averaging, terrane_id with bent edges).
    [[nodiscard]] PatchResult<PatchGrid2D> SampleGnomonicPatch(const ContinuumFrameData& frame,
                                                               const PatchGridSpec& spec);

    // Transform 4: external catchment routing on a wider context gnomonic grid (Barnes 2014 Priority-Flood + D8)
    // to compute per-pixel ring-1 edge_inflow_m2 entering the patch.
    [[nodiscard]] PatchResult<std::vector<float>> ComputeEdgeInflow(const ContinuumFrameData& frame,
                                                                    const PatchGridSpec& spec);

    // Transform 5: derives band_strength and fold_wavelength_km.
    [[nodiscard]] PatchError DeriveFoldFields(PatchGrid2D& io_patch);

    // Transform 6: the rock of each terrane in the patch, the thickness of its cover, and the soft seams (into KMult).
    void DeriveTerraneRock(const ContinuumFrameData& frame, const PatchGridSpec& spec, PatchGrid2D& io_patch);

    // Transform 7: the volcanoes that erupt in or near the patch during the erosion run.
    void PlacePatchEruptions(const ContinuumFrameData& frame, const PatchGridSpec& spec, PatchGrid2D& io_patch);

    // Convenience composition of transforms 1..7 into a complete erosion-ready PatchGrid2D.
    [[nodiscard]] PatchResult<PatchGrid2D> ExtractPatchPipeline(const std::filesystem::path& run_dir,
                                                                int32_t frame_index,
                                                                double target_t_my,
                                                                const PatchGridSpec& spec);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_PATCH_TRANSFORMS_HPP
