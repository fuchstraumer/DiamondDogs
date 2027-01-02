#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
    struct TintColor
    {
        float R{ 0.5f };
        float G{ 0.5f };
        float B{ 0.5f };
    };

    struct TintScene
    {
        TintColor Tint{};
    };
}

template<>
struct foundation::reflect::Describe<TintColor>
{
    static constexpr std::string_view Name = "TintColor";
    static constexpr std::tuple Fields
    {
        Field<TintColor, float>{ "R", &TintColor::R },
        Field<TintColor, float>{ "G", &TintColor::G },
        Field<TintColor, float>{ "B", &TintColor::B },
    };
};

template<>
struct foundation::reflect::Describe<TintScene>
{
    static constexpr std::string_view Name = "TintScene";
    static constexpr std::tuple Fields
    {
        Field<TintScene, TintColor>{ "Tint", &TintScene::Tint, { .Ui = { .Widget = "ColorRgb" } } },
    };
};

namespace
{
    using namespace dd::ui;

    class InspectorColorTest : public ::testing::Test
    {
    protected:
        InspectorColorTest() : context{ ImGui::CreateContext() }, inspector{ widgets }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 400.0f, 700.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            widgets.RegisterBuiltins();
            Frame();
            Frame();
        }

        ~InspectorColorTest() override
        {
            ImGui::DestroyContext(context);
        }

        // the scene is not changed here, as an application with a preview does not change the stored asset
        void Frame()
        {
            const UiTheme theme = MakeEditorTheme();
            const dd::ui::Frame frame{ .Theme = &theme, .Fonts = nullptr, .DataColors = nullptr, .Proposals = nullptr,
                                       .DpiScale = 1.0f, .TimeSeconds = 0.0 };
            ProposalBuffer buffer;
            ImGui::NewFrame();
            const FrameScope scope{ frame };
            ApplyImGuiTheme(theme);
            ImGui::SetNextWindowPos(ImVec2{ 0.0f, 0.0f });
            ImGui::SetNextWindowSize(ImVec2{ 400.0f, 700.0f });
            ImGui::Begin("Host", nullptr, ImGuiWindowFlags_NoDecoration);
            rowY = ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f;
            swatchX = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 0.5f;
            inspector.Draw(3u, "", scene, buffer, k_NoDecorator);
            ImGui::End();
            ImGui::Render();

            for (const EditProposal& proposal : buffer.Proposals())
            {
                proposals.push_back(proposal);
            }
        }

        void Click(float x, float y)
        {
            ImGui::GetIO().AddMousePosEvent(x, y);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(0, true);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            Frame();
            Frame();
        }

        ImGuiContext* context{ nullptr };
        WidgetRegistry widgets;
        Inspector inspector;
        TintScene scene;
        std::vector<EditProposal> proposals;
        float rowY{ 0.0f };
        float swatchX{ 0.0f };
    };
}

TEST_F(InspectorColorTest, ClickingTheSwatchOpensThePicker)
{
    Click(swatchX, rowY);
    EXPECT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
}

TEST_F(InspectorColorTest, TypingAHexValueCommitsThatColor)
{
    Click(swatchX - 60.0f, rowY);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_A, true);
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_A, false);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    Frame();
    ImGui::GetIO().AddInputCharactersUTF8("#FF0000");
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
    Frame();

    ASSERT_FALSE(proposals.empty());
    EXPECT_EQ(proposals.back().Commit, CommitKind::Commit);
    EXPECT_EQ(std::get<std::string>(proposals.back().Value), "{\"R\":1,\"G\":0,\"B\":0}");
}
