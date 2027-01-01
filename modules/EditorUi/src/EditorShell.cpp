#include "EditorShell.hpp"
#include "CommandLine.hpp"
#include "OutputLog.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "utility/Delegate.hpp"
#include <cstddef>
#include <cstdint>
#include <format>
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace
{
    constexpr const char* k_OutputLogWindow = "Output log";
}

namespace dd::ui
{
EditorShell::EditorShell(const ImGuiFontSet& font_set,
                         std::span<const EditorWorkspace> workspace_list,
                         int32_t log_capacity,
                         int32_t history_capacity) :
    fonts{ &font_set },
    workspaces{ workspace_list },
    theme{ MakeEditorTheme() },
    log{ log_capacity },
    commandLine{ history_capacity }
{
}

UiTheme& EditorShell::Theme() noexcept
{
    return theme;
}

const UiTheme& EditorShell::Theme() const noexcept
{
    return theme;
}

DataColorRegistry& EditorShell::DataColors() noexcept
{
    return dataColors;
}

const OutputLog& EditorShell::LogView() const noexcept
{
    return log;
}

void EditorShell::SetCommandHandler(Delegate<void(std::string_view)> handler) noexcept
{
    commandHandler = handler;
}

void EditorShell::SetCommandHint(std::string_view hint)
{
    commandHint.assign(hint);
}

void EditorShell::Log(LogLevel level, std::string_view text)
{
    log.Write(level, timeSeconds, text);
}

void EditorShell::ResetLayout() noexcept
{
    resetLayout = true;
}

void EditorShell::Draw(Delegate<void()> draw_panels)
{
    timeSeconds = ImGui::GetTime();
    const ImGuiStyle& style = ImGui::GetStyle();
    const Frame frame
    {
        .Theme = &theme,
        .Fonts = fonts,
        .DataColors = &dataColors,
        .Proposals = nullptr,
        .DpiScale = style.FontScaleMain * style.FontScaleDpi,
        .TimeSeconds = timeSeconds,
    };
    const FrameScope frameScope{ frame };
    ApplyImGuiTheme(theme);

    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    if (!workspaces.empty())
    {
        const EditorWorkspace& workspace = workspaces[static_cast<size_t>(activeWorkspace)];
        const ImGuiID dockspaceId = ImHashStr(workspace.Name.data(), workspace.Name.size());

        // A first run, or an ini file without this dockspace, gets the workspace's saved default layout.
        if (!layoutChecked || resetLayout)
        {
            const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceId);

            if (resetLayout || node == nullptr || node->IsLeafNode())
            {
                if (workspace.BuildLayout != nullptr)
                {
                    workspace.BuildLayout(dockspaceId, viewport->WorkSize.x, viewport->WorkSize.y);
                }

                Log(LogLevel::Info, std::format("workspace {}: default layout", workspace.Name));
            }

            layoutChecked = true;
            resetLayout = false;
        }

        (void)ImGui::DockSpaceOverViewport(dockspaceId,
                                           viewport,
                                           ImGuiDockNodeFlags_PassthruCentralNode,
                                           nullptr);
    }

    if (draw_panels)
    {
        draw_panels();
    }

    if (ImGui::Begin(k_OutputLogWindow, nullptr, ImGuiWindowFlags_None))
    {
        log.Draw(CommandLine::Height());
        const std::optional<std::string> line = commandLine.Draw("##command_line", commandHint);

        if (line.has_value() && !line->empty() && commandHandler)
        {
            commandHandler(*line);
        }
    }

    ImGui::End();
}
}
