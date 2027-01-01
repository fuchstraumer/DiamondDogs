#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
#define OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
#include "EditorShell.hpp"
#include "OceanLoomUi.hpp"
#include "OutputLog.hpp"
#include "ToolReply.hpp"
#include <cstdint>
#include <string>
#include <string_view>

struct ImGuiFontSet;

namespace ocean_loom
{
class AudioPanel;
class OceanLoomTools;

// The editor shell over the full-window scene: wraps dd::ui::EditorShell with the Ocean workspace layout, the
// Details panel, the Audio panel, and the Output log command line wired to OceanLoomTools.
// Frame thread only.
class OceanShell
{
public:
    OceanShell(const ImGuiFontSet& fonts, OceanPanel& panel, AudioPanel& audio_panel, OceanLoomTools& tools);

    OceanShell(const OceanShell&) = delete;
    OceanShell& operator=(const OceanShell&) = delete;

    // Draws the shell between ImGuiModule's BeginFrame and the render. Returns what the Details panel changed.
    [[nodiscard]] PanelChanges Draw(const PanelContext& context);
    void Log(dd::ui::LogLevel level, std::string_view text);
    // Schedules the next Draw to rebuild the workspace layout.
    void ResetLayout() noexcept;

private:
    // Answers to the command line's tool lines, written to the log.
    class LogSink final : public agent::ReplySink
    {
    public:
        explicit LogSink(OceanShell& owner) noexcept;
        void Finish(int64_t request_id, std::string result_json) final;
        void Fail(int64_t request_id, agent::ToolResult failure) final;

    private:
        OceanShell* shell;
    };

    void drawPanels();
    void runCommand(std::string_view line);

    OceanPanel* panel;
    AudioPanel* audioPanel;
    OceanLoomTools* tools;
    dd::ui::EditorShell shell;
    LogSink sink;
    const PanelContext* pendingContext{ nullptr };
    PanelChanges pendingChanges{};
    int64_t nextRequestId{ 1 };
};
}

#endif // !OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
