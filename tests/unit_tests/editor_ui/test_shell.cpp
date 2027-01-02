#include "CommandLine.hpp"
#include "EditorShell.hpp"
#include "ImGuiModule.hpp"
#include "OutputLog.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "utility/Delegate.hpp"
#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace
{
    int32_t g_LayoutBuildCount{ 0 };
    uint32_t g_LastDockspaceId{ 0 };

    void BuildTestLayout(uint32_t dockspace_id, float width, float height)
    {
        ++g_LayoutBuildCount;
        g_LastDockspaceId = dockspace_id;
        ImGui::DockBuilderRemoveNode(dockspace_id);
        (void)ImGui::DockBuilderAddNode(dockspace_id,
                                        static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
                                            ImGuiDockNodeFlags_PassthruCentralNode);
        ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2{ width, height });
        ImGui::DockBuilderDockWindow("Output log", dockspace_id);
        ImGui::DockBuilderFinish(dockspace_id);
    }

    constexpr std::array k_TestWorkspaces
    {
        dd::ui::EditorWorkspace{ "TestWorkspace", &BuildTestLayout },
    };

    class EditorShellTest : public ::testing::Test
    {
    protected:
        EditorShellTest() :
            context{ ImGui::CreateContext() }
        {
            g_LayoutBuildCount = 0;
            g_LastDockspaceId = 0;
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1280.0f, 720.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        }

        ~EditorShellTest() override
        {
            ImGui::DestroyContext(context);
        }

        void DrawFrame(dd::ui::EditorShell& shell, Delegate<void()> draw_panels)
        {
            ImGui::NewFrame();
            shell.Draw(draw_panels);
            ImGui::Render();
        }

        ImGuiContext* context{ nullptr };
        ImGuiFontSet fonts{};
    };

    struct PanelCounter
    {
        int32_t Calls{ 0 };

        void Draw()
        {
            ++Calls;
        }
    };

    struct CommandRecorder
    {
        int32_t Calls{ 0 };
        std::string LastCommand;

        void Handle(std::string_view line)
        {
            ++Calls;
            LastCommand.assign(line);
        }
    };
}

TEST(OutputLogTests, RingKeepsTheNewestAndCountsTheDropped)
{
    dd::ui::OutputLog log{ 3 };
    EXPECT_EQ(log.Capacity(), 3);
    EXPECT_EQ(log.Count(), 0);

    for (int32_t index = 0; index < 5; ++index)
    {
        log.Write(dd::ui::LogLevel::Info, static_cast<double>(index), std::format("line {}", index));
    }

    ASSERT_EQ(log.Count(), 3);
    EXPECT_EQ(log.Dropped(), 2);
    EXPECT_EQ(log.At(0).Text, "line 2");
    EXPECT_EQ(log.At(1).Text, "line 3");
    EXPECT_EQ(log.At(2).Text, "line 4");
    EXPECT_DOUBLE_EQ(log.At(2).TimeSeconds, 4.0);

    log.Clear();
    EXPECT_EQ(log.Count(), 0);
    EXPECT_EQ(log.Dropped(), 0);
    log.Write(dd::ui::LogLevel::Error, 9.0, "after clear");
    ASSERT_EQ(log.Count(), 1);
    EXPECT_EQ(log.At(0).Text, "after clear");
}

TEST(OutputLogTests, CopyTextKeepsTheLevelsAtOrAboveTheFilter)
{
    dd::ui::OutputLog log{ 8 };
    log.Write(dd::ui::LogLevel::Trace, 0.5, "trace line");
    log.Write(dd::ui::LogLevel::Info, 1.0, "info line");
    log.Write(dd::ui::LogLevel::Warning, 1.5, "warning line");
    log.Write(dd::ui::LogLevel::Error, 2.0, "error line");

    const std::string all = log.CopyText(dd::ui::LogLevel::Trace);
    EXPECT_NE(all.find("trace line"), std::string::npos);
    EXPECT_NE(all.find("error line"), std::string::npos);

    const std::string warnings = log.CopyText(dd::ui::LogLevel::Warning);
    EXPECT_EQ(warnings.find("trace line"), std::string::npos);
    EXPECT_EQ(warnings.find("info line"), std::string::npos);
    EXPECT_NE(warnings.find("warning line"), std::string::npos);
    EXPECT_NE(warnings.find("error line"), std::string::npos);
    // oldest first, one line each
    EXPECT_LT(warnings.find("warning line"), warnings.find("error line"));
    EXPECT_EQ(std::ranges::count(warnings, '\n'), 2);
}

