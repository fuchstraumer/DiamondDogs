#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_EDITOR_SHELL_HPP
#define DIAMOND_DOGS_EDITOR_UI_EDITOR_SHELL_HPP
#include "CommandLine.hpp"
#include "OutputLog.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "utility/Delegate.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

struct ImGuiFontSet;

namespace dd::ui
{
struct EditorWorkspace
{
    std::string_view Name;
    void (*BuildLayout)(uint32_t dockspace_id, float width, float height){ nullptr };
};

/** @brief Docked editor frame shell owning theme, data colors, output log, command line, and workspace layout state.
 *  Frame thread only. */
class EditorShell
{
public:
    static constexpr int32_t k_DefaultLogCapacity{ 2048 };
    static constexpr int32_t k_DefaultHistoryCapacity{ 64 };

    EditorShell(const ImGuiFontSet& fonts,
                std::span<const EditorWorkspace> workspaces,
                int32_t log_capacity,
                int32_t history_capacity);

    EditorShell(const EditorShell&) = delete;
    EditorShell& operator=(const EditorShell&) = delete;

    [[nodiscard]] UiTheme& Theme() noexcept;
    [[nodiscard]] const UiTheme& Theme() const noexcept;
    /** @brief Replaces the theme's colors. It takes effect at the next Draw */
    void SetTheme(ThemeName name) noexcept;
    [[nodiscard]] ThemeName ActiveTheme() const noexcept;
    [[nodiscard]] DataColorRegistry& DataColors() noexcept;
    [[nodiscard]] const OutputLog& LogView() const noexcept;
    /** @brief The part of the window that no panel is docked in, in screen pixels. Empty before the first Draw */
    [[nodiscard]] Rect CentralRect() const noexcept;

    void SetCommandHandler(Delegate<void(std::string_view)> handler) noexcept;
    void SetCommandHint(std::string_view hint);
    /** @brief Moves the command line out of the Output log into a bar along the bottom of the window */
    void UseStatusBar() noexcept;
    /** @brief Shown at the left of the status bar */
    void SetStatusText(std::string_view text);
    void Log(LogLevel level, std::string_view text);
    /** @brief Schedules the active workspace layout to rebuild on the next Draw call. */
    void ResetLayout() noexcept;
    /** @brief Opens FrameScope, applies the theme, updates docking layout, invokes draw_panels, and draws the Output
     *  log and command line. */
    void Draw(Delegate<void()> draw_panels);

private:
    void drawCommandLine();
    void drawStatusBar();

    const ImGuiFontSet* fonts;
    std::span<const EditorWorkspace> workspaces;
    UiTheme theme{};
    Rect centralRect{};
    ThemeName themeName{ ThemeName::Slate };
    DataColorRegistry dataColors;
    OutputLog log;
    CommandLine commandLine;
    Delegate<void(std::string_view)> commandHandler;
    std::string commandHint;
    std::string statusText;
    bool statusBar{ false };
    int32_t activeWorkspace{ 0 };
    double timeSeconds{ 0.0 };
    bool layoutChecked{ false };
    bool resetLayout{ false };
};
}

#endif // !DIAMOND_DOGS_EDITOR_UI_EDITOR_SHELL_HPP
