#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_LEVEL_OUTLINER_PANEL_HPP
#define DIAMOND_DOGS_VERITY_UI_LEVEL_OUTLINER_PANEL_HPP
#include "UiControls.hpp"
#include "utility/Delegate.hpp"
#include "verity/VerityIds.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace vy
{
struct Snapshot;
class VerityHost;
}

namespace world
{
enum class PrimitiveShape : uint8_t;
}

namespace vy::ui
{
/** @brief Returns the sibling sort key for a 1-based item index. */
[[nodiscard]] std::string MakeSortKey(int32_t index);

/** @brief One row displayed in LevelOutlinerPanel for a world.PlacedItem owned by the active level. */
struct OutlinerItemEntry
{
    AssetId Id{};
    std::string Name;
    std::string SortKey;
};

/** @brief ImGui outliner listing world.PlacedItems belonging to an active world.Level,
 *  sorted deterministically by (SortKey, Name, AssetId). */
class LevelOutlinerPanel
{
public:
    /** @brief Rebuilds the cached item list for level_id from snapshot. */
    void Refresh(const Snapshot& snapshot, const AssetId& level_id);

    /** @brief Rebuilds the cached item list for level_id from host's pinned snapshot. */
    void RefreshFromHost(const VerityHost& host, const AssetId& level_id);

    /** @brief Returns the cached outliner rows in deterministic sort order. */
    [[nodiscard]] std::span<const OutlinerItemEntry> Items() const noexcept;

    /** @brief Returns the currently selected item AssetId, or an invalid AssetId if none. */
    [[nodiscard]] AssetId SelectedItemId() const noexcept;

    /** @brief Updates the selected item AssetId. */
    void SelectItem(const AssetId& item_id) noexcept;

    /** @brief Spawns a default placeholder primitive of the requested shape into the active level and selects it. */
    [[nodiscard]] SpawnItemResult SpawnPrimitive(WorldEditSession& session,
                                                 world::PrimitiveShape shape,
                                                 const math::Double3& position);

    /** @brief Spawns a default placeholder cube into the active level using session and selects it. */
    [[nodiscard]] SpawnItemResult SpawnDefaultCube(WorldEditSession& session);

    /** @brief Deletes the currently selected item using session and clears selection on success. */
    [[nodiscard]] CommitResult DeleteSelected(WorldEditSession& session);

    /** @brief Sets what gives the icon of a row. With none, each row has the box icon. */
    void SetIconProvider(Delegate<dd::ui::IconKind(const AssetId&)> provider) noexcept;

    /** @brief Draws the level outliner panel using the active ImGui context. */
    void Draw(const VerityHost& host, const AssetId& level_id, WorldEditSession* session);

private:
    void syncSelectionAgainstItems() noexcept;

    AssetId activeLevelId{};
    AssetId selectedItemId{};
    Revision lastSyncedRevision{};
    bool hasSynced{ false };
    std::vector<OutlinerItemEntry> items;
    Delegate<dd::ui::IconKind(const AssetId&)> iconProvider;
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_LEVEL_OUTLINER_PANEL_HPP
