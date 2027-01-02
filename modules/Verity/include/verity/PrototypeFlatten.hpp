#pragma once
#ifndef DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
#define DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
#include "containers/DenseHashMap.hpp"
#include "verity/AssetFile.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace vy
{
/** @brief Effective data JSON and collected edges after resolving an asset's prototype chain. */
struct FlattenedAssetResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::string Type;
    std::string FlattenedDataJson;
    std::vector<AssetRefRecord> EffectiveRefs;
    std::vector<BlobRef> EffectiveBlobs;
    std::vector<VerityDiagnostic> Diagnostics;

    /** @brief Returns true when flattening completed with VerityCode::Success. */
    [[nodiscard]] bool Succeeded() const noexcept;
};

/** @brief A single content-relevant reference edge extracted during cook preparation. */
struct ExtractedRefEdge
{
    std::string FieldPath;
    AssetId TargetId{};
    ObjectId TargetObject{};
    std::string ExpectedType;
};

/** @brief A single blob edge extracted during cook preparation. */
struct ExtractedBlobEdge
{
    std::string FieldPath;
    BlobRef Blob{};
};

/** @brief Identity-stripped cook payload suitable for decoding into pure value structs. */
struct CookAssetPayload
{
    VerityCode Code{ VerityCode::Invalid };
    std::string Type;
    std::string CookDataJson;
    std::vector<ExtractedRefEdge> Refs;
    std::vector<ExtractedBlobEdge> Blobs;
    std::vector<VerityDiagnostic> Diagnostics;

    /** @brief Returns true when cook preparation completed with VerityCode::Success. */
    [[nodiscard]] bool Succeeded() const noexcept;
};

/** @brief Transient per-asset JSON data overlay merged on top of a Snapshot during flattening. */
class PreviewOverlay
{
public:
    /** @brief Registers or replaces the JSON object patch for asset_id. */
    void SetDataJson(const AssetId& asset_id, std::string data_json);

    /** @brief Removes any overlay patch for asset_id. */
    void ClearAsset(const AssetId& asset_id);

    /** @brief Removes all overlay patches. */
    void ClearAll();

    /** @brief Returns the JSON patch for asset_id, or nullptr if absent. */
    [[nodiscard]] const std::string* FindDataJson(const AssetId& asset_id) const noexcept;

    /** @brief Returns true when no overlay patches are registered. */
    [[nodiscard]] bool Empty() const noexcept;

    /** @brief Monotonic counter incremented whenever an overlay patch is added, updated, or removed. */
    [[nodiscard]] uint64_t Generation() const noexcept;

private:
    foundation::DenseHashMap<AssetId, std::string, AssetIdHasher> patches;
    uint64_t generation{ 0u };
};

/** @brief Walks an asset's prototype chain from root to child and merges data JSON into canonical form. */
[[nodiscard]] FlattenedAssetResult FlattenAsset(const Snapshot& snapshot,
                                                const AssetId& asset_id,
                                                const TypeRegistry& registry);

/** @brief Walks an asset's prototype chain with an optional transient PreviewOverlay merged on top. */
[[nodiscard]] FlattenedAssetResult FlattenAsset(const Snapshot& snapshot,
                                                const AssetId& asset_id,
                                                const TypeRegistry& registry,
                                                const PreviewOverlay* overlay);

/** @brief Flattens an asset and strips all Refs, Links, BlobRefs, and AssetIds for content-addressed cooking. */
[[nodiscard]] CookAssetPayload PrepareAssetForCook(const Snapshot& snapshot,
                                                   const AssetId& asset_id,
                                                   const TypeRegistry& registry);

/** @brief Flattens an asset with an optional transient PreviewOverlay and strips non-cook fields. */
[[nodiscard]] CookAssetPayload PrepareAssetForCook(const Snapshot& snapshot,
                                                   const AssetId& asset_id,
                                                   const TypeRegistry& registry,
                                                   const PreviewOverlay* overlay);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
