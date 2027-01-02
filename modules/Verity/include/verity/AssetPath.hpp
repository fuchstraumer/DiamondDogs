#pragma once
#ifndef DIAMOND_DOGS_VERITY_INCLUDE_VERITY_ASSET_PATH_HPP
#define DIAMOND_DOGS_VERITY_INCLUDE_VERITY_ASSET_PATH_HPP
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vy::detail
{
struct ParsedAssetFilePath
{
    std::string LogicalPath;
    std::string Slug;
};

[[nodiscard]] bool EndsWithVyJson(std::string_view path) noexcept;

[[nodiscard]] bool IsHexString(std::string_view text) noexcept;

[[nodiscard]] std::string NormalizeSlashes(const std::filesystem::path& path);

[[nodiscard]] ParsedAssetFilePath ComputeLogicalPathAndSlug(std::string_view relative_path);

[[nodiscard]] std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root);

[[nodiscard]] bool TryParseObjectKey(std::string_view key, uint64_t& out_object_num) noexcept;
} // namespace vy::detail

#endif // !DIAMOND_DOGS_VERITY_INCLUDE_VERITY_ASSET_PATH_HPP
