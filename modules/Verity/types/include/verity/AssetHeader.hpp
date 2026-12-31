#pragma once
#ifndef DIAMOND_DOGS_VERITY_TYPES_ASSET_HEADER_HPP
#define DIAMOND_DOGS_VERITY_TYPES_ASSET_HEADER_HPP
#include "verity/VerityIds.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
/** @brief Selects how an asset type is laid out on disk. */
enum class StorageKind : uint8_t
{
    Invalid = 0,
    Leaf,
    Container,
};

/** @brief Header metadata stored at the top of every Verity asset file. */
struct AssetHeader
{
    int32_t FormatVersion{ 1 };
    std::string Type;
    int32_t SchemaVersion{ 1 };
    AssetId Id{};
    std::string Name;
    std::vector<std::string> Tags;
    std::optional<AssetId> Prototype;
    AssetId ContainerId{};
    std::string SortKey;
};

/** @brief One entry of the top-level "links" table: a navigation link that the asset keeps beside its data. */
struct AssetLinkEntry
{
    std::string Key;
    AssetId Id{};
    std::string PathHint;
};

/** @brief Converts a free-form name into a lowercase hyphen-separated file-name slug. */
[[nodiscard]] std::string SanitizeSlug(std::string_view input);

/** @brief Builds the canonical asset file name: `<slug>.<short6>.<short_type>.vy.json`. */
[[nodiscard]] std::string MakeAssetFileName(std::string_view slug,
                                            const AssetId& id,
                                            std::string_view short_type);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_TYPES_ASSET_HEADER_HPP
