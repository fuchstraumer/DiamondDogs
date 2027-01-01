#include "verity/ui/LevelOutlinerPanel.hpp"
#include "imgui.h"
#include "verity/AssetHeader.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldTypes.hpp"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy::ui
{
namespace
{
constexpr std::string_view k_WorldPlacedItemType{ "world.PlacedItem" };

bool CompareOutlinerEntry(const OutlinerItemEntry& left, const OutlinerItemEntry& right) noexcept
{
    if (left.SortKey != right.SortKey)
    {
        return left.SortKey < right.SortKey;
    }

    if (left.Name != right.Name)
    {
        return left.Name < right.Name;
    }

    return left.Id < right.Id;
}

// one past the largest sort key in use, so a name or a key does not repeat after a delete
int32_t NextItemIndex(std::span<const OutlinerItemEntry> items) noexcept
{
    int32_t largest = 0;

    for (const OutlinerItemEntry& entry : items)
    {
        int32_t index = 0;
        std::from_chars(entry.SortKey.data(), entry.SortKey.data() + entry.SortKey.size(), index);
        largest = std::max(largest, index);
    }

    return largest + 1;
}
} // namespace

std::string MakeSortKey(int32_t index)
{
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%06d", index);
    return std::string{ buffer };
}

void LevelOutlinerPanel::Refresh(const Snapshot& snapshot, const AssetId& level_id)
{
    activeLevelId = level_id;
    items.clear();

    if (!level_id.IsValid())
    {
        selectedItemId = AssetId{};
        return;
    }

    bool selectionStillPresent = false;

    for (const AssetSnapshot* asset : snapshot.ListSortedById())
    {
        if (asset == nullptr)
        {
            continue;
        }

        const AssetHeader& header = asset->Document.Header;
        if (header.Type != k_WorldPlacedItemType || header.ContainerId != level_id)
        {
            continue;
        }

        if (header.Id == selectedItemId)
        {
            selectionStillPresent = true;
        }

        items.push_back(OutlinerItemEntry
        {
            .Id = header.Id,
            .Name = header.Name,
            .SortKey = header.SortKey,
        });
    }

    std::ranges::sort(items, CompareOutlinerEntry);

    if (!selectionStillPresent)
    {
        selectedItemId = AssetId{};
    }
}

void LevelOutlinerPanel::RefreshFromHost(const VerityHost& host, const AssetId& level_id)
{
    const SnapshotHandle handle = host.ReadSnapshot();
    if (!handle.IsValid())
    {
        activeLevelId = level_id;
        items.clear();
        selectedItemId = AssetId{};
        return;
    }

    Refresh(*handle, level_id);
}

std::span<const OutlinerItemEntry> LevelOutlinerPanel::Items() const noexcept
{
    return items;
}

AssetId LevelOutlinerPanel::SelectedItemId() const noexcept
{
    return selectedItemId;
}

void LevelOutlinerPanel::SelectItem(const AssetId& item_id) noexcept
{
    selectedItemId = item_id;
}

SpawnItemResult LevelOutlinerPanel::SpawnPrimitive(WorldEditSession& session,
                                                   world::PrimitiveShape shape,
                                                   const math::Double3& position)
{
    const int32_t nextIndex = NextItemIndex(items);
    const std::string_view shapeLabel = world::ToString(shape);
    const std::string name = std::string{ shapeLabel } + " " + std::to_string(nextIndex);
    const std::string sortKey = MakeSortKey(nextIndex);

    world::PlacedItem item{};
    world::PlaceholderBoxPayload payload{};
    payload.Shape = shape;
    item.Position = position;
    item.Payload = payload;

    SpawnItemResult result = session.SpawnItem(activeLevelId, name, item, sortKey);
    if (result.Succeeded())
    {
        selectedItemId = result.ItemId;
        RefreshFromHost(session.Host(), activeLevelId);
    }

    return result;
}

SpawnItemResult LevelOutlinerPanel::SpawnDefaultCube(WorldEditSession& session)
{
    return SpawnPrimitive(session, world::PrimitiveShape::Box, math::Double3{ 0.0, 0.0, 0.0 });
}

CommitResult LevelOutlinerPanel::DeleteSelected(WorldEditSession& session)
{
    const CommitResult result = session.DeleteItem(selectedItemId);
    if (result.Succeeded())
    {
        selectedItemId = AssetId{};
        RefreshFromHost(session.Host(), activeLevelId);
    }

    return result;
}

void LevelOutlinerPanel::Draw(const VerityHost& host, const AssetId& level_id, WorldEditSession* session)
{
    RefreshFromHost(host, level_id);

    if (!ImGui::Begin("Level Outliner"))
    {
        ImGui::End();
        return;
    }

    if (session != nullptr && level_id.IsValid())
    {
        if (ImGui::Button("Spawn Cube"))
        {
            (void)SpawnDefaultCube(*session);
        }

        ImGui::SameLine();
        const bool canDelete = selectedItemId.IsValid();
        if (!canDelete)
        {
            ImGui::BeginDisabled();
        }

        if (ImGui::Button("Delete Selected") && canDelete)
        {
            (void)DeleteSelected(*session);
        }

        if (!canDelete)
        {
            ImGui::EndDisabled();
        }

        ImGui::Separator();
    }

    for (const OutlinerItemEntry& entry : items)
    {
        const bool isSelected = entry.Id == selectedItemId;
        const std::string label = (entry.Name.empty() ? std::string{ "(unnamed)" } : entry.Name) +
                                  "##" + entry.Id.ToUuidString();
        if (ImGui::Selectable(label.c_str(), isSelected))
        {
            selectedItemId = entry.Id;
        }
    }

    ImGui::End();
}
} // namespace vy::ui
