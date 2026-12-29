#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
#define OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
#include "CommandLine.hpp"
#include "OceanLoomUi.hpp"
#include "OutputLog.hpp"
#include "ToolReply.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

struct ImGuiFontSet;

namespace ocean_loom
{
    class AudioPanel;
    class OceanLoomTools;

    // A saved arrangement of panels. One today ("Ocean"); the workspace list is a later step
    struct Workspace
    {
        std::string_view Name;
        // docks the panels into a dockspace that has no layout yet
        void (*BuildLayout)(uint32_t dockspace_id, float width, float height){ nullptr };
    };

    // The editor shell over the full-window scene: a pass-through dockspace, the Details panel (the ocean panel), the
    // Audio panel, the Output log, and a command line under the log that runs tool lines. Owns the frame's theme and data colors.
    // Frame thread only.
    class OceanShell
    {
    public:
        OceanShell(const ImGuiFontSet& fonts, OceanPanel& panel, AudioPanel& audio_panel, OceanLoomTools& tools);

        OceanShell(const OceanShell&) = delete;
        OceanShell& operator=(const OceanShell&) = delete;

        // Draws the shell between ImGuiModule's BeginFrame and the render. Returns what the Details panel changed
        [[nodiscard]] PanelChanges Draw(const PanelContext& context);
        void Log(dd::ui::LogLevel level, std::string_view text);
        // the next Draw builds the workspace's layout again
        void ResetLayout() noexcept;

    private:
        // the answers to the command line's tool lines, written to the log
        class LogSink final : public agent::ReplySink
        {
        public:
            explicit LogSink(OceanShell& owner) noexcept;
            void Finish(int64_t request_id, std::string result_json) final;
            void Fail(int64_t request_id, agent::ToolResult failure) final;

        private:
            OceanShell* shell;
        };

        void runCommand(std::string_view line);

        const ImGuiFontSet* fonts;
        OceanPanel* panel;
        AudioPanel* audioPanel;
        OceanLoomTools* tools;
        dd::ui::UiTheme theme{};
        dd::ui::DataColorRegistry dataColors;
        dd::ui::OutputLog log;
        dd::ui::CommandLine commandLine;
        LogSink sink;
        std::span<const Workspace> workspaces;
        int32_t activeWorkspace{ 0 };
        int64_t nextRequestId{ 1 };
        double timeSeconds{ 0.0 };
        bool layoutChecked{ false };
        bool resetLayout{ false };
    };
}

#endif // !OCEAN_FFT_LOOM_OCEAN_SHELL_HPP
