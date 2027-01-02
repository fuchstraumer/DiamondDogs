#include "verity/ui/AssetBrowserPanel.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "containers/SmallVector.hpp"
#include "imgui.h"
#include "utility/Delegate.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy::ui
{
namespace
{
    void CopyIntoBuffer(std::string_view text, std::array<char, 256>& buffer) noexcept;
    std::vector<std::string> ParseTagList(std::string_view text);
    const char* SeverityLabel(DiagnosticSeverity severity) noexcept;
    ImVec4 ColorFromRgba(uint32_t color) noexcept;
    dd::ui::IconKind IconOfType(std::string_view type_name) noexcept;
    void DrawDependencyList(const char* table_id,
                            std::span<const IndexedDependency> rows,
                            AssetId& out_jump_target);
} // namespace

void AssetBrowserPanel::Refresh(const AssetIndex& index)
{
    hasLoaded = true;
    availableTypes.clear();

    const std::vector<IndexedAsset> allAssets = index.ListAllAssets();

    for (const IndexedAsset& asset : allAssets)
    {
        if (!asset.Type.empty())
        {
            availableTypes.push_back(asset.Type);
        }
    }

    std::ranges::sort(availableTypes);
    const auto [firstDup, lastDup] = std::ranges::unique(availableTypes);
    availableTypes.erase(firstDup, lastDup);

    problems = index.Problems();
    rebuildVisibleAssets(index);
    rebuildDependencies(index);
}

bool AssetBrowserPanel::SyncHost(const VerityHost& host, const AssetIndex& index)
{
    const int64_t batchCount = host.IndexCompletedBatchCount();
    const SnapshotHandle snapshot = host.ReadSnapshot();
    const Revision snapRev = snapshot.IsValid() ? snapshot->CommitRevision : Revision{};

    const bool needsRefresh = !hasLoaded
        || batchCount != lastSyncedBatchCount
        || (batchCount == 0 && snapRev != lastSyncedRevision);

    if (!needsRefresh)
    {
        return false;
    }

    Refresh(index);
    lastSyncedBatchCount = batchCount;
    lastSyncedRevision = snapRev;
    return true;
}

Revision AssetBrowserPanel::LastSyncedRevision() const noexcept
{
    return lastSyncedRevision;
}

int64_t AssetBrowserPanel::LastSyncedBatchCount() const noexcept
{
    return lastSyncedBatchCount;
}

void AssetBrowserPanel::SetSearchText(std::string_view text, const AssetIndex& index)
{
    CopyIntoBuffer(text, searchBuffer);
    hasLoaded = true;
    rebuildVisibleAssets(index);
}

void AssetBrowserPanel::SetTypeFilter(std::string_view type_name, const AssetIndex& index)
{
    typeFilter.assign(type_name);
    hasLoaded = true;
    rebuildVisibleAssets(index);
}

void AssetBrowserPanel::SetTagFilter(std::string_view tags_csv, const AssetIndex& index)
{
    CopyIntoBuffer(tags_csv, tagBuffer);
    parsedTags = ParseTagList(std::string_view{ tagBuffer.data() });
    hasLoaded = true;
    rebuildVisibleAssets(index);
}

void AssetBrowserPanel::SetIncludeLinks(bool include, const AssetIndex& index)
{
    if (includeLinks == include && hasLoaded)
    {
        return;
    }

    includeLinks = include;
    hasLoaded = true;
    rebuildDependencies(index);
}

void AssetBrowserPanel::SelectAsset(const AssetId& id, const AssetIndex& index)
{
    selectedId = id;
    hasLoaded = true;
    rebuildDependencies(index);
}

AssetId AssetBrowserPanel::SelectedAssetId() const noexcept
{
    return selectedId;
}

std::span<const IndexedAsset> AssetBrowserPanel::VisibleAssets() const noexcept
{
    return visibleAssets;
}

std::span<const IndexedDependency> AssetBrowserPanel::SelectedUses() const noexcept
{
    return selectedUses;
}

std::span<const IndexedDependency> AssetBrowserPanel::SelectedNeeds() const noexcept
{
    return selectedNeeds;
}

std::span<const IndexedProblem> AssetBrowserPanel::VisibleProblems() const noexcept
{
    return problems;
}

std::span<const std::string> AssetBrowserPanel::AvailableTypes() const noexcept
{
    return availableTypes;
}

bool AssetBrowserPanel::IncludeLinks() const noexcept
{
    return includeLinks;
}

bool AssetBrowserPanel::ShowProblems() const noexcept
{
    return showProblems;
}

void AssetBrowserPanel::SetShowProblems(bool show) noexcept
{
    showProblems = show;
}

void AssetBrowserPanel::SetOnOpen(Delegate<void(const IndexedAsset&)> callback) noexcept
{
    onOpen = callback;
}

void AssetBrowserPanel::Draw(const AssetIndex& index, const dd::ui::UiTheme& theme)
{
    if (!hasLoaded)
    {
        Refresh(index);
    }

    drawFilterBar(index, theme);
    ImGui::Separator();

    // the drawer sits beside the tiles, so that a selection does not push them out of a low panel
    const bool hasSelection = selectedId.IsValid();
    const float drawerWidth = hasSelection ? dd::ui::Px(320.0f) : 0.0f;

    if (ImGui::BeginChild("vy_asset_tiles", ImVec2{ hasSelection ? -drawerWidth : 0.0f, 0.0f }))
    {
        drawAssetTable(index, theme);

        if (showProblems)
        {
            ImGui::Separator();
            drawProblemsSection(theme);
        }
    }

    ImGui::EndChild();

    if (hasSelection)
    {
        ImGui::SameLine();

        if (ImGui::BeginChild("vy_asset_drawer", ImVec2{ 0.0f, 0.0f }))
        {
            drawDependencyDrawer(index, theme);
        }

        ImGui::EndChild();
    }
}

void AssetBrowserPanel::rebuildVisibleAssets(const AssetIndex& index)
{
    foundation::SmallVector<std::string_view, 8> tagViews;
    tagViews.reserve(parsedTags.size());

    for (const std::string& tag : parsedTags)
    {
        tagViews.push_back(tag);
    }

    const std::string_view searchQuery{ searchBuffer.data() };
    std::vector<IndexedAsset> matches = index.Search(searchQuery, std::span<const std::string_view>{ tagViews });

    if (typeFilter.empty())
    {
        visibleAssets = std::move(matches);
        return;
    }

    visibleAssets.clear();
    visibleAssets.reserve(matches.size());

    for (IndexedAsset& asset : matches)
    {
        if (asset.Type == typeFilter)
        {
            visibleAssets.push_back(std::move(asset));
        }
    }
}

void AssetBrowserPanel::rebuildDependencies(const AssetIndex& index)
{
    selectedUses.clear();
    selectedNeeds.clear();
    selectedAsset.reset();
    selectedTagsLine.clear();

    if (!selectedId.IsValid())
    {
        return;
    }

    selectedAsset = index.FindById(selectedId);
    selectedUses = index.WhatUses(selectedId, includeLinks);
    selectedNeeds = index.WhatNeeds(selectedId, includeLinks);

    const std::vector<std::string> tags = index.TagsOf(selectedId);

    if (!tags.empty())
    {
        selectedTagsLine = "Tags: ";

        for (size_t tagIndex = 0; tagIndex < tags.size(); ++tagIndex)
        {
            if (tagIndex > 0)
            {
                selectedTagsLine.append(", ");
            }

            selectedTagsLine.append(tags[tagIndex]);
        }
    }
}

void AssetBrowserPanel::drawFilterBar(const AssetIndex& index, const dd::ui::UiTheme& theme)
{
    ImGui::SetNextItemWidth(180.0f);

    if (ImGui::InputTextWithHint("##vy_search", "Search name or path...", searchBuffer.data(),
                                 searchBuffer.size()))
    {
        rebuildVisibleAssets(index);
    }

    ImGui::SameLine(0.0f, theme.Spacing.Space2);
    ImGui::SetNextItemWidth(150.0f);
    const char* activeTypeLabel = typeFilter.empty() ? "All types" : typeFilter.c_str();

    if (ImGui::BeginCombo("##vy_type_filter", activeTypeLabel))
    {
        const bool allSelected = typeFilter.empty();

        if (ImGui::Selectable("All types", allSelected))
        {
            typeFilter.clear();
            rebuildVisibleAssets(index);
        }

        for (const std::string& typeName : availableTypes)
        {
            const bool isSelected = typeFilter == typeName;

            if (ImGui::Selectable(typeName.c_str(), isSelected))
            {
                typeFilter = typeName;
                rebuildVisibleAssets(index);
            }
        }

        ImGui::EndCombo();
    }

    ImGui::SameLine(0.0f, theme.Spacing.Space2);
    ImGui::SetNextItemWidth(140.0f);

    if (ImGui::InputTextWithHint("##vy_tags", "Tags (a, b)...", tagBuffer.data(), tagBuffer.size()))
    {
        parsedTags = ParseTagList(std::string_view{ tagBuffer.data() });
        rebuildVisibleAssets(index);
    }

    ImGui::SameLine(0.0f, theme.Spacing.Space2);

    if (ImGui::Button("Refresh##vy_refresh"))
    {
        Refresh(index);
    }

    ImGui::SameLine(0.0f, theme.Spacing.Space2);
    std::array<char, 64> problemLabel{};
    std::snprintf(
        problemLabel.data(),
        problemLabel.size(),
        "%zu %s##vy_problems_toggle",
        problems.size(),
        problems.size() == 1u ? "problem" : "problems");

    if (!problems.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorFromRgba(theme.Colors.Warning));
    }

    if (ImGui::Button(problemLabel.data()))
    {
        showProblems = !showProblems;
    }

    if (!problems.empty())
    {
        ImGui::PopStyleColor();
    }
}

