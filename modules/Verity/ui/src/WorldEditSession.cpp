#include "verity/ui/WorldEditSession.hpp"
#include "math/MathDouble.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Proposer.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "world/WorldTypes.hpp"
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy::ui
{
namespace
{
using Json = nlohmann::json;

constexpr std::string_view k_WorldPlacedItemType{ "world.PlacedItem" };

bool IsFiniteDouble3(const math::Double3& value) noexcept
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

std::optional<std::string> MakeDouble3Json(const math::Double3& value)
{
    if (!IsFiniteDouble3(value))
    {
        return std::nullopt;
    }

    const Json object
    {
        { "x", value.x == 0.0 ? 0.0 : value.x },
        { "y", value.y == 0.0 ? 0.0 : value.y },
        { "z", value.z == 0.0 ? 0.0 : value.z },
    };

    return object.dump();
}

std::string MakeFloat4Json(const std::array<float, 4>& value)
{
    Json array = Json::array();
    for (const float component : value)
    {
        array.push_back(component == 0.0f ? 0.0 : static_cast<double>(component));
    }

    return array.dump();
}

CommitResult MakeSessionError(VerityCode code, std::string path, std::string message)
{
    CommitResult result{};
    result.Status = CommitStatus::InvalidProposal;
    result.Diagnostics.push_back(VerityDiagnostic
    {
        .Severity = DiagnosticSeverity::Error,
        .Code = code,
        .Path = std::move(path),
        .Message = std::move(message),
    });
    return result;
}

struct CreateItemBuilder
{
    ProposerId Id;
    AssetId ItemId;
    AssetId LevelId;
    std::string Name;
    std::string LogicalPath;
    std::string InitialDataJson;
    std::string SortKey;

    Proposal operator()(const Snapshot& /*snapshot*/) const
    {
        Proposal proposal{};
        proposal.Proposer = Id;
        proposal.Description = "Spawn " + Name;
        proposal.Ops.push_back(OpCreateAsset
        {
            .Asset = ItemId,
            .Type = std::string{ k_WorldPlacedItemType },
            .LogicalPath = LogicalPath,
            .Name = Name,
            .InitialDataJson = InitialDataJson,
            .Tags = {},
            .Prototype = std::nullopt,
            .ContainerId = LevelId,
            .SortKey = SortKey,
            .Links = {},
        });
        return proposal;
    }
};

struct DeleteItemBuilder
{
    ProposerId Id;
    AssetId ItemId;

    Proposal operator()(const Snapshot& snapshot) const
    {
        const std::optional<ObjectRevisionInfo> info = snapshot.RevisionOf(ItemId, ObjectId{ 0 });
        const Revision expectedRev = info.has_value() ? info->Rev : Revision{ 0 };

        Proposal proposal{};
        proposal.Proposer = Id;
        proposal.Description = "Delete item";
        proposal.ReadSet.push_back(ReadSetEntry
        {
            .Asset = ItemId,
            .Object = ObjectId{ 0 },
            .ReadRevision = expectedRev,
        });
        proposal.Ops.push_back(OpDeleteAsset
        {
            .Asset = ItemId,
        });
        return proposal;
    }
};

struct TransformDragBuilder
{
    ProposerId Id;
    AssetId ItemId;
    std::string PositionJson;
    std::string RotationJson;

    Proposal operator()(const Snapshot& snapshot) const
    {
        const std::optional<ObjectRevisionInfo> info = snapshot.RevisionOf(ItemId, ObjectId{ 0 });
        const Revision expectedRev = info.has_value() ? info->Rev : Revision{ 0 };

        Proposal proposal{};
        proposal.Proposer = Id;
        proposal.Description = "Transform item";
        proposal.ReadSet.push_back(ReadSetEntry
        {
            .Asset = ItemId,
            .Object = ObjectId{ 0 },
            .ReadRevision = expectedRev,
        });
        proposal.Ops.push_back(OpSetField
        {
            .Asset = ItemId,
            .Object = ObjectId{ 0 },
            .FieldPath = "Position",
            .ValueJson = PositionJson,
        });
        proposal.Ops.push_back(OpSetField
        {
            .Asset = ItemId,
            .Object = ObjectId{ 0 },
            .FieldPath = "Rotation",
            .ValueJson = RotationJson,
        });
        return proposal;
    }
};
} // namespace

WorldEditSession::WorldEditSession(VerityHost& _host, ProposerId _proposer_id) :
    host{ &_host },
    proposerId{ std::move(_proposer_id) }
{
}

SpawnItemResult WorldEditSession::SpawnItem(const AssetId& level_id,
                                            std::string_view name,
                                            const world::PlacedItem& item,
                                            std::string_view sort_key)
{
    SpawnItemResult output{};

    if (!level_id.IsValid())
    {
        output.Commit = MakeSessionError(VerityCode::InvalidHeader,
                                         "level_id",
                                         "Cannot spawn item into an invalid Level AssetId.");
        lastResult = output.Commit;
        return output;
    }

    world::PlacedItem canonicalItem = item;
    canonicalItem.Rotation = world::CanonicalizeQuaternion(canonicalItem.Rotation);

    const EncodeDataResult encoded = EncodeTypedDataErased(
        foundation::reflect::GetTypeInfo<world::PlacedItem>(),
        &canonicalItem);

    if (!encoded.Succeeded())
    {
        output.Commit.Status = CommitStatus::InvalidProposal;
        output.Commit.Diagnostics = encoded.Diagnostics;
        lastResult = output.Commit;
        return output;
    }

    const AssetId itemId = GenerateAssetId();
    const std::string itemName{ name.empty() ? std::string_view{ "item" } : name };
    const std::string slug = SanitizeSlug(itemName);
    const std::string logicalPath = "levels/" + (slug.empty() ? std::string{ "item" } : slug);

    CreateItemBuilder builder{
        .Id = proposerId,
        .ItemId = itemId,
        .LevelId = level_id,
        .Name = itemName,
        .LogicalPath = logicalPath,
        .InitialDataJson = encoded.DataJson,
        .SortKey = std::string{ sort_key },
    };

    vy::Proposer proposer{ host->GetCommitter(), proposerId };
    output.Commit = proposer.Commit(builder);
    if (output.Commit.Succeeded())
    {
        output.ItemId = itemId;
    }

    lastResult = output.Commit;
    return output;
}

CommitResult WorldEditSession::DeleteItem(const AssetId& item_id)
{
    if (!item_id.IsValid())
    {
        lastResult = MakeSessionError(VerityCode::InvalidHeader,
                                      "item_id",
                                      "Cannot delete an invalid AssetId.");
        return lastResult;
    }

    previewOverlay.ClearAsset(item_id);

    DeleteItemBuilder builder{
        .Id = proposerId,
        .ItemId = item_id,
    };

    vy::Proposer proposer{ host->GetCommitter(), proposerId };
    lastResult = proposer.Commit(builder);
    return lastResult;
}

void WorldEditSession::UpdateTransformPreview(const AssetId& item_id,
                                              const math::Double3& position,
                                              const std::array<float, 4>& rotation)
{
    if (!item_id.IsValid() || !IsFiniteDouble3(position))
    {
        return;
    }

    const std::array<float, 4> canonicalRotation = world::CanonicalizeQuaternion(rotation);

    Json patch = Json::object();
    patch["Position"] = Json
    {
        { "x", position.x == 0.0 ? 0.0 : position.x },
        { "y", position.y == 0.0 ? 0.0 : position.y },
        { "z", position.z == 0.0 ? 0.0 : position.z },
    };
    patch["Rotation"] = Json::array({
        canonicalRotation[0] == 0.0f ? 0.0 : static_cast<double>(canonicalRotation[0]),
        canonicalRotation[1] == 0.0f ? 0.0 : static_cast<double>(canonicalRotation[1]),
        canonicalRotation[2] == 0.0f ? 0.0 : static_cast<double>(canonicalRotation[2]),
        canonicalRotation[3] == 0.0f ? 0.0 : static_cast<double>(canonicalRotation[3]),
    });

    previewOverlay.SetDataJson(item_id, patch.dump());
}

void WorldEditSession::CancelPreview(const AssetId& item_id)
{
    previewOverlay.ClearAsset(item_id);
}

CommitResult WorldEditSession::CommitTransformDrag(const AssetId& item_id,
                                                   const math::Double3& position,
                                                   const std::array<float, 4>& rotation)
{
    if (!item_id.IsValid())
    {
        lastResult = MakeSessionError(VerityCode::InvalidHeader,
                                      "item_id",
                                      "Cannot commit transform for an invalid AssetId.");
        return lastResult;
    }

    const std::optional<std::string> posJson = MakeDouble3Json(position);
    if (!posJson.has_value())
    {
        lastResult = MakeSessionError(VerityCode::NonFiniteNumber,
                                      "Position",
                                      "Transform position contains NaN or infinity.");
        return lastResult;
    }

    const std::array<float, 4> canonicalRotation = world::CanonicalizeQuaternion(rotation);
    const std::string rotJson = MakeFloat4Json(canonicalRotation);

    previewOverlay.ClearAsset(item_id);

    TransformDragBuilder builder{
        .Id = proposerId,
        .ItemId = item_id,
        .PositionJson = *posJson,
        .RotationJson = rotJson,
    };

    vy::Proposer proposer{ host->GetCommitter(), proposerId };
    lastResult = proposer.Commit(builder);
    return lastResult;
}

CommitResult WorldEditSession::Undo()
{
    lastResult = host->GetCommitter().Undo(proposerId);
    return lastResult;
}

CommitResult WorldEditSession::Redo()
{
    lastResult = host->GetCommitter().Redo(proposerId);
    return lastResult;
}

const PreviewOverlay& WorldEditSession::Overlay() const noexcept
{
    return previewOverlay;
}

PreviewOverlay& WorldEditSession::Overlay() noexcept
{
    return previewOverlay;
}

VerityHost& WorldEditSession::Host() const noexcept
{
    return *host;
}

const ProposerId& WorldEditSession::Proposer() const noexcept
{
    return proposerId;
}

const CommitResult& WorldEditSession::LastResult() const noexcept
{
    return lastResult;
}
} // namespace vy::ui
