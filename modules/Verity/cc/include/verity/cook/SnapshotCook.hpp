#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_SNAPSHOT_COOK_HPP
#define DIAMOND_DOGS_VERITY_COOK_SNAPSHOT_COOK_HPP
#include "ContentDiagnostic.hpp"
#include "Ingest.hpp"
#include "containers/DenseHashMap.hpp"
#include "content/Key.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{
class KindRegistry;
class RecipeTable;
class SourceTable;
class ToolTable;
struct ToolDescription;
} // namespace cc

namespace vy
{
class BlobStore;
class PreviewOverlay;
class TypeRegistry;
struct ExtractedBlobEdge;
struct ExtractedRefEdge;
struct Snapshot;
} // namespace vy

namespace vy::cook
{
/** @brief Identifies a single output slot on a lowered cc::AuthoredGraph node. */
struct CookNodeOutput
{
    uint32_t NodeIndex{ 0 };
    std::string OutputName;
};

/** @brief Controls how SnapshotCookBuilder handles an upstream Ref<T> that fails to lower. */
enum class CookRefPolicy : uint8_t
{
    Invalid = 0,
    FailParent = 1,
    RecordFailedRef = 2,
};

/** @brief Describes a resolved Ref<T> edge from a lowered asset to its upstream node output. */
struct LoweredRefBinding
{
    std::string FieldPath;
    AssetId TargetId{};
    ObjectId TargetObject{};
    std::string ExpectedType;
    CookNodeOutput TargetOutput;
    bool Succeeded{ true };
    std::vector<VerityDiagnostic> Diagnostics;
};

/** @brief Describes a resolved BlobRef edge from a lowered asset to a cc.Source node. */
struct LoweredBlobBinding
{
    std::string FieldPath;
    BlobRef Blob{};
    uint32_t SourceNodeIndex{ 0 };
};

/** @brief Identifies a rule-emitted node output associated with a lowered asset. */
struct DerivedNodeBinding
{
    std::string Name;
    AssetId SourceAsset{};
    CookNodeOutput Output;
};

/** @brief Summary of an asset after lowering into a cc::AuthoredGraph. */
struct LoweredAsset
{
    AssetId Asset{};
    std::string Type;
    uint32_t AssetNodeIndex{ 0 };
    CookNodeOutput Output;
    std::vector<LoweredRefBinding> Refs;
    std::vector<LoweredBlobBinding> Blobs;
    std::vector<DerivedNodeBinding> DerivedOutputs;
};

/** @brief Result returned by SnapshotCookBuilder::LowerAsset and CookRuleFn callbacks. */
struct LowerAssetResult
{
    VerityCode Code{ VerityCode::Invalid };
    CookNodeOutput Output;
    std::vector<DerivedNodeBinding> DerivedOutputs;
    std::vector<VerityDiagnostic> Diagnostics;

    /** @brief Returns true when lowering completed with VerityCode::Success. */
    [[nodiscard]] bool Succeeded() const noexcept;
};

/** @brief Result returned by SnapshotCookBuilder::AddTool. */
struct AddToolResult
{
    VerityCode Code{ VerityCode::Invalid };
    uint32_t NodeIndex{ 0 };
    foundation::content::BlobKey Key{};
    std::vector<VerityDiagnostic> Diagnostics;

    /** @brief Returns true when the tool was registered and lowered with VerityCode::Success. */
    [[nodiscard]] bool Succeeded() const noexcept;
};

/** @brief Result returned by SnapshotCookBuilder::Ingest. */
struct CookIngestResult
{
    VerityCode Code{ VerityCode::Invalid };
    cc::IngestResult Ingest;
    std::vector<VerityDiagnostic> VerityDiagnostics;
    std::vector<cc::Diagnostic> CcDiagnostics;

    /** @brief Returns true when cc::Ingest completed with VerityCode::Success. */
    [[nodiscard]] bool Succeeded() const noexcept;
};

class SnapshotCookBuilder;

/** @brief Callback invoked after an asset's cc.Asset, Ref, and BlobRef dependencies are lowered. */
using CookRuleFn = LowerAssetResult (*)(SnapshotCookBuilder& builder,
                                        const LoweredAsset& asset,
                                        void* user_data);

/** @brief Maps Verity asset type names to optional post-lowering CookRuleFn callbacks. */
class CookRuleRegistry
{
public:
    /** @brief Registers or replaces the cook rule for asset_type with FailParent ref policy. */
    void Register(std::string_view asset_type, CookRuleFn rule, void* user_data);

    /** @brief Registers or replaces the cook rule for asset_type with an explicit CookRefPolicy. */
    void RegisterWithRefPolicy(std::string_view asset_type,
                               CookRuleFn rule,
                               void* user_data,
                               CookRefPolicy ref_policy);

