#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_ASK_DIALOG_HPP
#define DIAMOND_DOGS_EDITOR_UI_ASK_DIALOG_HPP
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace dd::ui
{
    struct AskDialogParams
    {
        const char* Id{ nullptr };
        std::string_view Title;
        // One paragraph each. A long list scrolls.
        std::span<const std::string_view> Lines;
        // The first one is the primary button, and Enter chooses it.
        std::span<const std::string_view> Buttons;
        // Escape chooses this button.
        int32_t CancelIndex{ 0 };
    };

    /** @brief A question in the middle of the window that blocks everything behind it. Call it in each frame while the
     *  question is open, in the same ImGui window. Returns the index of the chosen button, once. */
    [[nodiscard]] std::optional<int32_t> DrawAskDialog(const AskDialogParams& params);
}

#endif // !DIAMOND_DOGS_EDITOR_UI_ASK_DIALOG_HPP
