#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_LEVEL_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_LEVEL_HPP
#include "ErosionTypes.hpp"
#include <cstdint>
#include <filesystem>

struct HeadlessBoot;

namespace planet::erosion
{
    struct LevelOutputs;

    // Runs one erosion level on the GPU: the start noise, the optional amplification pre-pass, options.Steps steps,
    // then the readback. Writes the level's .npy files and run.json to output_dir, and fills out_state for the next
    // cascade level.
    [[nodiscard]] bool RunSingleLevel(HeadlessBoot& boot,
                                      const RunOptions& options,
                                      PatchData& patch,
                                      const std::filesystem::path& output_dir,
                                      double sigma_perturb_px,
                                      int32_t perturb_octaves,
                                      LevelOutputs& out_state);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LEVEL_HPP
