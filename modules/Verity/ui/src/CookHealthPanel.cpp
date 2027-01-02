#include "verity/ui/CookHealthPanel.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "KindRegistry.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy::ui
{
namespace
{
    ImVec4 ColorFromRgba(uint32_t color) noexcept;
    std::string ResolveKindName(const cc::KindRegistry& registry, cc::KindId kind_id);
} // namespace

void CookHealthPanel::Sync(const cc::Executor& executor, const cc::KindRegistry& registry)
{
    const std::vector<cc::KindId> broken = executor.BrokenKinds();

    if (broken.empty())
    {
        if (!entries.empty())
        {
            entries.clear();
        }

        return;
    }

    if (entries.size() == broken.size())
    {
        bool unchanged = true;

        for (size_t index = 0; index < broken.size(); ++index)
        {
            if (entries[index].Id != broken[index])
            {
                unchanged = false;
                break;
            }
        }

        if (unchanged)
        {
            return;
        }
    }

    entries.clear();
    entries.reserve(broken.size());

    for (const cc::KindId kindId : broken)
    {
        entries.push_back(BrokenKindEntry{
            .Id = kindId,
            .KindName = ResolveKindName(registry, kindId),
        });
    }
}

void CookHealthPanel::Draw(cc::Executor& executor, const cc::KindRegistry& registry)
{
    Sync(executor, registry);

    if (entries.empty())
    {
        return;
    }

    const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
    const ImVec4 warningColor = ColorFromRgba(theme.Colors.Warning);

    ImGui::PushID("vy_cook_health_banner");
    ImGui::TextColored(
        warningColor,
        "Cook health: %d broken %s",
        BrokenCount(),
        entries.size() == 1u ? "kind" : "kinds");

    ImGui::SameLine(0.0f, theme.Spacing.Space2);

    bool resetAllRequested = false;

    if (ImGui::Button("Reset All##vy_cook_reset_all"))
    {
        resetAllRequested = true;
    }

    cc::KindId resetSingleId{};

    for (const BrokenKindEntry& entry : entries)
    {
        ImGui::PushID(static_cast<int>(entry.Id.Value));
        ImGui::TextUnformatted(entry.KindName.c_str());
        ImGui::SameLine(0.0f, theme.Spacing.Space2);

        if (ImGui::Button("Reset##vy_cook_reset_kind"))
        {
            resetSingleId = entry.Id;
        }

        ImGui::PopID();
    }

    ImGui::PopID();

    if (resetAllRequested)
    {
        ResetAll(executor);
    }
    else if (resetSingleId.Value != 0)
    {
        ResetKind(executor, resetSingleId);
    }
}

bool CookHealthPanel::ResetKind(cc::Executor& executor, cc::KindId kind_id)
{
    const std::vector<cc::KindId> broken = executor.BrokenKinds();

    if (std::ranges::find(broken, kind_id) == broken.end())
    {
        return false;
    }

    executor.ResetBrokenKind(kind_id);

    const auto it = std::ranges::find(entries, kind_id, &BrokenKindEntry::Id);

    if (it != entries.end())
    {
        entries.erase(it);
    }

    return true;
}

int32_t CookHealthPanel::ResetAll(cc::Executor& executor)
{
    const std::vector<cc::KindId> broken = executor.BrokenKinds();

    for (const cc::KindId kindId : broken)
    {
        executor.ResetBrokenKind(kindId);
    }

    entries.clear();
    return static_cast<int32_t>(broken.size());
}

bool CookHealthPanel::HasBrokenKinds() const noexcept
{
    return !entries.empty();
}

int32_t CookHealthPanel::BrokenCount() const noexcept
{
    return static_cast<int32_t>(entries.size());
}

std::span<const BrokenKindEntry> CookHealthPanel::BrokenEntries() const noexcept
{
    return entries;
}

namespace
{
    ImVec4 ColorFromRgba(uint32_t color) noexcept
    {
        return ImGui::ColorConvertU32ToFloat4(color);
    }

    std::string ResolveKindName(const cc::KindRegistry& registry, cc::KindId kind_id)
    {
        if (kind_id.Value > 0 && static_cast<size_t>(kind_id.Value) <= registry.Count())
        {
            const std::string_view name = registry.Ops(kind_id).Name;

            if (!name.empty())
            {
                return std::string{ name };
            }
        }

        return "unknown";
    }
} // namespace
} // namespace vy::ui
