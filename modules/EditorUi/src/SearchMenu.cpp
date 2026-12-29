#include "SearchMenu.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <algorithm>
#include <cstddef>

namespace
{
    constexpr float k_MenuWidth = 230.0f;
    constexpr float k_MaxListHeight = 420.0f;
    constexpr float k_HeadingHeight = 24.0f;

    enum class MatchRank : uint8_t
    {
        Invalid = 0,
        NameStart,
        WordStart,
        Anywhere,
    };

    [[nodiscard]] std::string_view TrimSpaces(std::string_view text) noexcept;
    void AppendLowerCase(std::string_view text, foundation::SmallVector<char, 128>& out);
    [[nodiscard]] bool ContainsEveryWord(std::string_view text, std::string_view words) noexcept;
    [[nodiscard]] MatchRank RankOf(std::string_view name, std::string_view search) noexcept;
    void FilterEntries(std::span<const dd::ui::MenuEntry> entries,
                       std::string_view search,
                       foundation::SmallVector<int32_t, 32>& out);
    // The height of the whole list in logical pixels at DPI scale 1, capped at k_MaxListHeight.
    [[nodiscard]] float ListHeight(std::span<const dd::ui::MenuEntry> entries);
    void DrawGroupHeading(std::string_view group);
    // Returns true when clicked.
    [[nodiscard]] bool DrawEntry(const dd::ui::MenuEntry& entry, int32_t index, bool is_marked, bool& is_hovered);
}

namespace dd::ui
{
    std::vector<int32_t> FindEntries(std::span<const MenuEntry> entries, std::string_view search)
    {
        foundation::SmallVector<int32_t, 32> found;
        FilterEntries(entries, search, found);

        return std::vector<int32_t>{ found.begin(), found.end() };
    }

    void SearchMenu::Open() noexcept
    {
        openPending = true;
    }

    bool SearchMenu::IsOpen() const noexcept
    {
        return isOpen || openPending;
    }

    std::optional<int32_t> SearchMenu::Draw(const char* id, std::span<const MenuEntry> entries)
    {
        const bool opensNow = openPending;

        if (opensNow)
        {
            openPending = false;
            search.fill('\0');
            marked = 0;
            cacheDirty = true;
            ImGui::OpenPopup(id);
        }

        const UiTheme& theme = CurrentTheme();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ Px(theme.Spacing.Space2), Px(theme.Spacing.Space2) });
        isOpen = ImGui::BeginPopup(id);
        ImGui::PopStyleVar();

        if (!isOpen)
        {
            return std::nullopt;
        }

        const ResolvedFont font = ResolveFont(TextRole::Row);
        ImGui::PushFont(font.Font, font.Size);

        if (opensNow)
        {
            ImGui::SetKeyboardFocusHere();
        }

        ImGui::SetNextItemWidth(Px(k_MenuWidth));

        if (ImGui::InputTextWithHint("##search", "Search", search.data(), search.size()))
        {
            marked = 0;
            cacheDirty = true;
        }

        if (cacheDirty || entries.data() != cachedEntriesData || entries.size() != cachedEntriesSize)
        {
            FilterEntries(entries, search.data(), cachedFound);
            cachedEntriesData = entries.data();
            cachedEntriesSize = entries.size();
            cacheDirty = false;
        }

        const int32_t count = static_cast<int32_t>(cachedFound.size());
        const bool isSearching = !TrimSpaces(search.data()).empty();
        int32_t step = 0;

        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        {
            step = 1;
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
        {
            step = -1;
        }

        marked = count > 0 ? (marked + step + count) % count : 0;
        std::optional<int32_t> chosen;

        if (count > 0 && !opensNow &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        {
            chosen = cachedFound[static_cast<size_t>(marked)];
        }

        // Keep child height fixed so popup placement does not jump while filtering.
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{ 0.0f, 0.0f });
        ImGui::BeginChild("##entries", ImVec2{ Px(k_MenuWidth), Px(ListHeight(entries)) }, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoNav);
        // Ignore hover on a stationary cursor so opening the popup does not override keyboard selection.
        const bool mouseMoved = ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f;
        std::string_view group;

        for (int32_t position = 0; position < count; ++position)
        {
            const int32_t index = cachedFound[static_cast<size_t>(position)];
            const MenuEntry& entry = entries[static_cast<size_t>(index)];

            if (!isSearching && entry.Group != group)
            {
                DrawGroupHeading(entry.Group);
                group = entry.Group;
            }

            bool isHovered = false;

            if (DrawEntry(entry, index, position == marked, isHovered))
            {
                chosen = index;
            }

            if (isHovered && mouseMoved)
            {
                marked = position;
            }

            if (step != 0 && position == marked)
            {
                ImGui::SetScrollHereY();
            }
        }

        if (count == 0)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme.Colors.TextHint);
            ImGui::TextUnformatted("Nothing found");
            ImGui::PopStyleColor();
        }

        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopFont();

        if (chosen.has_value() || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ImGui::CloseCurrentPopup();
            isOpen = false;
        }

        ImGui::EndPopup();

        return chosen;
    }
}