void AssetBrowserPanel::drawAssetTable(const AssetIndex& index, const dd::ui::UiTheme& theme)
{
    const dd::ui::TileParams tile{ .Width = 92.0f, .Height = 78.0f };
    const float step = dd::ui::Px(tile.Width) + ImGui::GetStyle().ItemSpacing.x;
    const int32_t columns = std::max(1, static_cast<int32_t>(ImGui::GetContentRegionAvail().x / step));
    std::optional<AssetId> pendingSelect;
    int32_t openIndex = -1;

    for (int32_t tileIndex = 0; tileIndex < static_cast<int32_t>(visibleAssets.size()); ++tileIndex)
    {
        const IndexedAsset& asset = visibleAssets[static_cast<size_t>(tileIndex)];

        if (tileIndex % columns != 0)
        {
            ImGui::SameLine();
        }

        ImGui::PushID(tileIndex);

        if (dd::ui::DrawTile(dd::ui::TileParams
            {
                .Id = "##asset",
                .Label = asset.Name,
                .Icon = IconOfType(asset.Type),
                .Width = tile.Width,
                .Height = tile.Height,
                .Selected = asset.Id == selectedId,
            }))
        {
            pendingSelect = asset.Id;
        }

        if (ImGui::IsItemHovered())
        {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                openIndex = tileIndex;
            }

            ImGui::SetTooltip("%s\n%s\n%s%s", asset.Name.c_str(), asset.Path.c_str(), asset.Type.c_str(),
                              asset.ReadOnly ? "\nread-only" : "");
        }

        if (asset.ReadOnly)
        {
            const ImVec2 corner = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2{ corner.x + dd::ui::Px(8.0f), corner.y + dd::ui::Px(8.0f) }, dd::ui::Px(3.0f),
                theme.Colors.Warning);
        }

        ImGui::PopID();
    }

    if (pendingSelect.has_value())
    {
        SelectAsset(*pendingSelect, index);
    }

    if (openIndex >= 0 && onOpen)
    {
        onOpen(visibleAssets[static_cast<size_t>(openIndex)]);
    }
}

