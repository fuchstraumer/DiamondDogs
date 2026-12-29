#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
#define DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
#include "containers/SmallVector.hpp"
#include <array>
#include <cstddef>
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
        // Entries sharing a group stand together; group headings show while the search field is empty.
        std::string_view Group;
        // Extra keywords matched during search.
        std::string_view Keywords;
    };

    /** @brief Returns entry indices matching every whitespace-separated word in search (case-insensitive).
     *  Orders prefix matches on Name first, then word-start matches in Name, then remaining matches, preserving
     *  input order within each tier. */
    [[nodiscard]] std::vector<int32_t> FindEntries(std::span<const MenuEntry> entries, std::string_view search);

    /** @brief Searchable popup menu opened at the mouse cursor with group headings and keyboard navigation.
     *  Call Open() and Draw() in the same ImGui window. */
    class SearchMenu
    {
    public:
        /** @brief Opens at the next Draw() with an empty search query. */
        void Open() noexcept;
        [[nodiscard]] bool IsOpen() const noexcept;

        /** @brief Returns the index of the chosen entry on the frame it is selected. */
        [[nodiscard]] std::optional<int32_t> Draw(const char* id, std::span<const MenuEntry> entries);

    private:
        std::array<char, 64> search{};
        foundation::SmallVector<int32_t, 32> cachedFound;
        const MenuEntry* cachedEntriesData{ nullptr };
        size_t cachedEntriesSize{ 0 };
        bool cacheDirty{ true };
        // Index within cachedFound.
        int32_t marked{ 0 };
        bool openPending{ false };
        bool isOpen{ false };
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_SEARCH_MENU_HPP
