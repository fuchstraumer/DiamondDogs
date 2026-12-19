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
                                          double shelf_fill_m,
                                          PatchData& out_patch);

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
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_IO_HPP
