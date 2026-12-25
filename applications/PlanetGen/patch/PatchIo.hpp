#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_PATCH_IO_HPP
#define DIAMOND_DOGS_PLANET_GEN_PATCH_IO_HPP
#include "PatchTypes.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace planet::patch
{
    [[nodiscard]] PatchError WriteNpyFloat2D(const std::filesystem::path& file_path,
                                             int32_t height,
                                             int32_t width,
                                             std::span<const float> data);

    [[nodiscard]] PatchResult<std::vector<float>> ReadNpyFloat2D(const std::filesystem::path& file_path,
                                                                 int32_t& out_height,
                                                                 int32_t& out_width);

    [[nodiscard]] PatchError WritePatchMetaJson(const std::filesystem::path& file_path,
                                                const PatchGrid2D& patch,
                                                const std::filesystem::path& source_run);

    [[nodiscard]] PatchError WriteStrataModelJson(const std::filesystem::path& file_path,
                                                  std::span<const TerraneStack> stacks);

    [[nodiscard]] PatchError WriteEruptionsJson(const std::filesystem::path& file_path,
                                                std::span<const PatchEruption> eruptions);

    // Writes the complete uncompressed .npy + patch_meta.json + optional strata_model.json directory
    // directly consumable by PlanetErosionPatch.
    [[nodiscard]] PatchError WritePatchDirectory(const std::filesystem::path& out_dir,
                                                 const PatchGrid2D& patch,
                                                 const std::filesystem::path& source_run,
                                                 bool write_strata);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_PATCH_IO_HPP
