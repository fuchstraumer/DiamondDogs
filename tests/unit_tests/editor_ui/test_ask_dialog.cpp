#include "AskDialog.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace
{
    using namespace dd::ui;

    constexpr std::array<std::string_view, 1> k_Lines{ "Without saving, the changes are lost." };
    constexpr std::array<std::string_view, 3> k_Buttons{ "Save", "Don't save", "Cancel" };

    class AskDialogTest : public ::testing::Test
    {
    protected:
        AskDialogTest() : context{ ImGui::CreateContext() }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1000.0f, 700.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            Frame();
        }

        ~AskDialogTest() override
        {
            ImGui::DestroyContext(context);
        }

        void Frame()
        {
            const UiTheme theme = MakeEditorTheme();
            const dd::ui::Frame frame{ .Theme = &theme, .Fonts = nullptr, .DataColors = nullptr, .Proposals = nullptr,
                                       .DpiScale = 1.0f, .TimeSeconds = 0.0 };
            ImGui::NewFrame();
            const FrameScope scope{ frame };
            ImGui::SetNextWindowPos(ImVec2{ 0.0f, 0.0f });
            ImGui::SetNextWindowSize(ImVec2{ 1000.0f, 700.0f });
            ImGui::Begin("Host", nullptr, ImGuiWindowFlags_NoDecoration);
            clicksBehind += ImGui::InvisibleButton("##behind", ImVec2{ 1000.0f, 700.0f }) ? 1 : 0;
            ImGui::End();

            if (isAsking)
            {
                const std::optional<int32_t> index = DrawAskDialog(AskDialogParams
                {
                    .Id = "##ask",
                    .Title = "Save changes?",
                    .Lines = k_Lines,
                    .Buttons = k_Buttons,
                    .CancelIndex = 2,
                });

                if (index.has_value())
                {
                    chosen.push_back(*index);
                    isAsking = false;
                }
            }

            ImGui::Render();
        }

        void Press(ImGuiKey key)
        {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frame();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frame();
        }

        void Click(float x, float y)
        {
            ImGui::GetIO().AddMousePosEvent(x, y);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(0, true);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            Frame();
        }

        void Ask()
        {
            isAsking = true;
            Frame();
            Frame();
        }

        ImGuiContext* context{ nullptr };
        bool isAsking{ false };
        int32_t clicksBehind{ 0 };
        std::vector<int32_t> chosen;
    };
}

TEST_F(AskDialogTest, EnterChoosesTheFirstAndEscapeTheCancelButton)
{
    Ask();
    Press(ImGuiKey_Enter);
    Ask();
    Press(ImGuiKey_Escape);
    Ask();
    Press(ImGuiKey_A);
    EXPECT_EQ(chosen, (std::vector<int32_t>{ 0, 2 }));
    EXPECT_TRUE(isAsking);
}

TEST_F(AskDialogTest, TheKeyThatOpenedItIsNotAnAnswer)
{
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
    isAsking = true;
    Frame();
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
    Frame();
    EXPECT_TRUE(chosen.empty());
}

TEST_F(AskDialogTest, NothingBehindItGetsAClick)
{
    Click(20.0f, 20.0f);
    EXPECT_EQ(clicksBehind, 1);
    Ask();
    Click(20.0f, 20.0f);
    EXPECT_EQ(clicksBehind, 1);
    EXPECT_TRUE(isAsking);

    // each button is found by its place, from left to right
    std::vector<int32_t> found;

    for (float x = 300.0f; x < 720.0f; x += 10.0f)
    {
        for (float y = 330.0f; y < 420.0f; y += 12.0f)
        {
            chosen.clear();

            if (!isAsking)
            {
                Ask();
            }

            Click(x, y);

            if (!chosen.empty() && (found.empty() || found.back() != chosen.front()))
            {
                found.push_back(chosen.front());
            }
        }
    }

    EXPECT_EQ(found, (std::vector<int32_t>{ 0, 1, 2 }));

    // after an answer the window behind works again
    if (isAsking)
    {
        Press(ImGuiKey_Escape);
    }

    const int32_t before = clicksBehind;
    Click(20.0f, 20.0f);
    EXPECT_EQ(clicksBehind, before + 1);
}
