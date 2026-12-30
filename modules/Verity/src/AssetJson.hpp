#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_JSON_HPP
#define DIAMOND_DOGS_VERITY_ASSET_JSON_HPP
#include <nlohmann/json.hpp>
#include <string>

// Private to the verity module. Do not include from a public header.
namespace vy::detail
{
/** @brief Formats an asset JSON object as canonical text. Top-level keys follow the file order (vy, type, schema, id,
 *  name, tags, prototype, in, sortKey, data, links, then any other key sorted). Every nested object has its keys
 *  sorted. Floats use the shortest round-trip form. 4-space indent and one final newline. */
[[nodiscard]] std::string FormatAssetJson(const nlohmann::json& asset);

/** @brief Formats any JSON value on one line with sorted keys and shortest round-trip floats. */
[[nodiscard]] std::string FormatCompactJson(const nlohmann::json& value);
} // namespace vy::detail

#endif // !DIAMOND_DOGS_VERITY_ASSET_JSON_HPP