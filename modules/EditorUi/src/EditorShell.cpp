#include "EditorShell.hpp"
#include "CommandLine.hpp"
#include "OutputLog.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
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

void EditorShell::SetTheme(ThemeName name) noexcept
{
    themeName = name;
    theme = MakeEditorTheme(name);
}

Rect EditorShell::CentralRect() const noexcept
{
    return centralRect;
}

ThemeName EditorShell::ActiveTheme() const noexcept
{
    return themeName;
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

void EditorShell::UseStatusBar() noexcept
{
    statusBar = true;
}

void EditorShell::SetStatusText(std::string_view text)
{
    statusText.assign(text);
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

    ImGuiViewport* viewport = ImGui::GetMainViewport();

    // before the dockspace, which takes the work area that the bar leaves
    if (statusBar)
    {
        drawStatusBar();
    }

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

        if (const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockspaceId); central != nullptr)
        {
            centralRect = Rect
            {
                central->Pos.x,
                central->Pos.y,
                central->Pos.x + central->Size.x,
                central->Pos.y + central->Size.y,
            };
        }
    }

    if (draw_panels)
    {
        draw_panels();
    }

    const CompactScope compact{};

    if (ImGui::Begin(k_OutputLogWindow, nullptr, ImGuiWindowFlags_None))
    {
        log.Draw(statusBar ? 0.0f : CommandLine::Height());

        if (!statusBar)
        {
            drawCommandLine();
        }
    }

    ImGui::End();
}

void EditorShell::drawCommandLine()
{
    const std::optional<std::string> line = commandLine.Draw("##command_line", commandHint);

    if (line.has_value() && !line->empty() && commandHandler)
    {
        commandHandler(*line);
    }
}

void EditorShell::drawStatusBar()
{
    constexpr ImGuiWindowFlags k_Flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings;
    const float padding = Px(theme.Spacing.Space1);
    const float height = ImGui::GetFrameHeight() + (2.0f * padding);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ Px(theme.Spacing.Space3), padding });
    ImGui::PushStyleColor(ImGuiCol_WindowBg, theme.Colors.Chrome);

    if (ImGui::BeginViewportSideBar("##status_bar", ImGui::GetMainViewport(), ImGuiDir_Down, height, k_Flags))
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", statusText.c_str());
        ImGui::SameLine(0.0f, Px(theme.Spacing.Space4));
        drawCommandLine();
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}
}
