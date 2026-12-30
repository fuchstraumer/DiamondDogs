#include "verity/tools/VerityTools.hpp"
#include "ToolRegistry.hpp"
#include "ToolReply.hpp"
#include "ToolResult.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Proposer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace vy::tools
{
namespace
{
using Json = nlohmann::json;

[[nodiscard]] bool ReadRequiredString(const Json& obj, const char* key, std::string& out)
{
    const auto it = obj.find(key);

    if (it == obj.end() || !it->is_string())
    {
        return false;
    }

    out = it->get<std::string>();
    return true;
}

[[nodiscard]] bool ReadRequiredAssetId(const Json& obj, const char* key, AssetId& out)
{
    std::string raw;

    if (!ReadRequiredString(obj, key, raw))
    {
        return false;
    }

    const std::optional<AssetId> parsed = ParseAssetId(raw);

    if (!parsed.has_value())
    {
        return false;
    }

    out = *parsed;
    return true;
}

[[nodiscard]] bool ReadRequiredObjectId(const Json& obj, const char* key, ObjectId& out)
{
    const auto it = obj.find(key);

    if (it == obj.end() || !it->is_number_unsigned())
    {
        return false;
    }

    out.Value = it->get<uint64_t>();
    return true;
}

[[nodiscard]] bool ReadOptionalObjectId(const Json& obj, const char* key, ObjectId& out)
{
    const auto it = obj.find(key);

    if (it == obj.end())
    {
        out.Value = 0u;
        return true;
    }

    if (!it->is_number_unsigned())
    {
        return false;
    }

    out.Value = it->get<uint64_t>();
    return true;
}

[[nodiscard]] bool ReadRequiredInt32(const Json& obj, const char* key, int32_t& out)
{
    const auto it = obj.find(key);

    if (it == obj.end() || !it->is_number_integer())
    {
        return false;
    }

    out = it->get<int32_t>();
    return true;
}

[[nodiscard]] bool ParseOptionalAssetId(const Json& node, std::optional<AssetId>& out)
{
    if (node.is_null())
    {
        out = std::nullopt;
        return true;
    }

    if (!node.is_string())
    {
        return false;
    }

    const std::optional<AssetId> parsed = ParseAssetId(node.get<std::string>());

    if (!parsed.has_value())
    {
        return false;
    }

    out = parsed;
    return true;
}

[[nodiscard]] bool ParseOp(const Json& obj, ProposalOp& out, std::string& out_error)
{
    if (!obj.is_object())
    {
        out_error = "Proposal op must be a JSON object.";
        return false;
    }

    std::string kind;

    if (!ReadRequiredString(obj, "kind", kind))
    {
        out_error = "Proposal op missing string 'kind'.";
        return false;
    }

    if (kind == "SetField")
    {
        OpSetField op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadOptionalObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
            !ReadRequiredString(obj, "valueJson", op.ValueJson))
        {
            out_error = "Invalid SetField op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "AddObject")
    {
        OpAddObject op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadRequiredObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "objectJson", op.ObjectJson))
        {
            out_error = "Invalid AddObject op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "RemoveObject")
    {
        OpRemoveObject op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadRequiredObjectId(obj, "object", op.Object))
        {
            out_error = "Invalid RemoveObject op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "ResizeSequence")
    {
        OpResizeSequence op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadOptionalObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
            !ReadRequiredInt32(obj, "newSize", op.NewSize))
        {
            out_error = "Invalid ResizeSequence op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "EmplaceOptional")
    {
        OpEmplaceOptional op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadOptionalObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
            !ReadRequiredString(obj, "valueJson", op.ValueJson))
        {
            out_error = "Invalid EmplaceOptional op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "ResetOptional")
    {
        OpResetOptional op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadOptionalObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath))
        {
            out_error = "Invalid ResetOptional op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "SetVariantIndex")
    {
        OpSetVariantIndex op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadOptionalObjectId(obj, "object", op.Object) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
            !ReadRequiredInt32(obj, "variantIndex", op.VariantIndex) ||
            !ReadRequiredString(obj, "valueJson", op.ValueJson))
        {
            out_error = "Invalid SetVariantIndex op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "CreateAsset")
    {
        OpCreateAsset op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadRequiredString(obj, "type", op.Type) ||
            !ReadRequiredString(obj, "logicalPath", op.LogicalPath) ||
            !ReadRequiredString(obj, "name", op.Name) ||
            !ReadRequiredString(obj, "initialDataJson", op.InitialDataJson))
        {
            out_error = "Invalid CreateAsset op fields.";
            return false;
        }

        const auto tagsIt = obj.find("tags");

        if (tagsIt != obj.end())
        {
            if (!tagsIt->is_array())
            {
                out_error = "CreateAsset 'tags' must be an array.";
                return false;
            }

            op.Tags.reserve(tagsIt->size());

            for (const Json& tag : *tagsIt)
            {
                if (!tag.is_string())
                {
                    out_error = "CreateAsset tag must be a string.";
                    return false;
                }

                op.Tags.push_back(tag.get<std::string>());
            }
        }

        const auto protoIt = obj.find("prototype");

        if (protoIt != obj.end() && !ParseOptionalAssetId(*protoIt, op.Prototype))
        {
            out_error = "Invalid CreateAsset 'prototype' field.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "DeleteAsset")
    {
        OpDeleteAsset op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset))
        {
            out_error = "Invalid DeleteAsset op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "MoveAsset")
    {
        OpMoveAsset op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadRequiredString(obj, "newLogicalPath", op.NewLogicalPath))
        {
            out_error = "Invalid MoveAsset op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "SetPrototype")
    {
        OpSetPrototype op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset))
        {
            out_error = "Invalid SetPrototype op fields.";
            return false;
        }

        const auto protoIt = obj.find("prototype");

        if (protoIt == obj.end() || !ParseOptionalAssetId(*protoIt, op.Prototype))
        {
            out_error = "Invalid SetPrototype 'prototype' field.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    if (kind == "ResetOverride")
    {
        OpResetOverride op{};

        if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
            !ReadRequiredString(obj, "fieldPath", op.FieldPath))
        {
            out_error = "Invalid ResetOverride op fields.";
            return false;
        }

        out = std::move(op);
        return true;
    }

    out_error = "Unknown proposal op kind: " + kind;
    return false;
}

[[nodiscard]] bool ParseReadSetArray(const Json& arr,
                                     std::vector<ReadSetEntry>& out,
                                     std::string& out_error)
{
    if (!arr.is_array())
    {
        out_error = "Expected JSON array of read-set/watch entries.";
        return false;
    }

    out.clear();
    out.reserve(arr.size());

    for (const Json& entry : arr)
    {
        if (!entry.is_object())
        {
            out_error = "Read-set/watch entry must be a JSON object.";
            return false;
        }

        AssetId asset{};
        ObjectId object{};

        if (!ReadRequiredAssetId(entry, "asset", asset) ||
            !ReadOptionalObjectId(entry, "object", object))
        {
            out_error = "Read-set/watch entry has invalid 'asset' or 'object'.";
            return false;
        }

        const auto revIt = entry.find("revision");

        if (revIt == entry.end() || !revIt->is_number_unsigned())
        {
            out_error = "Read-set/watch entry missing unsigned integer 'revision'.";
            return false;
        }

        out.push_back(ReadSetEntry
        {
            .Asset = asset,
            .Object = object,
            .ReadRevision = Revision{ revIt->get<uint64_t>() },
        });
    }

    return true;
}

void AppendUniqueTarget(std::vector<std::pair<AssetId, ObjectId>>& targets,
                        const AssetId& asset,
                        ObjectId object)
{
    for (const auto& existing : targets)
    {
        if (existing.first == asset && existing.second == object)
        {
            return;
        }
    }

    targets.emplace_back(asset, object);
}

void PopulateReadSetFromSnapshot(const Snapshot& snapshot,
                                 std::span<const ProposalOp> ops,
                                 std::vector<ReadSetEntry>& out_read_set)
{
    std::vector<std::pair<AssetId, ObjectId>> targets;

    for (const ProposalOp& op : ops)
    {
        std::visit(
            [&targets](const auto& typed)
            {
                using T = std::decay_t<decltype(typed)>;

                if constexpr (std::is_same_v<T, OpSetField> ||
                              std::is_same_v<T, OpAddObject> ||
                              std::is_same_v<T, OpRemoveObject> ||
                              std::is_same_v<T, OpResizeSequence> ||
                              std::is_same_v<T, OpEmplaceOptional> ||
                              std::is_same_v<T, OpResetOptional> ||
                              std::is_same_v<T, OpSetVariantIndex>)
                {
                    AppendUniqueTarget(targets, typed.Asset, typed.Object);
                }
                else
                {
                    AppendUniqueTarget(targets, typed.Asset, ObjectId{ 0 });
                }
            },
            op);
    }

    out_read_set.clear();
    out_read_set.reserve(targets.size());

    for (const auto& [asset, object] : targets)
    {
        const std::optional<ObjectRevisionInfo> info = snapshot.RevisionOf(asset, object);
        out_read_set.push_back(ReadSetEntry
        {
            .Asset = asset,
            .Object = object,
            .ReadRevision = info.has_value() ? info->Rev : Revision{ 0 },
        });
    }
}

[[nodiscard]] std::string SerializeStaleObjects(std::span<const StaleObject> stale)
{
    Json arr = Json::array();

    for (const StaleObject& entry : stale)
    {
        arr.push_back(Json{
            { "asset", entry.Asset.ToUuidString() },
            { "object", entry.Object.Value },
            { "expected", entry.Expected.Value },
            { "actual", entry.Actual.Value },
            { "lastModifiedBy", Json{
                { "kind", std::string{ ToString(entry.LastModifiedBy.Kind) } },
                { "name", entry.LastModifiedBy.Name },
            } },
        });
    }

    return arr.dump();
}

[[nodiscard]] std::string SerializeDiagnostics(std::span<const VerityDiagnostic> diagnostics)
{
    Json arr = Json::array();

    for (const VerityDiagnostic& diag : diagnostics)
    {
        arr.push_back(Json{
            { "severity", diag.Severity == DiagnosticSeverity::Error ? "Error" : "Warning" },
            { "code", std::string{ ToString(diag.Code) } },
            { "path", diag.Path },
            { "message", diag.Message },
        });
    }

    return arr.dump();
}

[[nodiscard]] std::vector<std::string> ParseTagsCsv(std::string_view text)
{
    std::vector<std::string> tags;
    size_t pos = 0u;

    while (pos < text.size())
    {
        while (pos < text.size() &&
               (text[pos] == ',' || text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n'))
        {
            ++pos;
        }

        const size_t start = pos;

        while (pos < text.size() &&
               text[pos] != ',' && text[pos] != ' ' && text[pos] != '\t' && text[pos] != '\n')
        {
            ++pos;
        }

        if (pos > start)
        {
            tags.emplace_back(text.substr(start, pos - start));
        }
    }

    return tags;
}

[[nodiscard]] bool IsWatchSetChanged(const Snapshot& snapshot,
                                     std::span<const ReadSetEntry> watch_set) noexcept
{
    for (const ReadSetEntry& entry : watch_set)
    {
        const std::optional<ObjectRevisionInfo> info = snapshot.RevisionOf(entry.Asset, entry.Object);
        const uint64_t actual = info.has_value() ? info->Rev.Value : 0u;

        if (actual != entry.ReadRevision.Value)
        {
            return true;
        }
    }

    return false;
}
} // namespace

VerityToolSet::VerityToolSet(VerityHost& _host) :
    host{ _host }
{
}

VerityToolSet::~VerityToolSet()
{
    if (host.IsOpen())
    {
        host.GetCommitter().CancelAsyncWaiters(this);
    }

    while (wakeRing.TryPop().has_value())
    {
    }

    pendingWaits.clear();
    readIndex.Close();
}

agent::ToolResultCode VerityToolSet::RegisterAll(agent::ToolRegistry& registry)
{
    agent::ToolResultCode code = registry.AddCommand(proposeCmd);

    if (code != agent::ToolResultCode::Success)
    {
        return code;
    }

    code = registry.AddCommand(undoCmd);

    if (code != agent::ToolResultCode::Success)
    {
        return code;
    }

    code = registry.AddCommand(snapshotCmd);

    if (code != agent::ToolResultCode::Success)
    {
        return code;
    }

    code = registry.AddCommand(waitChangeCmd);

    if (code != agent::ToolResultCode::Success)
    {
        return code;
    }

    return registry.AddCommand(queryCmd);
}

void VerityToolSet::onAsyncWake(void* user_data, Revision triggered_revision) noexcept
{
    VerityToolSet* self = static_cast<VerityToolSet*>(user_data);

    if (self == nullptr)
    {
        return;
    }

    if (triggered_revision.Value == 0u)
    {
        self->stopObserved.store(true, std::memory_order_release);
    }

    const AsyncWaitCompletion completion
    {
        .TokenId = 0u,
        .TriggeredRevision = triggered_revision.Value,
    };

    if (!self->wakeRing.TryPush(completion))
    {
        self->wakeOverflow.store(true, std::memory_order_release);
    }
}

void VerityToolSet::Pump()
{
    bool checkChanges = false;
    uint64_t latestRevision = 0u;
    bool stopped = stopObserved.exchange(false, std::memory_order_acq_rel);

    while (const std::optional<AsyncWaitCompletion> item = wakeRing.TryPop())
    {
        if (item->TriggeredRevision == 0u)
        {
            stopped = true;
        }
        else
        {
            checkChanges = true;
            latestRevision = std::max(latestRevision, item->TriggeredRevision);
        }
    }

    if (wakeOverflow.exchange(false, std::memory_order_acq_rel))
    {
        checkChanges = true;
    }

    if (stopped)
    {
        for (auto& [tokenId, wait] : pendingWaits)
        {
            static_cast<void>(tokenId);
            wait.Token.Complete(WaitChangeReply{ .TriggeredRevision = 0u, .Stopped = true });
        }

        pendingWaits.clear();
        return;
    }

    if (!checkChanges || pendingWaits.empty())
    {
        return;
    }

    const SnapshotHandle snapshot = host.ReadSnapshot();

    if (!snapshot.IsValid())
    {
        return;
    }

    const uint64_t triggeredRev = latestRevision != 0u ? latestRevision : snapshot->CommitRevision.Value;

    for (auto it = pendingWaits.begin(); it != pendingWaits.end();)
    {
        if (IsWatchSetChanged(*snapshot, it->second.WatchSet))
        {
            it->second.Token.Complete(WaitChangeReply{ .TriggeredRevision = triggeredRev, .Stopped = false });
            it = pendingWaits.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void VerityToolSet::ProposeCommand::Run(const Params& params, agent::ReplyToken<Reply> token)
{
    Owner->runPropose(params, std::move(token));
}

void VerityToolSet::UndoCommand::Run(const Params& params, agent::ReplyToken<Reply> token)
{
    Owner->runUndo(params, std::move(token));
}

void VerityToolSet::SnapshotCommand::Run(const Params& params, agent::ReplyToken<Reply> token)
{
    Owner->runSnapshot(params, std::move(token));
}

void VerityToolSet::WaitChangeCommand::Run(const Params& params, agent::ReplyToken<Reply> token)
{
    Owner->runWaitChange(params, std::move(token));
}

void VerityToolSet::QueryCommand::Run(const Params& params, agent::ReplyToken<Reply> token)
{
    Owner->runQuery(params, std::move(token));
}

void VerityToolSet::runPropose(const ProposeParams& params, agent::ReplyToken<ProposeReply> token)
{
    const Json parsed = Json::parse(params.ProposalJson.begin(), params.ProposalJson.end(), nullptr, false);

    if (parsed.is_discarded() || !parsed.is_object())
    {
        token.Fail("ProposalJson must be a valid JSON object.");
        return;
    }

    std::vector<ReadSetEntry> readSet;
    const auto readSetIt = parsed.find("readSet");

    if (readSetIt != parsed.end())
    {
        std::string readSetError;

        if (!ParseReadSetArray(*readSetIt, readSet, readSetError))
        {
            token.Fail(std::move(readSetError));
            return;
        }
    }

    const auto opsIt = parsed.find("ops");

    if (opsIt == parsed.end() || !opsIt->is_array())
    {
        token.Fail("ProposalJson missing 'ops' array.");
        return;
    }

    std::vector<ProposalOp> ops;
    ops.reserve(opsIt->size());

    for (const Json& opJson : *opsIt)
    {
        ProposalOp op{};
        std::string opError;

        if (!ParseOp(opJson, op, opError))
        {
            token.Fail(std::move(opError));
            return;
        }

        ops.push_back(std::move(op));
    }

    const ProposerId proposerId{ .Kind = ProposerKind::Agent, .Name = params.ProposerName };
    CommitResult result{};

    if (params.UseRetryHelper && readSet.empty())
    {
        Proposer proposer{ host.GetCommitter(), proposerId };
        result = proposer.Commit([&](const Snapshot& snapshot)
        {
            Proposal proposal{};
            proposal.Proposer = proposerId;
            proposal.Description = params.Description;
            proposal.Ops = ops;
            PopulateReadSetFromSnapshot(snapshot, ops, proposal.ReadSet);
            return proposal;
        });
    }
    else
    {
        Proposal proposal{};
        proposal.Proposer = proposerId;
        proposal.Description = params.Description;
        proposal.ReadSet = std::move(readSet);
        proposal.Ops = std::move(ops);
        result = host.GetCommitter().Submit(std::move(proposal));
    }

    token.Complete(ProposeReply
    {
        .Status = std::string{ ToString(result.Status) },
        .Revision = result.CommittedRevision.Value,
        .StaleJson = SerializeStaleObjects(result.StaleObjects),
        .DiagnosticsJson = SerializeDiagnostics(result.Diagnostics),
    });
}

void VerityToolSet::runUndo(const UndoParams& params, agent::ReplyToken<UndoReply> token)
{
    const ProposerId proposerId{ .Kind = ProposerKind::Agent, .Name = params.ProposerName };
    CommitResult result = params.Redo ? host.GetCommitter().Redo(proposerId)
                                      : host.GetCommitter().Undo(proposerId);

    token.Complete(UndoReply
    {
        .Status = std::string{ ToString(result.Status) },
        .Revision = result.CommittedRevision.Value,
        .StaleJson = SerializeStaleObjects(result.StaleObjects),
        .DiagnosticsJson = SerializeDiagnostics(result.Diagnostics),
    });
}

void VerityToolSet::runSnapshot(const SnapshotParams& params, agent::ReplyToken<SnapshotReply> token)
{
    const SnapshotHandle snapshot = host.ReadSnapshot();

    if (!snapshot.IsValid())
    {
        token.Fail("Host snapshot is not available.");
        return;
    }

    if (params.AssetId.empty())
    {
        Json list = Json::array();
        const std::vector<const AssetSnapshot*> sorted = snapshot->ListSortedById();

        for (const AssetSnapshot* asset : sorted)
        {
            list.push_back(Json{
                { "id", asset->Document.Header.Id.ToUuidString() },
                { "type", asset->Document.Header.Type },
                { "schema", asset->Document.Header.SchemaVersion },
                { "name", asset->Document.Header.Name },
                { "logicalPath", asset->LogicalPath },
                { "diskPath", asset->DiskPath },
                { "revision", asset->AssetRevision.Value },
                { "readOnly", asset->Document.ReadOnly },
                { "tags", asset->Document.Header.Tags },
                { "prototype", asset->Document.Header.Prototype.has_value()
                                   ? Json(asset->Document.Header.Prototype->ToUuidString())
                                   : Json(nullptr) },
            });
        }

        token.Complete(SnapshotReply
        {
            .Revision = snapshot->CommitRevision.Value,
            .Epoch = snapshot->Epoch,
            .SnapshotJson = list.dump(),
        });
        return;
    }

    const std::optional<AssetId> assetId = ParseAssetId(params.AssetId);

    if (!assetId.has_value())
    {
        token.Fail("Invalid AssetId UUID.");
        return;
    }

    const AssetSnapshot* asset = snapshot->Find(*assetId);

    if (asset == nullptr)
    {
        token.Fail("Asset not found in snapshot.");
        return;
    }

    Json objectRevisions = Json::object();

    for (const auto& [objId, info] : asset->ObjectRevisions)
    {
        objectRevisions[std::to_string(objId.Value)] = Json{
            { "revision", info.Rev.Value },
            { "modifiedBy", Json{
                { "kind", std::string{ ToString(info.ModifiedBy.Kind) } },
                { "name", info.ModifiedBy.Name },
            } },
        };
    }

    const Json full{
        { "id", asset->Document.Header.Id.ToUuidString() },
        { "type", asset->Document.Header.Type },
        { "schema", asset->Document.Header.SchemaVersion },
        { "name", asset->Document.Header.Name },
        { "logicalPath", asset->LogicalPath },
        { "diskPath", asset->DiskPath },
        { "revision", asset->AssetRevision.Value },
        { "readOnly", asset->Document.ReadOnly },
        { "tags", asset->Document.Header.Tags },
        { "prototype", asset->Document.Header.Prototype.has_value()
                           ? Json(asset->Document.Header.Prototype->ToUuidString())
                           : Json(nullptr) },
        { "dataJson", asset->Document.DataJson },
        { "objectRevisions", std::move(objectRevisions) },
    };

    token.Complete(SnapshotReply
    {
        .Revision = snapshot->CommitRevision.Value,
        .Epoch = snapshot->Epoch,
        .SnapshotJson = full.dump(),
    });
}

void VerityToolSet::runWaitChange(const WaitChangeParams& params, agent::ReplyToken<WaitChangeReply> token)
{
    const Json parsed = Json::parse(params.WatchJson.begin(), params.WatchJson.end(), nullptr, false);

    if (parsed.is_discarded())
    {
        token.Fail("WatchJson must be valid JSON.");
        return;
    }

    std::vector<ReadSetEntry> watchSet;
    std::string parseError;

    if (!ParseReadSetArray(parsed, watchSet, parseError))
    {
        token.Fail(std::move(parseError));
        return;
    }

    if (watchSet.empty())
    {
        token.Fail("WatchJson must contain at least one watch entry.");
        return;
    }

    const SnapshotHandle snapshot = host.ReadSnapshot();

    if (snapshot.IsValid() && IsWatchSetChanged(*snapshot, watchSet))
    {
        token.Complete(WaitChangeReply
        {
            .TriggeredRevision = snapshot->CommitRevision.Value,
            .Stopped = false,
        });
        return;
    }

    const uint64_t tokenId = nextWaitTokenId++;
    pendingWaits.emplace(tokenId, PendingWait{ .WatchSet = watchSet, .Token = std::move(token) });

    if (!host.GetCommitter().RegisterAsyncWaiter(std::move(watchSet), &VerityToolSet::onAsyncWake, this))
    {
        auto iter = pendingWaits.find(tokenId);

        if (iter != pendingWaits.end())
        {
            iter->second.Token.Complete(WaitChangeReply{ .TriggeredRevision = 0u, .Stopped = true });
            pendingWaits.erase(iter);
        }
    }
}

void VerityToolSet::runQuery(const QueryParams& params, agent::ReplyToken<QueryReply> token)
{
    if (!readIndex.IsOpen())
    {
        const IndexResult openRes = host.OpenReadOnlyIndex(readIndex);

        if (!openRes.Succeeded())
        {
            token.Fail("Failed to open read-only AssetIndex: " + openRes.Message);
            return;
        }
    }

    if (params.Kind == "search")
    {
        const std::vector<std::string> tags = ParseTagsCsv(params.TagsCsv);
        std::vector<std::string_view> tagViews;
        tagViews.reserve(tags.size());

        for (const std::string& tag : tags)
        {
            tagViews.push_back(tag);
        }

        const std::vector<IndexedAsset> matches = readIndex.Search(params.Text, tagViews);
        Json arr = Json::array();

        for (const IndexedAsset& asset : matches)
        {
            arr.push_back(Json{
                { "id", asset.Id.ToUuidString() },
                { "type", asset.Type },
                { "schema", asset.SchemaVersion },
                { "path", asset.Path },
                { "diskPath", asset.DiskPath },
                { "name", asset.Name },
                { "slug", asset.Slug },
                { "revision", asset.Revision },
                { "readOnly", asset.ReadOnly },
            });
        }

        token.Complete(QueryReply{ .ResultsJson = arr.dump() });
        return;
    }

    if (params.Kind == "uses" || params.Kind == "needs")
    {
        const std::optional<AssetId> id = ParseAssetId(params.AssetId);

        if (!id.has_value())
        {
            token.Fail("Invalid AssetId UUID for dependency query.");
            return;
        }

        const std::vector<IndexedDependency> deps =
            params.Kind == "uses" ? readIndex.WhatUses(*id, params.IncludeLinks)
                                  : readIndex.WhatNeeds(*id, params.IncludeLinks);
        Json arr = Json::array();

        for (const IndexedDependency& dep : deps)
        {
            arr.push_back(Json{
                { "id", dep.Id.ToUuidString() },
                { "path", dep.Path },
                { "type", dep.Type },
                { "depth", dep.Depth },
            });
        }

        token.Complete(QueryReply{ .ResultsJson = arr.dump() });
        return;
    }

    if (params.Kind == "orphans")
    {
        const std::vector<BlobRef> orphans = readIndex.OrphanBlobs();
        Json arr = Json::array();

        for (const BlobRef& blob : orphans)
        {
            arr.push_back(Json{
                { "digest", blob.Digest.ToHex() },
                { "sizeBytes", blob.SizeBytes },
            });
        }

        token.Complete(QueryReply{ .ResultsJson = arr.dump() });
        return;
    }

    if (params.Kind == "problems")
    {
        const std::vector<IndexedProblem> problems = readIndex.Problems();
        Json arr = Json::array();

        for (const IndexedProblem& problem : problems)
        {
            arr.push_back(Json{
                { "id", problem.Id.IsValid() ? Json(problem.Id.ToUuidString()) : Json(nullptr) },
                { "diskPath", problem.DiskPath },
                { "severity", problem.Severity == DiagnosticSeverity::Error ? "Error" : "Warning" },
                { "code", problem.Code },
                { "fieldPath", problem.FieldPath },
                { "message", problem.Message },
            });
        }

        token.Complete(QueryReply{ .ResultsJson = arr.dump() });
        return;
    }

    token.Fail("Unknown query kind: " + params.Kind);
}
} // namespace vy::tools
