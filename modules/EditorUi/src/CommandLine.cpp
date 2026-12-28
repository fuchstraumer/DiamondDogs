#include "CommandLine.hpp"
#include "UiFrame.hpp"
#include "imgui.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace dd::ui
{
    CommandHistory::CommandHistory(int32_t history_capacity) : capacity{ std::max(history_capacity, 1) }
    {
    }

    void CommandHistory::Push(std::string_view line)
    {
        cursor = -1;

        if (line.empty() || (!lines.empty() && lines.back() == line))
        {
            return;
        }

        if (static_cast<int32_t>(std::ssize(lines)) == capacity)
        {
            lines.erase(lines.begin());
        }

        lines.emplace_back(line);
    }

    std::optional<std::string_view> CommandHistory::Older() noexcept
    {
        const int32_t count = Count();

        if (count == 0)
        {
            return std::nullopt;
        }

        cursor = cursor < 0 ? count - 1 : std::max(cursor - 1, 0);
        return std::string_view{ lines[static_cast<size_t>(cursor)] };
    }

    std::optional<std::string_view> CommandHistory::Newer() noexcept
    {
        if (cursor < 0)
        {
            return std::nullopt;
        }

        ++cursor;

        if (cursor >= Count())
        {
            cursor = -1;
            return std::string_view{};
        }

        return std::string_view{ lines[static_cast<size_t>(cursor)] };
    }

    int32_t CommandHistory::Count() const noexcept
    {
        return static_cast<int32_t>(std::ssize(lines));
    }

    std::string_view CommandHistory::At(int32_t index) const noexcept
    {
        assert(index >= 0 && index < Count());
        return lines[static_cast<size_t>(index)];
    }

    CommandLine::CommandLine(int32_t history_capacity) : history{ history_capacity }
    {
    }

    std::optional<std::string> CommandLine::Draw(const char* id, std::string_view hint)
    {
        const std::string hintText{ hint };
        ImGui::SetNextItemWidth(-1.0f);

        if (refocus)
        {
            ImGui::SetKeyboardFocusHere();
            refocus = false;
        }

        constexpr ImGuiInputTextFlags k_Flags = ImGuiInputTextFlags_EnterReturnsTrue |
                                                ImGuiInputTextFlags_CallbackHistory;
        const bool entered = ImGui::InputTextWithHint(id, hintText.c_str(), buffer.data(), buffer.size(), k_Flags,
                                                      &CommandLine::historyCallback, this);

        if (!entered)
        {
            return std::nullopt;
        }

        std::string line{ buffer.data() };
        history.Push(line);
        buffer[0] = '\0';
        // Enter takes the focus away; give it back, so that the next command can follow at once
        refocus = true;
        return line;
    }

    CommandHistory& CommandLine::History() noexcept
    {
        return history;
    }

    float CommandLine::Height() noexcept
    {
        return ImGui::GetFrameHeightWithSpacing();
    }

    int CommandLine::historyCallback(ImGuiInputTextCallbackData* data)
    {
        CommandLine& self = *static_cast<CommandLine*>(data->UserData);
        std::optional<std::string_view> line{};

        if (data->EventKey == ImGuiKey_UpArrow)
        {
            line = self.history.Older();
        }
        else if (data->EventKey == ImGuiKey_DownArrow)
        {
            line = self.history.Newer();
        }

        if (line.has_value())
        {
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, line->data(), line->data() + line->size());
        }

        return 0;
    }
}