namespace
{
    std::string_view TrimSpaces(std::string_view text) noexcept
    {
        const size_t first = text.find_first_not_of(' ');

        if (first == std::string_view::npos)
        {
            return {};
        }

        const size_t last = text.find_last_not_of(' ');

        return text.substr(first, last - first + 1);
    }

    void AppendLowerCase(std::string_view text, foundation::SmallVector<char, 128>& out)
    {
        for (const char letter : text)
        {
            const bool isUpper = letter >= 'A' && letter <= 'Z';
            out.push_back(isUpper ? static_cast<char>(letter - 'A' + 'a') : letter);
        }
    }

    bool ContainsEveryWord(std::string_view text, std::string_view words) noexcept
    {
        while (!words.empty())
        {
            const size_t end = std::min(words.find(' '), words.size());

            if (end > 0 && !text.contains(words.substr(0, end)))
            {
                return false;
            }

            words.remove_prefix(std::min(end + 1, words.size()));
        }

        return true;
    }

    MatchRank RankOf(std::string_view name, std::string_view search) noexcept
    {
        if (name.starts_with(search))
        {
            return MatchRank::NameStart;
        }

        size_t pos = name.find(search);

        while (pos != std::string_view::npos)
        {
            if (pos > 0 && name[pos - 1] == ' ')
            {
                return MatchRank::WordStart;
            }

            pos = name.find(search, pos + 1);
        }

        return MatchRank::Anywhere;
    }

    void FilterEntries(std::span<const dd::ui::MenuEntry> entries,
                       std::string_view search,
                       foundation::SmallVector<int32_t, 32>& out)
    {
        out.clear();
        foundation::SmallVector<char, 128> queryBuffer;
        AppendLowerCase(TrimSpaces(search), queryBuffer);
        const std::string_view wanted{ queryBuffer.data(), queryBuffer.size() };

        foundation::SmallVector<MatchRank, 32> ranks;
        ranks.resize(entries.size(), MatchRank::NameStart);
        foundation::SmallVector<char, 128> textBuffer;

        for (size_t index = 0; index < entries.size(); ++index)
        {
            const dd::ui::MenuEntry& entry = entries[index];
            textBuffer.clear();
            AppendLowerCase(entry.Name, textBuffer);
            const size_t nameLength = textBuffer.size();
            textBuffer.push_back(' ');
            AppendLowerCase(entry.Group, textBuffer);
            textBuffer.push_back(' ');
            AppendLowerCase(entry.Keywords, textBuffer);

            const std::string_view all{ textBuffer.data(), textBuffer.size() };
            const std::string_view name{ textBuffer.data(), nameLength };

            if (ContainsEveryWord(all, wanted))
            {
                ranks[index] = RankOf(name, wanted);
                out.push_back(static_cast<int32_t>(index));
            }
        }

        const auto rankOf = [&ranks](int32_t index)
        {
            return ranks[static_cast<size_t>(index)];
        };
        std::ranges::stable_sort(out, {}, rankOf);
    }

    float ListHeight(std::span<const dd::ui::MenuEntry> entries)
    {
        float height = static_cast<float>(entries.size()) * dd::ui::CurrentTheme().Spacing.KeyValueHeight;
        std::string_view group;

        for (const dd::ui::MenuEntry& entry : entries)
        {
            if (entry.Group != group)
            {
                height += k_HeadingHeight;
                group = entry.Group;
            }
        }

        return std::clamp(height, dd::ui::CurrentTheme().Spacing.KeyValueHeight, k_MaxListHeight);
    }

    void DrawGroupHeading(std::string_view group)
    {
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float height = dd::ui::Px(k_HeadingHeight);
        const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Unit);
        ImGui::PushFont(font.Font, font.Size);
        // on the bottom of its space, near the entries that it belongs to
        const ImVec2 text{ position.x, position.y + height - ImGui::GetTextLineHeight() - dd::ui::Px(3.0f) };
        ImGui::GetWindowDrawList()->AddText(text, dd::ui::CurrentTheme().Colors.TextHint, group.data(),
                                            group.data() + group.size());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2{ 0.0f, height });
    }

    bool DrawEntry(const dd::ui::MenuEntry& entry, int32_t index, bool is_marked, bool& is_hovered)
    {
        const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const ImVec2 size{ ImGui::GetContentRegionAvail().x, dd::ui::Px(theme.Spacing.KeyValueHeight) };
        ImGui::PushID(index);
        const bool isClicked = ImGui::InvisibleButton("##entry", size);
        is_hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImDrawList& list = *ImGui::GetWindowDrawList();

        if (is_marked)
        {
            list.AddRectFilled(position, ImVec2{ position.x + size.x, position.y + size.y }, theme.Colors.FieldActive,
                               dd::ui::Px(theme.Spacing.Radius));
        }

        const ImVec2 text{ position.x + dd::ui::Px(theme.Spacing.Space2),
                           position.y + (size.y - ImGui::GetTextLineHeight()) * 0.5f };
        list.AddText(text, is_marked ? theme.Colors.TextValue : theme.Colors.TextLabel, entry.Name.data(),
                     entry.Name.data() + entry.Name.size());

        return isClicked;
    }
}
