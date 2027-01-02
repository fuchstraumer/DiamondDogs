#include "verity/cook/SnapshotCook.hpp"
#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "Ingest.hpp"
#include "SourceKind.hpp"
#include "ToolKind.hpp"
#include "ToolTable.hpp"
#include "content/Key.hpp"
#include "verity/BlobStore.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
constexpr std::string_view k_AssetOutputName{ "Content" };
constexpr std::string_view k_SourceOutputName{ "Contents" };

void AddError(std::vector<vy::VerityDiagnostic>& diagnostics,
              vy::VerityCode code,
              std::string path,
              std::string message);

[[nodiscard]] std::string FormatCycleMessage(const std::vector<vy::AssetId>& stack,
                                             const vy::AssetId& repeated_id);

struct InProgressGuard
{
    std::vector<vy::AssetId>& Stack;

    explicit InProgressGuard(std::vector<vy::AssetId>& stack_ref, const vy::AssetId& id) :
        Stack(stack_ref)
    {
        Stack.push_back(id);
    }

    ~InProgressGuard()
    {
        Stack.pop_back();
    }

    InProgressGuard(const InProgressGuard&) = delete;
    InProgressGuard& operator=(const InProgressGuard&) = delete;
    InProgressGuard(InProgressGuard&&) = delete;
    InProgressGuard& operator=(InProgressGuard&&) = delete;
};
} // namespace

