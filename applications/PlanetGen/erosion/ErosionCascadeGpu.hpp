#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_GPU_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_GPU_HPP
#include "ErosionTypes.hpp"
#include <cstdint>

struct HeadlessBoot;

namespace planet::erosion
{
    struct LevelOutputs;
    struct LevelStart;

    // Adds blurred fractal relief to the land cells of patch.StartH on the GPU, before the erosion loop. Fine levels
    // (perturb_octaves > 1) scale the noise by the coarse slope.
    [[nodiscard]] bool RunGpuPerturbation(HeadlessBoot& boot,
                                          const UniformsHost& uniforms,
                                          PatchData& patch,
                                          double perturb_m,
                                          double sea_level_offset_m,
                                          double sigma_perturb_px,
                                          int32_t perturb_octaves,
                                          double start_relief_m,
                                          bool world_noise);

    // Crops a fine_size x fine_size window around (roi_x, roi_y) in [0, 1]^2 of the coarse level, at zoom times the
    // coarse resolution. The GPU upsamples the coarse state with a cubic B-spline and takes the coastline from the
    // signed distance field of the coarse level's ocean at that time. The host adds the fine fold octave.
    [[nodiscard]] bool UpsampleCascadeLevel(HeadlessBoot& boot,
                                            const PatchData& coarse_patch,
                                            const LevelStart& coarse_start,
                                            int32_t level,
                                            int32_t zoom,
                                            int32_t fine_size,
                                            double roi_x,
                                            double roi_y,
                                            double fine_u_octave,
                                            double level_bend,
                                            PatchData& out_fine);

    // How a node hangs under the level above it.
    struct ParentLink
    {
        // The node covers the last SpanYr years of its parent's run.
        double SpanYr;
        // Coarse cells per anchor block side; 0 = the node may drift from its parent's heights.
        int32_t AnchorBlock;
        // RunOptions::AnchorRock
        double AnchorRock;
        // false = debug, the border keeps its start height.
        bool EdgeFollow;
    };

    // A node is its own inputs (start height, uplift, rock, ocean), read from a folder or upsampled, plus a parent. This
    // adds what comes from the parent through time: the ground under the border, the water and sediment that cross it, the
    // rain, and the target of the anchor. Returns false when the node's cells do not lie inside its parent's.
    [[nodiscard]] bool ConnectToParent(const PatchData& parent,
                                       const LevelOutputs& parent_state,
                                       const ParentLink& link,
                                       PatchData& io_node);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_GPU_HPP