void AssetBrowserPanel::drawDependencyDrawer(const AssetIndex& index, const dd::ui::UiTheme& theme)
{
    if (selectedAsset.has_value())
    {
        ImGui::TextUnformatted(selectedAsset->Name.c_str());
        ImGui::SameLine(0.0f, theme.Spacing.Space2);
        ImGui::TextColored(ColorFromRgba(theme.Colors.TextHint), "(%s)", selectedAsset->Path.c_str());
        ImGui::SameLine(0.0f, theme.Spacing.Space2);

        if (ImGui::Button("Open##vy_open_selected") && onOpen)
        {
            onOpen(*selectedAsset);
        }
    }

    if (!selectedTagsLine.empty())
    {
        ImGui::TextColored(ColorFromRgba(theme.Colors.TextHint), "%s", selectedTagsLine.c_str());
    }

    bool toggleLinks = includeLinks;

    if (ImGui::Checkbox("Include links##vy_include_links", &toggleLinks))
    {
        SetIncludeLinks(toggleLinks, index);
    }

    AssetId jumpTarget{};

    ImGui::TextUnformatted("What uses this");
    DrawDependencyList("vy_uses_table", selectedUses, jumpTarget);

    ImGui::TextUnformatted("What this needs");
    DrawDependencyList("vy_needs_table", selectedNeeds, jumpTarget);

    if (jumpTarget.IsValid())
    {
        SelectAsset(jumpTarget, index);
    }
}