namespace vy::cook
{
bool LowerAssetResult::Succeeded() const noexcept
{
    return Code == VerityCode::Success;
}

bool AddToolResult::Succeeded() const noexcept
{
    return Code == VerityCode::Success;
}

bool CookIngestResult::Succeeded() const noexcept
{
    return Code == VerityCode::Success;
}

size_t CookRuleRegistry::TransparentStringHash::operator()(std::string_view text) const noexcept
{
    return std::hash<std::string_view>{}(text);
}

bool CookRuleRegistry::TransparentStringEqual::operator()(std::string_view left,
                                                          std::string_view right) const noexcept
{
    return left == right;
}

void CookRuleRegistry::Register(std::string_view asset_type, CookRuleFn rule, void* user_data)
{
    RegisterWithRefPolicy(asset_type, rule, user_data, CookRefPolicy::FailParent);
}

void CookRuleRegistry::RegisterWithRefPolicy(std::string_view asset_type,
                                             CookRuleFn rule,
                                             void* user_data,
                                             CookRefPolicy ref_policy)
{
    if (asset_type.empty() || rule == nullptr || ref_policy == CookRefPolicy::Invalid)
    {
        return;
    }

    auto it = rules.find(asset_type);

    if (it != rules.end())
    {
        it->second = RuleEntry{ .Rule = rule, .UserData = user_data, .RefPolicy = ref_policy };
        return;
    }

    rules.emplace(std::string{ asset_type },
                  RuleEntry{ .Rule = rule, .UserData = user_data, .RefPolicy = ref_policy });
}

bool CookRuleRegistry::HasRule(std::string_view asset_type) const noexcept
{
    return rules.contains(asset_type);
}

CookRuleFn CookRuleRegistry::FindRule(std::string_view asset_type) const noexcept
{
    const auto it = rules.find(asset_type);
    return it != rules.end() ? it->second.Rule : nullptr;
}

CookRefPolicy CookRuleRegistry::FindRefPolicy(std::string_view asset_type) const noexcept
{
    const auto it = rules.find(asset_type);
    return it != rules.end() ? it->second.RefPolicy : CookRefPolicy::FailParent;
}

void* CookRuleRegistry::FindUserData(std::string_view asset_type) const noexcept
{
    const auto it = rules.find(asset_type);
    return it != rules.end() ? it->second.UserData : nullptr;
}

SnapshotCookBuilder::SnapshotCookBuilder(const SnapshotCookContext& cook_context) :
    context(cook_context)
{
}

LowerAssetResult SnapshotCookBuilder::lowerBlobNode(const BlobRef& blob, std::string_view field_path)
{
    LowerAssetResult result{};

    if (!blob.Digest.IsValid())
    {
        result.Code = VerityCode::BlobInvalidDigest;
        AddError(result.Diagnostics,
                 VerityCode::BlobInvalidDigest,
                 std::string{ field_path },
                 "BlobRef has an invalid zero digest.");
        return result;
    }

    const auto cached = sourceNodeByDigest.find(blob.Digest);

    if (cached != sourceNodeByDigest.end())
    {
        result.Code = VerityCode::Success;
        result.Output = CookNodeOutput{ .NodeIndex = cached->second, .OutputName = std::string{ k_SourceOutputName } };
        return result;
    }

    if (context.Blobs == nullptr || context.Sources == nullptr)
    {
        result.Code = VerityCode::InvalidOperation;
        AddError(result.Diagnostics,
                 VerityCode::InvalidOperation,
                 std::string{ field_path },
                 "SnapshotCookContext requires both Blobs and Sources to lower a BlobRef.");
        return result;
    }

    const std::filesystem::path blobPath = context.Blobs->PathOf(blob.Digest);
    std::error_code ec;
    const bool exists = std::filesystem::is_regular_file(blobPath, ec);

    if (ec || !exists)
    {
        result.Code = VerityCode::BlobNotFound;
        AddError(result.Diagnostics,
                 VerityCode::BlobNotFound,
                 std::string{ field_path },
                 "Blob file was not found: " + blob.Digest.ToHex());
        return result;
    }

    const uintmax_t actualSize = std::filesystem::file_size(blobPath, ec);

    if (ec)
    {
        result.Code = VerityCode::BlobIoError;
        AddError(result.Diagnostics,
                 VerityCode::BlobIoError,
                 std::string{ field_path },
                 "Failed to query blob file size: " + blob.Digest.ToHex());
        return result;
    }

    if (std::cmp_not_equal(actualSize, blob.SizeBytes))
    {
        result.Code = VerityCode::BlobSizeMismatch;
        AddError(result.Diagnostics,
                 VerityCode::BlobSizeMismatch,
                 std::string{ field_path },
                 "Blob file size mismatch for digest " + blob.Digest.ToHex() +
                     ": expected " + std::to_string(blob.SizeBytes) +
                     ", actual " + std::to_string(actualSize) + ".");
        return result;
    }

    const std::expected<foundation::content::BlobKey, cc::Diagnostic> addedKey =
        context.Sources->Add(blobPath);

    if (!addedKey.has_value())
    {
        result.Code = VerityCode::BlobIoError;
        AddError(result.Diagnostics,
                 VerityCode::BlobIoError,
                 std::string{ field_path },
                 "Failed to register blob in SourceTable: " + addedKey.error().Message);
        return result;
    }

    const uint32_t sourceNodeIndex = AddNode(cc::MakeSourceNode(*addedKey));
    sourceNodeByDigest.emplace(blob.Digest, sourceNodeIndex);

    result.Code = VerityCode::Success;
    result.Output = CookNodeOutput{ .NodeIndex = sourceNodeIndex, .OutputName = std::string{ k_SourceOutputName } };
    return result;
}

bool SnapshotCookBuilder::lowerRefEdges(const std::vector<ExtractedRefEdge>& edges,
                                        CookRefPolicy ref_policy,
                                        std::vector<LoweredRefBinding>& out_refs,
                                        LowerAssetResult& out_result)
{
    out_refs.reserve(edges.size());

    for (const ExtractedRefEdge& edge : edges)
    {
        std::vector<VerityDiagnostic> edgeDiagnostics;
        VerityCode edgeErrorCode = VerityCode::Success;

        if (!edge.ExpectedType.empty())
        {
            const AssetSnapshot* target = context.Snap->Find(edge.TargetId);

            if (target == nullptr)
            {
                edgeErrorCode = VerityCode::MissingRefTarget;
                AddError(edgeDiagnostics,
                         VerityCode::MissingRefTarget,
                         edge.FieldPath,
                         "Referenced asset was not found in snapshot: " + edge.TargetId.ToUuidString());
            }
            else if (target->Document.Header.Type != edge.ExpectedType)
            {
                edgeErrorCode = VerityCode::RefTypeMismatch;
                AddError(edgeDiagnostics,
                         VerityCode::RefTypeMismatch,
                         edge.FieldPath,
                         "Expected ref target type '" + edge.ExpectedType + "', got '" +
                             target->Document.Header.Type + "'.");
            }
        }

        LowerAssetResult upstream{};

        if (edgeErrorCode == VerityCode::Success)
        {
            upstream = LowerAsset(edge.TargetId);

            if (!upstream.Succeeded())
            {
                edgeErrorCode = upstream.Code;
                edgeDiagnostics = std::move(upstream.Diagnostics);
            }
        }

        if (edgeErrorCode != VerityCode::Success)
        {
            if (ref_policy != CookRefPolicy::RecordFailedRef)
            {
                out_result.Code = edgeErrorCode;
                out_result.Diagnostics = std::move(edgeDiagnostics);
                return false;
            }

            for (const VerityDiagnostic& diag : edgeDiagnostics)
            {
                out_result.Diagnostics.push_back(VerityDiagnostic
                                                 {
                                                     .Severity = DiagnosticSeverity::Warning,
                                                     .Code = diag.Code,
                                                     .Path = edge.FieldPath,
                                                     .Message = diag.Message,
                                                 });
            }

            out_refs.push_back(LoweredRefBinding
                               {
                                   .FieldPath = edge.FieldPath,
                                   .TargetId = edge.TargetId,
                                   .TargetObject = edge.TargetObject,
                                   .ExpectedType = edge.ExpectedType,
                                   .TargetOutput = {},
                                   .Succeeded = false,
                                   .Diagnostics = std::move(edgeDiagnostics),
                               });
            continue;
        }

        out_refs.push_back(LoweredRefBinding
                           {
                               .FieldPath = edge.FieldPath,
                               .TargetId = edge.TargetId,
                               .TargetObject = edge.TargetObject,
                               .ExpectedType = edge.ExpectedType,
                               .TargetOutput = std::move(upstream.Output),
                               .Succeeded = true,
                               .Diagnostics = {},
                           });
    }

    return true;
}

bool SnapshotCookBuilder::lowerBlobEdges(const std::vector<ExtractedBlobEdge>& edges,
                                         std::vector<LoweredBlobBinding>& out_blobs,
                                         LowerAssetResult& out_result)
{
    out_blobs.reserve(edges.size());

    for (const ExtractedBlobEdge& edge : edges)
    {
        LowerAssetResult sourceResult = lowerBlobNode(edge.Blob, edge.FieldPath);

        if (!sourceResult.Succeeded())
        {
            out_result = std::move(sourceResult);
            return false;
        }

        out_blobs.push_back(LoweredBlobBinding
                            {
                                .FieldPath = edge.FieldPath,
                                .Blob = edge.Blob,
                                .SourceNodeIndex = sourceResult.Output.NodeIndex,
                            });
    }

    return true;
}

LowerAssetResult SnapshotCookBuilder::LowerAsset(const AssetId& asset_id)
{
    LowerAssetResult result{};

    if (context.Snap == nullptr || context.Types == nullptr)
    {
        result.Code = VerityCode::InvalidOperation;
        AddError(result.Diagnostics,
                 VerityCode::InvalidOperation,
                 asset_id.ToUuidString(),
                 "SnapshotCookContext requires non-null Snap and Types pointers.");
        return result;
    }

    if (!asset_id.IsValid())
    {
        result.Code = VerityCode::AssetNotFound;
        AddError(result.Diagnostics,
                 VerityCode::AssetNotFound,
                 asset_id.ToUuidString(),
                 "AssetId is invalid.");
        return result;
    }

    if (const auto cached = loweredByAsset.find(asset_id); cached != loweredByAsset.end())
    {
        result.Code = VerityCode::Success;
        result.Output = cached->second.Output;
        return result;
    }

    for (const AssetId& activeId : inProgress)
    {
        if (activeId == asset_id)
        {
            result.Code = VerityCode::RefCycle;
            AddError(result.Diagnostics,
                     VerityCode::RefCycle,
                     asset_id.ToUuidString(),
                     FormatCycleMessage(inProgress, asset_id));
            return result;
        }
    }

    const InProgressGuard guard{ inProgress, asset_id };

    CookAssetPayload payload = PrepareAssetForCook(*context.Snap, asset_id, *context.Types, context.Overlay);

    if (!payload.Succeeded())
    {
        result.Code = payload.Code;
        result.Diagnostics = std::move(payload.Diagnostics);
        return result;
    }

    const CookRefPolicy refPolicy =
        (context.Rules != nullptr) ? context.Rules->FindRefPolicy(payload.Type) : CookRefPolicy::FailParent;

    std::vector<LoweredRefBinding> loweredRefs;

    if (!lowerRefEdges(payload.Refs, refPolicy, loweredRefs, result))
    {
        return result;
    }

    std::vector<LoweredBlobBinding> loweredBlobs;

    if (!lowerBlobEdges(payload.Blobs, loweredBlobs, result))
    {
        return result;
    }

    const uint32_t assetNodeIndex = AddNode(cc::MakeAssetNode(payload.Type, payload.CookDataJson));

    LoweredAsset lowered
    {
        .Asset = asset_id,
        .Type = std::move(payload.Type),
        .AssetNodeIndex = assetNodeIndex,
        .Output = CookNodeOutput
        {
            .NodeIndex = assetNodeIndex,
            .OutputName = std::string{ k_AssetOutputName },
        },
        .Refs = std::move(loweredRefs),
        .Blobs = std::move(loweredBlobs),
    };

    if (context.Rules != nullptr)
    {
        const CookRuleFn rule = context.Rules->FindRule(lowered.Type);

        if (rule != nullptr)
        {
            void* userData = context.Rules->FindUserData(lowered.Type);
            LowerAssetResult ruleResult = rule(*this, lowered, userData);

            if (!ruleResult.Succeeded())
            {
                return ruleResult;
            }

            if (!ruleResult.Diagnostics.empty())
            {
                result.Diagnostics.insert(result.Diagnostics.end(),
                                          ruleResult.Diagnostics.begin(),
                                          ruleResult.Diagnostics.end());
            }

            if (!ruleResult.Output.OutputName.empty())
            {
                lowered.Output = std::move(ruleResult.Output);
            }

            lowered.DerivedOutputs = std::move(ruleResult.DerivedOutputs);
        }
    }

    result.Code = VerityCode::Success;
    result.Output = lowered.Output;
    loweredByAsset.emplace(asset_id, std::move(lowered));
    return result;
}

AddToolResult SnapshotCookBuilder::AddTool(const cc::ToolDescription& description)
{
    AddToolResult result{};

    if (context.Tools == nullptr)
    {
        result.Code = VerityCode::InvalidOperation;
        AddError(result.Diagnostics,
                 VerityCode::InvalidOperation,
                 description.Program,
                 "SnapshotCookContext requires a non-null Tools pointer to add a tool.");
        return result;
    }

    const std::expected<foundation::content::BlobKey, cc::Diagnostic> key = context.Tools->Add(description);

    if (!key.has_value())
    {
        result.Code = VerityCode::IoError;
        AddError(result.Diagnostics,
                 VerityCode::IoError,
                 description.Program,
                 "Failed to register tool in ToolTable: " + key.error().Message);
        return result;
    }

    result.Code = VerityCode::Success;
    result.Key = *key;
    result.NodeIndex = AddToolKey(*key);
    return result;
}

uint32_t SnapshotCookBuilder::AddToolKey(const foundation::content::BlobKey& key)
{
    if (const auto cached = toolNodeByKey.find(key); cached != toolNodeByKey.end())
    {
        return cached->second;
    }

    const uint32_t nodeIndex = AddNode(cc::MakeToolNode(key));
    toolNodeByKey.emplace(key, nodeIndex);
    return nodeIndex;
}

uint32_t SnapshotCookBuilder::AddNode(cc::AuthoredNode node)
{
    const uint32_t index = static_cast<uint32_t>(graph.Nodes.size());
    graph.Nodes.push_back(std::move(node));
    return index;
}

void SnapshotCookBuilder::AddEdge(uint32_t from_node,
                                  std::string_view from_output,
                                  uint32_t to_node,
                                  std::string_view to_slot)
{
    graph.Edges.push_back(cc::AuthoredEdge
                          {
                              .FromNode = from_node,
                              .FromOutput = std::string{ from_output },
                              .ToNode = to_node,
                              .ToSlot = std::string{ to_slot },
                          });
}

const LoweredAsset* SnapshotCookBuilder::FindLowered(const AssetId& asset_id) const noexcept
{
    const auto it = loweredByAsset.find(asset_id);
    return it != loweredByAsset.end() ? &it->second : nullptr;
}

const cc::AuthoredGraph& SnapshotCookBuilder::Graph() const noexcept
{
    return graph;
}

CookIngestResult SnapshotCookBuilder::Ingest(const cc::KindRegistry& kinds, cc::RecipeTable& recipes) const
{
    CookIngestResult result{};
    std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingested =
        cc::Ingest(graph, kinds, recipes);

    if (!ingested.has_value())
    {
        result.Code = VerityCode::CookIngestFailed;
        result.CcDiagnostics = std::move(ingested.error());
        AddError(result.VerityDiagnostics,
                 VerityCode::CookIngestFailed,
                 "",
                 "cc::Ingest rejected the lowered graph.");
        return result;
    }

    result.Code = VerityCode::Success;
    result.Ingest = std::move(*ingested);
    return result;
}
} // namespace vy::cook

namespace
{
void AddError(std::vector<vy::VerityDiagnostic>& diagnostics,
              vy::VerityCode code,
              std::string path,
              std::string message)
{
    diagnostics.push_back(vy::VerityDiagnostic
                          {
                              .Severity = vy::DiagnosticSeverity::Error,
                              .Code = code,
                              .Path = std::move(path),
                              .Message = std::move(message),
                          });
}

[[nodiscard]] std::string FormatCycleMessage(const std::vector<vy::AssetId>& stack,
                                             const vy::AssetId& repeated_id)
{
    std::string message = "Reference cycle detected: ";
    size_t startIndex = stack.size();

    for (size_t index = 0; index < stack.size(); ++index)
    {
        if (stack[index] == repeated_id)
        {
            startIndex = index;
            break;
        }
    }

    for (size_t index = startIndex; index < stack.size(); ++index)
    {
        message += stack[index].ToUuidString();
        message += " -> ";
    }

    message += repeated_id.ToUuidString();
    return message;
}
} // namespace
