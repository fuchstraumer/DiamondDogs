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
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy::ui
{
namespace
{
constexpr std::string_view k_WorldPlacedItemType{ "world.PlacedItem" };

bool IsFiniteDouble3(const math::Double3& value) noexcept
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

void AppendJsonDouble(std::string& out, double value)
{
    const double normalized = value == 0.0 ? 0.0 : value;
    char buffer[64];
    const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), normalized);
    const std::string_view text{ buffer, static_cast<size_t>(converted.ptr - buffer) };
    out.append(text);

    if (text.find_first_of(".eE") == std::string_view::npos)
    {
        out.append(".0");
    }
}

void AppendDouble3Json(std::string& out, const math::Double3& value)
{
    out.append("{\"x\":");
    AppendJsonDouble(out, value.x);
    out.append(",\"y\":");
    AppendJsonDouble(out, value.y);
    out.append(",\"z\":");
    AppendJsonDouble(out, value.z);
    out.push_back('}');
}

void AppendFloat4Json(std::string& out, const std::array<float, 4>& value)
{
    out.push_back('[');

    for (size_t index = 0u; index < value.size(); ++index)
    {
        if (index > 0u)
        {
            out.push_back(',');
        }

        AppendJsonDouble(out, static_cast<double>(value[index]));
    }

    out.push_back(']');
}

std::optional<std::string> MakeDouble3Json(const math::Double3& value)
{
    if (!IsFiniteDouble3(value))
    {
        return std::nullopt;
    }

    std::string out;
    out.reserve(80u);
    AppendDouble3Json(out, value);
    return out;
}

std::string MakeFloat4Json(const std::array<float, 4>& value)
{
    std::string out;
    out.reserve(96u);
    AppendFloat4Json(out, value);
    return out;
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
    const std::string_view leaf = slug.empty() ? std::string_view{ "item" } : std::string_view{ slug };
    std::string logicalPath;
    logicalPath.reserve(7u + leaf.size());
    logicalPath.append("levels/");
    logicalPath.append(leaf);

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

    std::string patch;
    patch.reserve(192u);
    patch.append("{\"Position\":");
    AppendDouble3Json(patch, position);
    patch.append(",\"Rotation\":");
    AppendFloat4Json(patch, canonicalRotation);
    patch.push_back('}');

    previewOverlay.SetDataJson(item_id, std::move(patch));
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