TEST(CommandHistoryTests, UpAndDownWalkTheLines)
{
    dd::ui::CommandHistory history{ 3 };
    EXPECT_FALSE(history.Older().has_value());
    EXPECT_FALSE(history.Newer().has_value());

    history.Push("call frame.info");
    history.Push("get Settings.Sea");
    history.Push("get Settings.Sea");
    history.Push("");
    EXPECT_EQ(history.Count(), 2);

    EXPECT_EQ(history.Older(), "get Settings.Sea");
    EXPECT_EQ(history.Older(), "call frame.info");
    // the oldest line stays
    EXPECT_EQ(history.Older(), "call frame.info");
    EXPECT_EQ(history.Newer(), "get Settings.Sea");
    // past the newest line: an empty line, then nothing
    EXPECT_EQ(history.Newer(), "");
    EXPECT_FALSE(history.Newer().has_value());

    history.Push("describe");
    history.Push("call app.quit");
    EXPECT_EQ(history.Count(), 3);
    EXPECT_EQ(history.At(0), "get Settings.Sea");
    EXPECT_EQ(history.Older(), "call app.quit");
}

TEST_F(EditorShellTest, LogWritesToLogViewAndDataColorsAreMutable)
{
    dd::ui::EditorShell shell{ fonts,
                               k_TestWorkspaces,
                               dd::ui::EditorShell::k_DefaultLogCapacity,
                               dd::ui::EditorShell::k_DefaultHistoryCapacity };
    shell.DataColors().Set("Test.Accent", IM_COL32(10, 20, 30, 255));
    EXPECT_EQ(shell.DataColors().Get("Test.Accent"), IM_COL32(10, 20, 30, 255));
    EXPECT_EQ(shell.Theme().Colors.Surface, dd::ui::MakeEditorTheme().Colors.Surface);

    shell.Log(dd::ui::LogLevel::Warning, "hello shell");
    ASSERT_EQ(shell.LogView().Count(), 1);
    EXPECT_EQ(shell.LogView().At(0).Level, dd::ui::LogLevel::Warning);
    EXPECT_EQ(shell.LogView().At(0).Text, "hello shell");
}

TEST_F(EditorShellTest, ResetLayoutRebuildsWorkspaceAndInvokesPanels)
{
    dd::ui::EditorShell shell{ fonts,
                               k_TestWorkspaces,
                               dd::ui::EditorShell::k_DefaultLogCapacity,
                               dd::ui::EditorShell::k_DefaultHistoryCapacity };
    PanelCounter panels{};
    const Delegate<void()> drawPanels = Delegate<void()>::Create<PanelCounter, &PanelCounter::Draw>(&panels);

    DrawFrame(shell, drawPanels);
    EXPECT_EQ(g_LayoutBuildCount, 1);
    EXPECT_EQ(panels.Calls, 1);
    EXPECT_NE(g_LastDockspaceId, 0u);

    DrawFrame(shell, drawPanels);
    EXPECT_EQ(g_LayoutBuildCount, 1);
    EXPECT_EQ(panels.Calls, 2);

    shell.ResetLayout();
    DrawFrame(shell, drawPanels);
    EXPECT_EQ(g_LayoutBuildCount, 2);
    EXPECT_EQ(panels.Calls, 3);
}

TEST_F(EditorShellTest, CommandLineDispatchesSubmittedLineToHandler)
{
    dd::ui::EditorShell shell{ fonts,
                               k_TestWorkspaces,
                               dd::ui::EditorShell::k_DefaultLogCapacity,
                               dd::ui::EditorShell::k_DefaultHistoryCapacity };
    CommandRecorder recorder{};
    shell.SetCommandHandler(Delegate<void(std::string_view)>::Create<CommandRecorder, &CommandRecorder::Handle>(&recorder));
    shell.SetCommandHint("type a command");

    // First two frames create and settle the Output log window and its ##command_line widget.
    DrawFrame(shell, Delegate<void()>{});
    DrawFrame(shell, Delegate<void()>{});

    const ImGuiWindow* outputWindow = ImGui::FindWindowByName("Output log");
    ASSERT_NE(outputWindow, nullptr);
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 inputPos
    {
        outputWindow->Pos.x + (outputWindow->Size.x * 0.5f),
        outputWindow->Pos.y + outputWindow->Size.y - style.WindowPadding.y - (ImGui::GetFrameHeight() * 0.5f),
    };

    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(inputPos.x, inputPos.y);
    DrawFrame(shell, Delegate<void()>{});
    io.AddMouseButtonEvent(0, true);
    DrawFrame(shell, Delegate<void()>{});
    io.AddMouseButtonEvent(0, false);
    DrawFrame(shell, Delegate<void()>{});

    io.AddInputCharactersUTF8("ping");
    DrawFrame(shell, Delegate<void()>{});

    io.AddKeyEvent(ImGuiKey_Enter, true);
    DrawFrame(shell, Delegate<void()>{});
    io.AddKeyEvent(ImGuiKey_Enter, false);
    DrawFrame(shell, Delegate<void()>{});

    EXPECT_EQ(recorder.Calls, 1);
    EXPECT_EQ(recorder.LastCommand, "ping");
}
