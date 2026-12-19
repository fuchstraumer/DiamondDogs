#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
#include "ErosionTypes.hpp"
#include <cstdint>
#include <span>

namespace planet::erosion
{
    struct LevelOutputs
    {
        std::vector<float> BedrockH;
        std::vector<float> SedimentH;
        std::vector<float> DrainArea;
        std::vector<float> WearH;
        std::vector<uint32_t> RockLayer;
        // 1 where the cell was ocean at the last step, else 0. The next level takes its coastline from it.
        std::vector<float> Ocean;
    };

    // Crops a sub-window around (roi_center_x, roi_center_y) in [0, 1]^2 from coarse_patch,
    // upsamples terrain state with a C2 cubic B-spline, resamples the coastline via an exact
    // Euclidean signed distance field, and injects coarse boundary drainage into EdgeInflow.
    [[nodiscard]] PatchData UpsampleCascadeLevel(const PatchData& coarse_patch,
                                                 const LevelOutputs& coarse_out,
                                                 double roi_center_x,
                                                 double roi_center_y,
                                                 int32_t zoom_factor,
                                                 int32_t fine_width,
                                                 int32_t fine_height,
                                                 int32_t fine_level,
                                                 double fine_u_octave);

    // Gives every initial ocean cell a seafloor (shelf, slope, abyss by distance to the coast, never shallower than the
    // input seafloor), and fills MarineSpillH with a Priority-Flood from the ocean cells. The shaders treat a cell as
    // ocean while the current sea level is above its MarineSpillH, so the shore follows the sea-level swing.
    // shape_floor is true on the base level only: a fine level keeps the evolved seafloor of the coarse level.
    void PrepareOceanFloor(PatchData& patch, double shelf_width_km, bool shape_floor);

    // Exact Barnes (2014) Priority-Flood from the cells where is_seed[i] != 0.
    // Seed cells keep initial_seed[i]; non-seed cells rise to max(base_heights[i], parent + eps).
    void ComputePriorityFlood(int32_t width,
                              int32_t height,
                              std::span<const float> base_heights,
                              std::span<const float> initial_seed,
                              std::span<const uint8_t> is_seed,
                              float eps,
                              std::span<float> out_filled);

    // Exact O(N) 2D Euclidean signed distance field (Felzenszwalb & Huttenlocher 2012).
    // Negative on ocean cells, positive on land cells.
    [[nodiscard]] std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height);

    // Adds blurred Gaussian fractal relief to land cells in patch.StartH before the erosion loop.
    // Fine levels (perturb_octaves > 1) scale the noise by the coarse slope.
    void ApplyInitialPerturbation(PatchData& patch,
                                  double perturb_m,
                                  double sea_level_offset_m,
                                  double sigma_perturb_px,
                                  int32_t perturb_octaves);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
