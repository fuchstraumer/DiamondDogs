#include "world/runtime/WorldLowering.hpp"
#include "assets/AssetTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "world/WorldTypes.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace world::runtime
{
namespace
{
constexpr std::string_view k_WorldFrameType{ "world.Frame" };
constexpr std::string_view k_WorldLevelType{ "world.Level" };
constexpr std::string_view k_WorldPlacedItemType{ "world.PlacedItem" };

void PushError(std::vector<vy::VerityDiagnostic>& diagnostics,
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

void AppendDiagnostics(std::vector<vy::VerityDiagnostic>& target,
                       const std::vector<vy::VerityDiagnostic>& source)
{
    target.append_range(source);
}

template<typename T>
[[nodiscard]] vy::VerityCode FlattenAndDecode(const vy::Snapshot& snapshot,
                                              const vy::AssetId& asset_id,
                                              const vy::PreviewOverlay* overlay,
                                              const vy::TypeRegistry& registry,
                                              std::string_view expected_type,
                                              T& out_value,
                                              std::vector<vy::VerityDiagnostic>& diagnostics)
{
    const vy::FlattenedAssetResult flattened = vy::FlattenAsset(snapshot, asset_id, registry, overlay);

    if (!flattened.Succeeded())
    {
        AppendDiagnostics(diagnostics, flattened.Diagnostics);
        return flattened.Code;
    }

    if (flattened.Type != expected_type)
    {
        PushError(diagnostics,
                  vy::VerityCode::InvalidHeader,
                  "type",
                  std::format("Expected asset type '{}' but got '{}'.", expected_type, flattened.Type));
        return vy::VerityCode::InvalidHeader;
    }

    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    return vy::DecodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(),
                                     &out_value,
                                     flattened.FlattenedDataJson,
                                     refs,
                                     blobs,
                                     diagnostics);
}

struct SortedItemEntry
{
    std::string_view SortKey;
    vy::AssetId Id{};
    const vy::AssetSnapshot* Asset{ nullptr };
};

bool CompareSortedItemEntry(const SortedItemEntry& left, const SortedItemEntry& right) noexcept
{
    if (left.SortKey != right.SortKey)
    {
        return left.SortKey < right.SortKey;
    }

    return left.Id < right.Id;
}

[[nodiscard]] vy::VerityCode LowerPlacedItems(const vy::Snapshot& snapshot,
                                              const vy::AssetId& level_id,
                                              const vy::PreviewOverlay* overlay,
                                              const vy::TypeRegistry& registry,
                                              LoweredLevelResult& out_result)
{
    std::vector<SortedItemEntry> items;

    for (const vy::AssetSnapshot* asset : snapshot.ListSortedById())
    {
        if (asset == nullptr)
        {
            continue;
        }

        if (asset->Document.Header.Type == k_WorldPlacedItemType &&
            asset->Document.Header.ContainerId == level_id)
        {
            items.push_back(SortedItemEntry
            {
                .SortKey = asset->Document.Header.SortKey,
                .Id = asset->Document.Header.Id,
                .Asset = asset,
            });
        }
    }

    std::ranges::sort(items, CompareSortedItemEntry);
    out_result.SideTable.Entries.reserve(items.size());

    for (const SortedItemEntry& entry : items)
    {
        world::PlacedItem placed{};
        const vy::VerityCode itemDecodeCode = FlattenAndDecode(snapshot,
                                                               entry.Id,
                                                               overlay,
                                                               registry,
                                                               k_WorldPlacedItemType,
                                                               placed,
                                                               out_result.Diagnostics);

        if (itemDecodeCode != vy::VerityCode::Success)
        {
            return itemDecodeCode;
        }

        const std::array<float, 4> canonicalRotation = world::CanonicalizeQuaternion(placed.Rotation);

        if (const auto* box = std::get_if<world::PlaceholderBoxPayload>(&placed.Payload))
        {
            const int32_t rowIndex = static_cast<int32_t>(out_result.Tables.PlaceholderBoxes.size());
            out_result.Tables.PlaceholderBoxes.push_back(LoweredPlaceholderBoxRow
            {
                .FrameLocalPosition = placed.Position,
                .Rotation = canonicalRotation,
                .Shape = box->Shape,
                .HalfExtents = box->HalfExtents,
                .Color = box->Color,
                .Scale = box->Scale,
                .Visible = placed.Visible,
            });
            out_result.SideTable.Entries.push_back(SideTableEntry
            {
                .Table = LoweredTableKind::PlaceholderBox,
                .RowIndex = rowIndex,
                .Asset = entry.Id,
            });
        }
        else if (const auto* mesh = std::get_if<world::StaticMeshPayload>(&placed.Payload))
        {
            const int32_t rowIndex = static_cast<int32_t>(out_result.Tables.StaticMeshes.size());
            const int32_t overrideOffset = static_cast<int32_t>(out_result.Tables.MaterialOverridePool.size());
            const int32_t overrideCount = static_cast<int32_t>(mesh->MaterialOverrides.size());

            for (const vy::Ref<asset::Material>& overrideRef : mesh->MaterialOverrides)
            {
                out_result.Tables.MaterialOverridePool.push_back(overrideRef.Id);
            }

            out_result.Tables.StaticMeshes.push_back(LoweredStaticMeshRow
            {
                .FrameLocalPosition = placed.Position,
                .Rotation = canonicalRotation,
                .MeshAsset = mesh->Mesh.Id,
                .MaterialOverrideOffset = overrideOffset,
                .MaterialOverrideCount = overrideCount,
                .Scale = mesh->Scale,
                .Visible = placed.Visible,
            });
            out_result.SideTable.Entries.push_back(SideTableEntry
            {
                .Table = LoweredTableKind::StaticMesh,
                .RowIndex = rowIndex,
                .Asset = entry.Id,
            });
        }
    }

    return vy::VerityCode::Success;
}
} // namespace

std::span<const vy::AssetId> LoweredWorldTables::MaterialOverridesFor(
    const LoweredStaticMeshRow& row) const noexcept
{
    if (row.MaterialOverrideOffset < 0 || row.MaterialOverrideCount <= 0)
    {
        return {};
    }

    const size_t offset = static_cast<size_t>(row.MaterialOverrideOffset);
    const size_t count = static_cast<size_t>(row.MaterialOverrideCount);

    if (offset > MaterialOverridePool.size() || count > (MaterialOverridePool.size() - offset))
    {
        return {};
    }

    return std::span<const vy::AssetId>{ MaterialOverridePool.data() + offset, count };
}

vy::AssetId WorldLoweringSideTable::LookupAsset(LoweredTableKind table, int32_t row_index) const noexcept
{
    if (table == LoweredTableKind::Invalid || row_index < 0)
    {
        return vy::AssetId{};
    }

    const size_t directIndex = static_cast<size_t>(row_index);

    if (directIndex < Entries.size() &&
        Entries[directIndex].Table == table &&
        Entries[directIndex].RowIndex == row_index)
    {
        return Entries[directIndex].Asset;
    }

    for (const SideTableEntry& entry : Entries)
    {
        if (entry.Table == table && entry.RowIndex == row_index)
        {
            return entry.Asset;
        }
    }

    return vy::AssetId{};
}

LoweredLevelResult LowerLevelFromSnapshot(const vy::Snapshot& snapshot,
                                          const vy::AssetId& level_id,
                                          const vy::PreviewOverlay* overlay,
                                          const vy::TypeRegistry& registry)
{
    LoweredLevelResult result{};

    if (!level_id.IsValid())
    {
        PushError(result.Diagnostics,
                  vy::VerityCode::InvalidHeader,
                  "level_id",
                  "Level AssetId is invalid.");
        result.Code = vy::VerityCode::InvalidHeader;
        return result;
    }

    const vy::AssetSnapshot* levelAsset = snapshot.Find(level_id);

    if (levelAsset == nullptr)
    {
        PushError(result.Diagnostics,
                  vy::VerityCode::UnknownAssetType,
                  "level_id",
                  "Level asset was not found in snapshot.");
        result.Code = vy::VerityCode::UnknownAssetType;
        return result;
    }

    world::Level level{};
    const vy::VerityCode levelDecodeCode =
        FlattenAndDecode(snapshot, level_id, overlay, registry, k_WorldLevelType, level, result.Diagnostics);

    if (levelDecodeCode != vy::VerityCode::Success)
    {
        result.Code = levelDecodeCode;
        return result;
    }

    if (level.Frame.Id.IsValid())
    {
        world::Frame frame{};
        const vy::VerityCode frameDecodeCode = FlattenAndDecode(snapshot,
                                                                level.Frame.Id,
                                                                overlay,
                                                                registry,
                                                                k_WorldFrameType,
                                                                frame,
                                                                result.Diagnostics);

        if (frameDecodeCode != vy::VerityCode::Success)
        {
            result.Code = frameDecodeCode;
            return result;
        }

        result.Tables.FrameOriginFromRoot = frame.OriginFromRoot;
        result.Tables.FrameRotation = world::CanonicalizeQuaternion(frame.Rotation);
    }

    result.Code = LowerPlacedItems(snapshot, level_id, overlay, registry, result);
    return result;
}

math::Float3 CameraRelativePosition(const math::Double3& item_frame_local,
                                    const math::Double3& camera_frame_local) noexcept
{
    return (item_frame_local - camera_frame_local).ToFloat3();
}
} // namespace world::runtime
