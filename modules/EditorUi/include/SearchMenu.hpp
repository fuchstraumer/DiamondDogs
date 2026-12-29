#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
#define DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dd::ui
{
    struct MenuEntry
    {
        std::string_view Name;
        // Entries of one group stand together. The heading shows while there is no search text.
        std::string_view Group;
        // other words that find this entry
        std::string_view Keywords;
    };

    /** @brief Returns the indices of the entries that contain every word of search, without regard to case. Entries whose
     *  name starts with the text come first, then the ones with a word of the name that does, then the rest. Each part
     *  keeps the order of entries, and so does an empty search. */
    [[nodiscard]] std::vector<int32_t> FindEntries(std::span<const MenuEntry> entries, std::string_view search);

    /** @brief A menu at the mouse with a search line, for a list that is too long to read. The arrow keys and Enter work
     *  while the author types. Open() and Draw() must be called in the same ImGui window. */
    class SearchMenu
    {
    public:
        /** @brief Opens at the next Draw(), with no search text. */
        void Open() noexcept;
        [[nodiscard]] bool IsOpen() const noexcept;

        /** @brief Returns the index of the entry that the author chose in this frame. */
        [[nodiscard]] std::optional<int32_t> Draw(const char* id, std::span<const MenuEntry> entries);

    private:
        std::array<char, 64> search{};
        // a position in the list of found entries
        int32_t marked{ 0 };
        bool openPending{ false };
        bool isOpen{ false };
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
