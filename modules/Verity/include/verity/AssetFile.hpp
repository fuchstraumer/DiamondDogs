#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_FILE_HPP
#define DIAMOND_DOGS_VERITY_ASSET_FILE_HPP
#include "reflect/TypeInfo.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
/** @brief One entry of the top-level "links" table: a navigation link that the asset keeps beside its data. */
struct AssetLinkEntry
{
    std::string Key;
    AssetId Id{};
    std::string PathHint;
};

/** @brief One Ref, Link, or top-level link that the reader found in an asset. */
struct AssetRefRecord
{
    // dotted and indexed path of the field in the data, for example "Layers[2].Mask". "links.<key>" for a link entry
    std::string FieldPath;
    AssetId TargetId{};
    std::string PathHint;
    ObjectId TargetObject{};
    // the target type name from vy.Ref<...>. Empty when the reader cannot know it
    std::string ExpectedType;
    bool IsLink{ false };
    // the file named a path and no id. ValidateProject resolves it
    bool WasPathOnly{ false };
};

/** @brief An asset as the file stores it. DataJson holds the canonical compact text of the "data" object. */
struct AssetDocument
{
    AssetHeader Header;
    std::string DataJson;
    std::vector<AssetLinkEntry> Links;
    // the file has a newer schema than this build knows. Do not write it back
    bool ReadOnly{ false };
    int32_t OriginalSchemaVersion{ 0 };
    bool WasMigrated{ false };
};

struct AssetReadResult
{
    VerityCode Code{ VerityCode::Invalid };
    AssetDocument Document;
    std::vector<AssetRefRecord> Refs;
    std::vector<BlobRef> Blobs;
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

struct AssetWriteResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::string JsonText;
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

struct EncodeDataResult
{
    VerityCode Code{ VerityCode::Invalid };
    // the compact canonical text of the encoded value
    std::string DataJson;
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

/** @brief Writes the canonical .vy.json text. Equal content gives byte-identical text: header keys in a fixed order,
 *  data keys sorted, shortest round-trip floats, 4-space indent, and one final newline. Returns InvalidHeader when
 *  the header has no valid id or no type, and ParseError when DataJson is not a JSON object. */
[[nodiscard]] AssetWriteResult WriteAssetDocument(const AssetDocument& document);

/** @brief Encodes a described value as the JSON of an asset's "data" member. Ref, Link, BlobRef, AssetId and
 *  ObjectId take their file forms. Returns NonFiniteNumber for a NaN or infinity. */
[[nodiscard]] EncodeDataResult EncodeTypedDataErased(const foundation::reflect::TypeInfo& type, const void* value);

/** @brief Encodes the value and writes the whole asset file text. */
[[nodiscard]] AssetWriteResult WriteTypedAssetErased(const AssetHeader& header,
                                                     const foundation::reflect::TypeInfo& type,
                                                     const void* value,
                                                     std::span<const AssetLinkEntry> links);

/** @brief Reads an asset file. Migrates an older schema in memory, opens a newer schema read-only, and collects every
 *  Ref, Link, and BlobRef that it finds. Never throws. */
[[nodiscard]] AssetReadResult ReadAssetDocument(std::string_view json_text, const TypeRegistry& registry);

/** @brief Decodes the "data" JSON into a value. A missing field keeps the value's current content, so pass a
 *  default-constructed value. Appends the refs and blobs it meets. Returns Success, or ParseError for a wrong JSON
 *  shape (an error diagnostic gives the field path). */
[[nodiscard]] VerityCode DecodeTypedDataErased(const foundation::reflect::TypeInfo& type,
                                               void* out_value,
                                               std::string_view data_json,
                                               std::vector<AssetRefRecord>& out_refs,
                                               std::vector<BlobRef>& out_blobs,
                                               std::vector<VerityDiagnostic>& diagnostics);

template<typename T>
[[nodiscard]] AssetWriteResult WriteTypedAsset(const AssetHeader& header,
                                               const T& value,
                                               std::span<const AssetLinkEntry> links)
{
    return WriteTypedAssetErased(header, foundation::reflect::GetTypeInfo<T>(), &value, links);
}

template<typename T>
struct TypedAssetReadResult
{
    AssetReadResult Read;
    T Value{};
    // set when the data decoded into Value
    bool Decoded{ false };

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Read.Succeeded() && Decoded;
    }
};

template<typename T>
[[nodiscard]] TypedAssetReadResult<T> ReadTypedAsset(std::string_view json_text, const TypeRegistry& registry)
{
    TypedAssetReadResult<T> result;
    result.Read = ReadAssetDocument(json_text, registry);

    if (result.Read.Succeeded() && !result.Read.Document.ReadOnly)
    {
        std::vector<AssetRefRecord> refs;
        std::vector<BlobRef> blobs;
        const VerityCode code = DecodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(),
                                                      &result.Value,
                                                      result.Read.Document.DataJson,
                                                      refs,
                                                      blobs,
                                                      result.Read.Diagnostics);
        result.Decoded = code == VerityCode::Success;
    }

    return result;
}
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_ASSET_FILE_HPP