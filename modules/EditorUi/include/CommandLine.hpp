#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_COMMAND_LINE_HPP
#define DIAMOND_DOGS_EDITOR_UI_COMMAND_LINE_HPP
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ImGuiInputTextCallbackData;

namespace dd::ui
{
    /** @brief The lines that a command line ran, newest last, and a cursor for the up and down arrows */
    class CommandHistory
    {
    public:
        explicit CommandHistory(int32_t capacity);

        /** @brief Adds a line and puts the cursor after the newest line. An empty line, or a line equal to the newest,
         *  is not added */
        void Push(std::string_view line);
        /** @brief Moves the cursor one line older and returns that line. At the oldest line it stays there. Empty
         *  history returns nullopt */
        [[nodiscard]] std::optional<std::string_view> Older() noexcept;
        /** @brief Moves the cursor one line newer and returns that line. Past the newest line it returns an empty line
         *  (the line the user was typing is gone). With the cursor already after the newest line, nullopt */
        [[nodiscard]] std::optional<std::string_view> Newer() noexcept;
        [[nodiscard]] int32_t Count() const noexcept;
        [[nodiscard]] std::string_view At(int32_t index) const noexcept;

    private:
        std::vector<std::string> lines;
        int32_t capacity{ 0 };
        // -1 is after the newest line
        int32_t cursor{ -1 };
    };

    /** @brief One line of text input with history on the up and down arrows */
    class CommandLine
    {
    public:
        explicit CommandLine(int32_t history_capacity);

        /** @brief Draws the input across the current window. Returns the line when the user pressed Enter. A
         *  dd::ui::FrameScope must be open */
        [[nodiscard]] std::optional<std::string> Draw(const char* id, std::string_view hint);
        [[nodiscard]] CommandHistory& History() noexcept;
        /** @brief The height that Draw takes, for the layout above it */
        [[nodiscard]] static float Height() noexcept;

    private:
        static int historyCallback(ImGuiInputTextCallbackData* data);

        CommandHistory history;
        std::array<char, 512> buffer{};
        bool refocus{ false };
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_COMMAND_LINE_HPP