void AssetBrowserPanel::drawProblemsSection(const dd::ui::UiTheme& theme)
{
    if (problems.empty())
    {
        ImGui::TextColored(ColorFromRgba(theme.Colors.TextHint), "No problems.");
        return;
    }

    constexpr ImGuiTableFlags k_Flags =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
        ImGuiTableFlags_ScrollY;

    if (!ImGui::BeginTable("vy_problems_table", 4, k_Flags, ImVec2{ 0.0f, 140.0f }))
    {
        return;
    }

    ImGui::TableSetupColumn("Severity", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn("Code", ImGuiTableColumnFlags_WidthFixed, 140.0f);
    ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch, 0.35f);
    ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch, 0.65f);
    ImGui::TableHeadersRow();

    for (const IndexedProblem& problem : problems)
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        const ImVec4 sevColor = problem.Severity == DiagnosticSeverity::Error
                                    ? ColorFromRgba(theme.Colors.Warning)
                                    : ColorFromRgba(theme.Colors.TextHint);
        ImGui::TextColored(sevColor, "%s", SeverityLabel(problem.Severity));

        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(problem.Code.c_str());

        ImGui::TableSetColumnIndex(2);
        const std::string& path = problem.FieldPath.empty() ? problem.DiskPath : problem.FieldPath;
        ImGui::TextUnformatted(path.c_str());

        ImGui::TableSetColumnIndex(3);
        ImGui::TextUnformatted(problem.Message.c_str());
    }

    ImGui::EndTable();
}

namespace
{
    void CopyIntoBuffer(std::string_view text, std::array<char, 256>& buffer) noexcept
    {
        const size_t copyLen = std::min(text.size(), buffer.size() - 1);
        std::memcpy(buffer.data(), text.data(), copyLen);
        buffer[copyLen] = '\0';
    }

    std::vector<std::string> ParseTagList(std::string_view text)
    {
        std::vector<std::string> tags;
        size_t pos = 0;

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

    const char* SeverityLabel(DiagnosticSeverity severity) noexcept
    {
        switch (severity)
        {
        case DiagnosticSeverity::Error:
            return "Error";
        case DiagnosticSeverity::Warning:
            return "Warning";
        case DiagnosticSeverity::Invalid:
            return "Info";
        }

        return "Info";
    }

    dd::ui::IconKind IconOfType(std::string_view type_name) noexcept
    {
        if (type_name == "world.Level")
        {
            return dd::ui::IconKind::Level;
        }

        if (type_name == "world.Frame")
        {
            return dd::ui::IconKind::Frame;
        }

        if (type_name == "world.PlacedItem")
        {
            return dd::ui::IconKind::Box;
        }

        return dd::ui::IconKind::Folder;
    }

    ImVec4 ColorFromRgba(uint32_t color) noexcept
    {
        return ImGui::ColorConvertU32ToFloat4(color);
    }

    void DrawDependencyList(const char* table_id,
                            std::span<const IndexedDependency> rows,
                            AssetId& out_jump_target)
    {
        if (rows.empty())
        {
            ImGui::TextUnformatted("  (none)");
            return;
        }

        constexpr ImGuiTableFlags k_Flags =
            ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;

        if (!ImGui::BeginTable(table_id, 3, k_Flags))
        {
            return;
        }

        ImGui::TableSetupColumn("Depth", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch, 0.65f);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableHeadersRow();

        for (int32_t rowIndex = 0; rowIndex < static_cast<int32_t>(rows.size()); ++rowIndex)
        {
            const IndexedDependency& dep = rows[static_cast<size_t>(rowIndex)];
            ImGui::PushID(rowIndex);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%d", dep.Depth);

            ImGui::TableSetColumnIndex(1);

            if (!dep.Path.empty())
            {
                if (ImGui::Selectable(dep.Path.c_str(), false, ImGuiSelectableFlags_SpanAllColumns) &&
                    dep.Id.IsValid())
                {
                    out_jump_target = dep.Id;
                }
            }
            else
            {
                const std::string fallbackId = dep.Id.ToUuidString();

                if (ImGui::Selectable(fallbackId.c_str(), false, ImGuiSelectableFlags_SpanAllColumns) &&
                    dep.Id.IsValid())
                {
                    out_jump_target = dep.Id;
                }
            }

            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(dep.Type.c_str());
            ImGui::PopID();
        }

        ImGui::EndTable();
    }
    
} // namespace
} // namespace vy::ui