    /** @brief Returns true when a rule is registered for asset_type. */
    [[nodiscard]] bool HasRule(std::string_view asset_type) const noexcept;

    /** @brief Looks up the registered user pointer for asset_type, or returns nullptr. */
    [[nodiscard]] void* FindUserData(std::string_view asset_type) const noexcept;

    /** @brief Looks up the registered rule callback for asset_type, or returns nullptr. */
    [[nodiscard]] CookRuleFn FindRule(std::string_view asset_type) const noexcept;

    /** @brief Looks up the ref failure policy for asset_type, defaulting to FailParent. */
    [[nodiscard]] CookRefPolicy FindRefPolicy(std::string_view asset_type) const noexcept;

private:
    struct TransparentStringHash
    {
        using is_transparent = void;

        [[nodiscard]] size_t operator()(std::string_view text) const noexcept;
    };

    struct TransparentStringEqual
    {
        using is_transparent = void;

        [[nodiscard]] bool operator()(std::string_view left, std::string_view right) const noexcept;
    };

    struct RuleEntry
    {
        CookRuleFn Rule{ nullptr };
        void* UserData{ nullptr };
        CookRefPolicy RefPolicy{ CookRefPolicy::FailParent };
    };

    foundation::DenseHashMap<std::string, RuleEntry, TransparentStringHash, TransparentStringEqual> rules;
};

/** @brief Non-owning services required by SnapshotCookBuilder during lowering. */
struct SnapshotCookContext
{
    const Snapshot* Snap{ nullptr };
    const TypeRegistry* Types{ nullptr };
    const BlobStore* Blobs{ nullptr };
    cc::SourceTable* Sources{ nullptr };
    cc::ToolTable* Tools{ nullptr };
    const CookRuleRegistry* Rules{ nullptr };
    const PreviewOverlay* Overlay{ nullptr };
};

/** @brief Lowers a pinned Verity Snapshot and its dependencies into a content-addressed cc::AuthoredGraph. */
class SnapshotCookBuilder
{
public:
    explicit SnapshotCookBuilder(const SnapshotCookContext& cook_context);

    /** @brief Lowers asset_id and its transitive Ref/BlobRef dependencies, deduplicating shared nodes. */
    [[nodiscard]] LowerAssetResult LowerAsset(const AssetId& asset_id);

    /** @brief Adds description to ToolTable and emits a deduplicated cc.Tool node. */
    [[nodiscard]] AddToolResult AddTool(const cc::ToolDescription& description);

    /** @brief Emits a deduplicated cc.Tool node for an already-registered BlobKey. */
    [[nodiscard]] uint32_t AddToolKey(const foundation::content::BlobKey& key);

    /** @brief Appends an authored node to the graph and returns its node index. */
    [[nodiscard]] uint32_t AddNode(cc::AuthoredNode node);

    /** @brief Appends a directed edge connecting producer output to consumer slot. */
    void AddEdge(uint32_t from_node,
                 std::string_view from_output,
                 uint32_t to_node,
                 std::string_view to_slot);

    /** @brief Returns the previously lowered record for asset_id, or nullptr if not yet lowered. */
    [[nodiscard]] const LoweredAsset* FindLowered(const AssetId& asset_id) const noexcept;

    /** @brief Returns the accumulated cc::AuthoredGraph. */
    [[nodiscard]] const cc::AuthoredGraph& Graph() const noexcept;

    /** @brief Ingests the lowered graph into recipes against a frozen KindRegistry. */
    [[nodiscard]] CookIngestResult Ingest(const cc::KindRegistry& kinds, cc::RecipeTable& recipes) const;

private:
    [[nodiscard]] LowerAssetResult lowerBlobNode(const BlobRef& blob, std::string_view field_path);
    [[nodiscard]] bool lowerRefEdges(const std::vector<ExtractedRefEdge>& edges,
                                     CookRefPolicy ref_policy,
                                     std::vector<LoweredRefBinding>& out_refs,
                                     LowerAssetResult& out_result);
    [[nodiscard]] bool lowerBlobEdges(const std::vector<ExtractedBlobEdge>& edges,
                                      std::vector<LoweredBlobBinding>& out_blobs,
                                      LowerAssetResult& out_result);

    SnapshotCookContext context;
    cc::AuthoredGraph graph;
    foundation::DenseHashMap<AssetId, LoweredAsset, AssetIdHasher> loweredByAsset;
    foundation::DenseHashMap<BlobDigest, uint32_t, BlobDigestHasher> sourceNodeByDigest;
    foundation::DenseHashMap<foundation::content::BlobKey,
                             uint32_t,
                             foundation::content::KeyHasher<foundation::content::BlobTag>>
        toolNodeByKey;
    std::vector<AssetId> inProgress;
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_SNAPSHOT_COOK_HPP
