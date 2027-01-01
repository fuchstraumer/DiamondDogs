#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_JSON_HPP
#define DIAMOND_DOGS_VERITY_ASSET_JSON_HPP
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

// Private to the verity module. Do not include from a public header.
namespace vy::detail
{
enum class TypedEncodeMode : uint8_t
{
    Invalid = 0,
    Standard = 1,
    CookStripped = 2,
};

/** @brief Formats an asset JSON object as canonical text. Top-level keys follow the file order (vy, type, schema, id,
 *  name, tags, prototype, in, sortKey, data, links, then any other key sorted). Every nested object has its keys
 *  sorted. Floats use the shortest round-trip form. 4-space indent and one final newline. */
[[nodiscard]] std::string FormatAssetJson(const nlohmann::json& asset);

/** @brief Formats any JSON value on one line with sorted keys and shortest round-trip floats. */
[[nodiscard]] std::string FormatCompactJson(const nlohmann::json& value);

/** @brief Decodes a parsed JSON value directly into a described C++ value and collects refs and blobs. */
[[nodiscard]] VerityCode DecodeTypedDataFromJson(const foundation::reflect::TypeInfo& type,
                                                 void* out_value,
                                                 const nlohmann::json& data,
                                                 std::vector<AssetRefRecord>& out_refs,
                                                 std::vector<BlobRef>& out_blobs,
                                                 std::vector<VerityDiagnostic>& diagnostics);

/** @brief Decodes a parsed JSON value into a described C++ value while also recording each blob's field path. */
[[nodiscard]] VerityCode DecodeTypedDataFromJsonWithBlobPaths(const foundation::reflect::TypeInfo& type,
                                                              void* out_value,
                                                              const nlohmann::json& data,
                                                              std::vector<AssetRefRecord>& out_refs,
                                                              std::vector<BlobRef>& out_blobs,
                                                              std::vector<std::string>& out_blob_paths,
                                                              std::vector<VerityDiagnostic>& diagnostics);

/** @brief Encodes a described C++ value into a JSON value. CookStripped omits vy.Ref, vy.Link, vy.BlobRef,
 *  vy.AssetId, and FieldMetadata::NonCook fields recursively. */
[[nodiscard]] VerityCode EncodeTypedDataToJson(const foundation::reflect::TypeInfo& type,
                                               const void* value,
                                               TypedEncodeMode mode,
                                               nlohmann::json& out_json,
                                               std::vector<VerityDiagnostic>& diagnostics);
} // namespace vy::detail

#endif // !DIAMOND_DOGS_VERITY_ASSET_JSON_HPP