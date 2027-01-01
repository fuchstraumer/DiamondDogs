#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_ASSET_BROWSER_PANEL_HPP
#define DIAMOND_DOGS_VERITY_UI_ASSET_BROWSER_PANEL_HPP
#include "UiTheme.hpp"
#include "utility/Delegate.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/VerityIds.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
class VerityHost;
}

namespace vy::ui
{
/** @brief Cached ImGui asset browser panel over AssetIndex. Re-queries SQLite only on Refresh,
 *  filter changes, or selection changes. */
class AssetBrowserPanel
{
public:
    /** @brief Reloads type list, visible assets, problems, and dependency lists from index. */
    void Refresh(const AssetIndex& index);

    /** @brief Refreshes from index only when host's completed index batch count or snapshot revision
     *  has advanced since the last sync. Returns true when Refresh ran. */
    bool SyncHost(const VerityHost& host, const AssetIndex& index);

    /** @brief Returns the snapshot revision observed on the most recent SyncHost refresh. */
    [[nodiscard]] Revision LastSyncedRevision() const noexcept;

    /** @brief Returns the IndexWriter batch count observed on the most recent SyncHost refresh. */
    [[nodiscard]] int64_t LastSyncedBatchCount() const noexcept;

    /** @brief Sets the search query text and refreshes visible assets. */
    void SetSearchText(std::string_view text, const AssetIndex& index);

    /** @brief Filters visible assets by exact type name; empty string shows all types. */
    void SetTypeFilter(std::string_view type_name, const AssetIndex& index);

    /** @brief Sets comma- or whitespace-separated required tags and refreshes visible assets. */
    void SetTagFilter(std::string_view tags_csv, const AssetIndex& index);

    /** @brief Toggles whether dependency lists include Link<T> navigation edges. */
    void SetIncludeLinks(bool include, const AssetIndex& index);

    /** @brief Selects an asset by ID and loads its tags, users, and dependencies. */
    void SelectAsset(const AssetId& id, const AssetIndex& index);

    /** @brief Returns the currently selected asset ID, or an invalid ID when nothing is selected. */
    [[nodiscard]] AssetId SelectedAssetId() const noexcept;

    /** @brief Returns the cached list of assets matching the active filters. */
    [[nodiscard]] std::span<const IndexedAsset> VisibleAssets() const noexcept;

    /** @brief Returns the cached list of assets that use the selected asset. */
    [[nodiscard]] std::span<const IndexedDependency> SelectedUses() const noexcept;

    /** @brief Returns the cached list of assets required by the selected asset. */
    [[nodiscard]] std::span<const IndexedDependency> SelectedNeeds() const noexcept;

    /** @brief Returns the cached list of index problems. */
    [[nodiscard]] std::span<const IndexedProblem> VisibleProblems() const noexcept;

    /** @brief Returns the sorted list of distinct asset types found on the last refresh. */
    [[nodiscard]] std::span<const std::string> AvailableTypes() const noexcept;

    /** @brief Returns true when Link<T> edges are included in dependency lists. */
    [[nodiscard]] bool IncludeLinks() const noexcept;

    /** @brief Returns true when the problems section is expanded. */
    [[nodiscard]] bool ShowProblems() const noexcept;

    /** @brief Expands or collapses the problems section. */
    void SetShowProblems(bool show) noexcept;

    /** @brief Sets the callback invoked when the user opens an asset. */
    void SetOnOpen(Delegate<void(const IndexedAsset&)> callback) noexcept;

    /** @brief Draws the asset browser panel using the active ImGui context and theme colors. */
    void Draw(const AssetIndex& index, const dd::ui::UiTheme& theme);

private:
    void rebuildVisibleAssets(const AssetIndex& index);
    void rebuildDependencies(const AssetIndex& index);
    void drawFilterBar(const AssetIndex& index, const dd::ui::UiTheme& theme);
    void drawAssetTable(const AssetIndex& index, const dd::ui::UiTheme& theme);
    void drawDependencyDrawer(const AssetIndex& index, const dd::ui::UiTheme& theme);
    void drawProblemsSection(const dd::ui::UiTheme& theme);

    std::array<char, 256> searchBuffer{};
    std::array<char, 256> tagBuffer{};
    std::string typeFilter;
    std::vector<std::string> parsedTags;
    std::vector<std::string> availableTypes;
    std::vector<IndexedAsset> visibleAssets;
    std::vector<IndexedDependency> selectedUses;
    std::vector<IndexedDependency> selectedNeeds;
    std::optional<IndexedAsset> selectedAsset;
    std::string selectedTagsLine;
    std::vector<IndexedProblem> problems;
    AssetId selectedId{};
    bool includeLinks{ false };
    bool showProblems{ false };
    bool hasLoaded{ false };
    Revision lastSyncedRevision{};
    int64_t lastSyncedBatchCount{ -1 };
    Delegate<void(const IndexedAsset&)> onOpen;
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_ASSET_BROWSER_PANEL_HPP
