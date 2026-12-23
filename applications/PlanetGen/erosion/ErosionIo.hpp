#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_IO_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_IO_HPP
#include "ErosionTypes.hpp"
#include <cstdint>
#include <filesystem>
#include <span>

namespace planet::erosion
{
    [[nodiscard]] bool LoadPatchDirectory(const std::filesystem::path& patch_dir,
                                          const std::optional<std::filesystem::path>& strata_path,
                                          PatchData& out_patch);

    // Scales the strength of every rock and the softness of the faults (README, "Rock of a terrane").
    void ApplyRockDials(const RunOptions& options, PatchData& io_patch);

    // The rock family at the surface of each cell, from its layer.
    [[nodiscard]] std::vector<uint32_t> RockFamilies(const PatchData& patch, std::span<const uint32_t> rock_layer);

    [[nodiscard]] bool WriteNpyFloat2D(const std::filesystem::path& file_path,
                                       int32_t height,
                                       int32_t width,
                                       std::span<const float> data);

    [[nodiscard]] bool WriteNpyUint2D(const std::filesystem::path& file_path,
                                      int32_t height,
                                      int32_t width,
                                      std::span<const uint32_t> data);

    [[nodiscard]] bool WriteRunJson(const std::filesystem::path& file_path,
                                    const RunOptions& options,
                                    const PatchData& patch,
                                    int32_t diffuse_substeps,
                                    double wall_seconds);

    // Prints a one-page derived-input distribution summary with band warnings and writes input_card.json.
    [[nodiscard]] bool WriteInputCard(const std::filesystem::path& file_path,
                                      const RunOptions& options,
                                      const PatchData& patch,
                                      std::span<const float> uplift_eff,
                                      std::span<const float> k_mult_eff,
                                      std::span<const float> precip_eff,
                                      std::span<const uint32_t> rock_layer,
                                      int32_t diffuse_substeps);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_IO_HPP
