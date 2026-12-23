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
                                          int32_t perturb_octaves);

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
                                            PatchData& out_fine);

    // Fills fine.AnchorFrameH with the coarse level's ground through the fine level's time (constant over each coarse
    // cell, the same cell map that drift.py uses) and sets fine.AnchorBlockCells to block_coarse x zoom.
    void BuildAnchorTarget(const PatchData& coarse_patch,
                           const LevelOutputs& coarse_final,
                           int32_t zoom,
                           int32_t block_coarse,
                           double fine_span_yr,
                           PatchData& fine);

    // Fills fine.EdgeCells, EdgeFrameYr and EdgeFrameH: the path of each border cell from its start height to the coarse
    // level's final ground, through the coarse frames. Both levels end at the same time.
    void BuildEdgeHistory(const PatchData& coarse_patch,
                          const LevelOutputs& coarse_final,
                          double fine_span_yr,
                          PatchData& fine);

    // Fills fine.RainFrames and RainFrameYr with the coarse level's rain through the fine level's time, and sets Precip to
    // the first frame.
    void BuildRainHistory(const PatchData& coarse_patch,
                          const LevelOutputs& coarse_final,
                          double fine_span_yr,
                          PatchData& fine);

    // Fills fine.InflowCells and the inflow frames, and sets EdgeInflow to the first frame: the water and sediment that the
    // coarse level routes from a cell outside the fine patch into a cell inside it, through the coarse frames. Also fills
    // OutletCells and OutletFrameM2, which close the border where a river comes in.
    void BuildEdgeInflow(const PatchData& coarse_patch,
                         const LevelOutputs& coarse_final,
                         double fine_span_yr,
                         PatchData& fine);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_GPU_HPP
