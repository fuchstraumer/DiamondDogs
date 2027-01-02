#include "verity/ui/LevelOutlinerPanel.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "math/MathDouble.hpp"
#include "utility/Delegate.hpp"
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
    lastSyncedRevision = snapshot.CommitRevision;
    hasSynced = true;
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
        lastSyncedRevision = Revision{};
        hasSynced = false;
        items.clear();
        selectedItemId = AssetId{};
        return;
    }

    if (hasSynced && activeLevelId == level_id && handle->CommitRevision == lastSyncedRevision)
    {
        syncSelectionAgainstItems();
        return;
    }

    Refresh(*handle, level_id);
}

void LevelOutlinerPanel::syncSelectionAgainstItems() noexcept
{
    if (!selectedItemId.IsValid())
    {
        return;
    }

    for (const OutlinerItemEntry& entry : items)
    {
        if (entry.Id == selectedItemId)
        {
            return;
        }
    }

    selectedItemId = AssetId{};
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

void LevelOutlinerPanel::SetIconProvider(Delegate<dd::ui::IconKind(const AssetId&)> provider) noexcept
{
    iconProvider = provider;
}

void LevelOutlinerPanel::Draw(const VerityHost& host, const AssetId& level_id, WorldEditSession* session)
{
    RefreshFromHost(host, level_id);
    const dd::ui::CompactScope compact{};

    if (!ImGui::Begin("Outliner"))
    {
        ImGui::End();
        return;
    }

    const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
    const float iconColumn = dd::ui::Px(22.0f);
    const float rowHeight = ImGui::GetFrameHeight();
    bool deleteRequested = false;

    // an icon and a name over a selectable that spans the row
    const auto drawRow = [&](const char* id, dd::ui::IconKind icon, const char* name, float indent, bool selected)
    {
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::Selectable(id, selected, ImGuiSelectableFlags_None, ImVec2{ 0.0f, rowHeight });
        const float centerY = start.y + (0.5f * rowHeight);
        dd::ui::DrawIconAt(icon, start.x + indent + (0.5f * iconColumn), centerY, 13.0f,
                           selected ? theme.Colors.Accent : theme.Colors.TextLabel);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2{ start.x + indent + iconColumn + dd::ui::Px(4.0f), centerY - (0.5f * ImGui::GetFontSize()) },
            selected ? theme.Colors.TextValue : theme.Colors.TextLabel, name);
        return clicked;
    };

    (void)drawRow("##level", dd::ui::IconKind::Level, "Level", 0.0f, false);

    for (int32_t rowIndex = 0; rowIndex < static_cast<int32_t>(items.size()); ++rowIndex)
    {
        const OutlinerItemEntry& entry = items[static_cast<size_t>(rowIndex)];
        const char* name = entry.Name.empty() ? "(unnamed)" : entry.Name.c_str();
        const dd::ui::IconKind icon = iconProvider ? iconProvider(entry.Id) : dd::ui::IconKind::Box;

        ImGui::PushID(rowIndex);

        if (drawRow("##item", icon, name, dd::ui::Px(16.0f), entry.Id == selectedItemId))
        {
            selectedItemId = entry.Id;
        }

        if (session != nullptr && ImGui::BeginPopupContextItem())
        {
            selectedItemId = entry.Id;

            if (ImGui::MenuItem("Delete", "Del"))
            {
                deleteRequested = true;
            }

            ImGui::EndPopup();
        }

        ImGui::PopID();
    }

    // after the loop, because a delete rebuilds the list
    if (deleteRequested)
    {
        (void)DeleteSelected(*session);
    }

    ImGui::End();
}
} // namespace vy::ui
