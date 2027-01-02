#include "OceanShell.hpp"
#include "AudioPanel.hpp"
#include "EditorShell.hpp"
#include "OceanLoomTools.hpp"
#include "OceanLoomUi.hpp"
#include "OutputLog.hpp"
#include "ToolResult.hpp"
#include "UiFrame.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <cstdint>
#include <format>
#include <imgui.h>
#include <imgui_internal.h>
#include <string>
#include <string_view>

namespace
{
    constexpr const char* k_DetailsWindow = "Details";
    constexpr const char* k_AudioWindow = "Audio";
    constexpr const char* k_OutputLogWindow = "Output log";

    void BuildOceanLayout(uint32_t dockspace_id, float width, float height);

    constexpr std::array k_Workspaces
    {
        dd::ui::EditorWorkspace{ "Ocean", &BuildOceanLayout },
    };
}

namespace ocean_loom
{
OceanShell::OceanShell(const ImGuiFontSet& font_set,
                       OceanPanel& ocean_panel,
                       AudioPanel& audio_panel,
                       OceanLoomTools& tool_host) :
    panel{ &ocean_panel },
    audioPanel{ &audio_panel },
    tools{ &tool_host },
    shell{ font_set,
           k_Workspaces,
           dd::ui::EditorShell::k_DefaultLogCapacity,
           dd::ui::EditorShell::k_DefaultHistoryCapacity },
    sink{ *this }
{
    dd::ui::DataColorRegistry& dataColors = shell.DataColors();
    dataColors.Set("Ocean.Wind", IM_COL32(142, 176, 255, 255));
    dataColors.Set("Ocean.Swell", IM_COL32(236, 186, 112, 255));
    dataColors.Set("Profiler.GraphicsQueue", IM_COL32(104, 198, 168, 255));
    dataColors.Set("Profiler.AsyncComputeQueue", IM_COL32(196, 150, 232, 255));
    dataColors.Set("Log.Warning", IM_COL32(236, 186, 112, 255));

    shell.SetCommandHandler(Delegate<void(std::string_view)>::Create<OceanShell, &OceanShell::runCommand>(this));
    shell.SetCommandHint("describe | get <path> | set <path> <value> | call <command> [name=value ...]");
}

PanelChanges OceanShell::Draw(const PanelContext& context)
{
    pendingContext = &context;
    pendingChanges = {};
    shell.Draw(Delegate<void()>::Create<OceanShell, &OceanShell::drawPanels>(this));
    pendingContext = nullptr;
    return pendingChanges;
}

void OceanShell::Log(dd::ui::LogLevel level, std::string_view text)
{
    shell.Log(level, text);
}

void OceanShell::ResetLayout() noexcept
{
    shell.ResetLayout();
}

void OceanShell::drawPanels()
{
    const bool detailsVisible = ImGui::Begin(k_DetailsWindow, nullptr, ImGuiWindowFlags_None);
    const ImGuiID detailsDock = ImGui::GetWindowDockID();

    if (detailsVisible && pendingContext != nullptr)
    {
        pendingChanges = panel->Draw(*pendingContext);
    }

    ImGui::End();

    // A layout saved before this window existed does not place it.
    ImGui::SetNextWindowDockID(detailsDock, ImGuiCond_FirstUseEver);

    if (ImGui::Begin(k_AudioWindow, nullptr, ImGuiWindowFlags_NoFocusOnAppearing))
    {
        audioPanel->Draw();
    }

    ImGui::End();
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
        // Details on the left, the scene in the middle, the Output log below the scene.
        constexpr float k_DetailsFraction = 0.30f;
        constexpr float k_LogFraction = 0.25f;

        ImGui::DockBuilderRemoveNode(dockspace_id);
        (void)ImGui::DockBuilderAddNode(dockspace_id,
                                        static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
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
