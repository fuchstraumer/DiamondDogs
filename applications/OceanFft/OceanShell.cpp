#include "OceanShell.hpp"
#include "AudioPanel.hpp"
#include "CommandLine.hpp"
#include "ImGuiModule.hpp"
#include "OceanLoomTools.hpp"
#include "OceanLoomUi.hpp"
#include "OutputLog.hpp"
#include "ToolResult.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include <cstddef>
#include <cstdint>
#include <imgui.h>
#include <imgui_internal.h>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace
{
    constexpr const char* k_DetailsWindow = "Details";
    constexpr const char* k_AudioWindow = "Audio";
    constexpr const char* k_OutputLogWindow = "Output log";
    constexpr int32_t k_LogCapacity = 2048;
    constexpr int32_t k_HistoryCapacity = 64;

    void BuildOceanLayout(uint32_t dockspace_id, float width, float height);

    constexpr std::array k_Workspaces
    {
        ocean_loom::Workspace{ "Ocean", &BuildOceanLayout },
    };
}

namespace ocean_loom
{
    OceanShell::OceanShell(const ImGuiFontSet& font_set,
                           OceanPanel& ocean_panel,
                           AudioPanel& audio_panel,
                           OceanLoomTools& tool_host) :
        fonts{ &font_set },
        panel{ &ocean_panel },
        audioPanel{ &audio_panel },
        tools{ &tool_host },
        theme{ dd::ui::MakeEditorTheme() },
        log{ k_LogCapacity },
        commandLine{ k_HistoryCapacity },
        sink{ *this },
        workspaces{ k_Workspaces }
    {
        dataColors.Set("Ocean.Wind", IM_COL32(142, 176, 255, 255));
        dataColors.Set("Ocean.Swell", IM_COL32(236, 186, 112, 255));
        dataColors.Set("Profiler.GraphicsQueue", IM_COL32(104, 198, 168, 255));
        dataColors.Set("Profiler.AsyncComputeQueue", IM_COL32(196, 150, 232, 255));
        dataColors.Set("Log.Warning", IM_COL32(236, 186, 112, 255));
    }

    PanelChanges OceanShell::Draw(const PanelContext& context)
    {
        timeSeconds = ImGui::GetTime();
        const ImGuiStyle& style = ImGui::GetStyle();
        const dd::ui::Frame frame
        {
            .Theme = &theme,
            .Fonts = fonts,
            .DataColors = &dataColors,
            .Proposals = nullptr,
            .DpiScale = style.FontScaleMain * style.FontScaleDpi,
            .TimeSeconds = timeSeconds,
        };
        const dd::ui::FrameScope frameScope{ frame };
        dd::ui::ApplyImGuiTheme(theme);

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const Workspace& workspace = workspaces[static_cast<size_t>(activeWorkspace)];
        const ImGuiID dockspaceId = ImHashStr(workspace.Name.data(), workspace.Name.size());

        // a first run, or an ini file without this dockspace, gets the workspace's saved default layout
        if (!layoutChecked || resetLayout)
        {
            const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceId);

            if (resetLayout || node == nullptr || node->IsLeafNode())
            {
                workspace.BuildLayout(dockspaceId, viewport->WorkSize.x, viewport->WorkSize.y);
                Log(dd::ui::LogLevel::Info, std::format("workspace {}: default layout", workspace.Name));
            }

            layoutChecked = true;
            resetLayout = false;
        }

        (void)ImGui::DockSpaceOverViewport(dockspaceId, viewport, ImGuiDockNodeFlags_PassthruCentralNode, nullptr);

        PanelChanges changes{};
        const bool detailsVisible = ImGui::Begin(k_DetailsWindow, nullptr, ImGuiWindowFlags_None);
        const ImGuiID detailsDock = ImGui::GetWindowDockID();

        if (detailsVisible)
        {
            changes = panel->Draw(context);
        }

        ImGui::End();

        // a layout that was saved before this window existed does not place it
        ImGui::SetNextWindowDockID(detailsDock, ImGuiCond_FirstUseEver);

        if (ImGui::Begin(k_AudioWindow, nullptr, ImGuiWindowFlags_NoFocusOnAppearing))
        {
            audioPanel->Draw();
        }

        ImGui::End();

        if (ImGui::Begin(k_OutputLogWindow, nullptr, ImGuiWindowFlags_None))
        {
            log.Draw(dd::ui::CommandLine::Height());
            const std::optional<std::string> line = commandLine.Draw("##command_line",
                                                                     "describe | get <path> | set <path> <value> | "
                                                                     "call <command> [name=value ...]");

            if (line.has_value())
            {
                runCommand(*line);
            }
        }

        ImGui::End();
        return changes;
    }

    void OceanShell::Log(dd::ui::LogLevel level, std::string_view text)
    {
        log.Write(level, timeSeconds, text);
    }

    void OceanShell::ResetLayout() noexcept
    {
        resetLayout = true;
    }

    void OceanShell::runCommand(std::string_view line)
    {
        if (line.empty())
        {
            return;
        }

        Log(dd::ui::LogLevel::Trace, std::format("> {}", line));
        tools->RunLine(line, sink, nextRequestId);
        ++nextRequestId;
    }

    OceanShell::LogSink::LogSink(OceanShell& owner) noexcept : shell{ &owner }
    {
    }

    void OceanShell::LogSink::Finish(int64_t request_id, std::string result_json)
    {
        shell->Log(dd::ui::LogLevel::Info, std::format("#{} {}", request_id, result_json));
    }

    void OceanShell::LogSink::Fail(int64_t request_id, agent::ToolResult failure)
    {
        std::string text = std::format("#{} {}", request_id, failure.Message);

        if (!failure.Path.empty())
        {
            text += std::format(" ({})", failure.Path);
        }

        for (const std::string& suggestion : failure.Suggestions)
        {
            text += std::format(" | {}?", suggestion);
        }

        shell->Log(dd::ui::LogLevel::Error, text);
    }
}

namespace
{
    void BuildOceanLayout(uint32_t dockspace_id, float width, float height)
    {
        // Unreal's arrangement: Details on the left (her choice), the scene in the middle, the Output log below the scene
        constexpr float k_DetailsFraction = 0.30f;
        constexpr float k_LogFraction = 0.25f;

        ImGui::DockBuilderRemoveNode(dockspace_id);
        (void)ImGui::DockBuilderAddNode(dockspace_id, static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
                                                              ImGuiDockNodeFlags_PassthruCentralNode);
        ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2{ width, height });

        ImGuiID center = dockspace_id;
        const ImGuiID details = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, k_DetailsFraction, nullptr, &center);
        const ImGuiID outputLog = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, k_LogFraction, nullptr, &center);
        ImGui::DockBuilderDockWindow(k_DetailsWindow, details);
        ImGui::DockBuilderDockWindow(k_AudioWindow, details);
        ImGui::DockBuilderDockWindow(k_OutputLogWindow, outputLog);
        ImGui::DockBuilderFinish(dockspace_id);
    }
}
