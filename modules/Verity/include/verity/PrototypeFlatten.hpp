#pragma once
#ifndef DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
#define DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
#include "verity/AssetFile.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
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

/** @brief Walks an asset's prototype chain from root to child and merges data JSON into canonical form. */
[[nodiscard]] FlattenedAssetResult FlattenAsset(const Snapshot& snapshot,
                                                const AssetId& asset_id,
                                                const TypeRegistry& registry);

/** @brief Flattens an asset and strips all Refs, Links, BlobRefs, and AssetIds for content-addressed cooking. */
[[nodiscard]] CookAssetPayload PrepareAssetForCook(const Snapshot& snapshot,
                                                   const AssetId& asset_id,
                                                   const TypeRegistry& registry);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROTOTYPE_FLATTEN_HPP
