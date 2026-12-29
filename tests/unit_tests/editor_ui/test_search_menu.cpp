#include "SearchMenu.hpp"
#include "UiFrame.hpp"
#include "UiText.hpp"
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

    constexpr std::array k_Entries
    {
        MenuEntry{ .Name = "fBm", .Group = "Sources", .Keywords = "fractal perlin" },
        MenuEntry{ .Name = "Cellular", .Group = "Sources", .Keywords = "voronoi" },
        MenuEntry{ .Name = "Scale bias", .Group = "One input", .Keywords = "multiply add" },
        MenuEntry{ .Name = "Add", .Group = "Several inputs", .Keywords = "" },
        MenuEntry{ .Name = "Blend", .Group = "Several inputs", .Keywords = "lerp" },
    };

    class SearchMenuTest : public ::testing::Test
    {
    protected:
        SearchMenuTest() : context{ ImGui::CreateContext() }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1000.0f, 700.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            // as ImGuiModule sets it: the arrow keys must still move the mark and not the focus
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            io.AddMousePosEvent(300.0f, 200.0f);
            Frame();
        }

        ~SearchMenuTest() override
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

            if (const std::optional<int32_t> index = menu.Draw("##menu", k_Entries); index.has_value())
            {
                chosen.push_back(*index);
            }

            ImGui::End();
            ImGui::Render();
        }

        void Open()
        {
            menu.Open();
            Frame();
            Frame();
            Frame();
        }

        void Press(ImGuiKey key)
        {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frame();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frame();
        }

        void Type(const char* text)
        {
            ImGui::GetIO().AddInputCharactersUTF8(text);
            Frame();
            Frame();
        }

        ImGuiContext* context{ nullptr };
        SearchMenu menu;
        std::vector<int32_t> chosen;
    };
}

TEST(LabelTests, NamesBecomeSentenceCase)
{
    EXPECT_EQ(LabelFromName("OctaveCount"), "Octave count");
    EXPECT_EQ(LabelFromName("Seed"), "Seed");
    EXPECT_EQ(LabelFromName("OriginX"), "Origin X");
    EXPECT_EQ(LabelFromName("F2MinusF1"), "F2 minus F1");
    EXPECT_EQ(LabelFromName("UVScale"), "UV scale");
    EXPECT_EQ(LabelFromName("snake_case_name"), "snake case name");
    EXPECT_EQ(LabelFromName("Already a Label"), "Already a Label");
    EXPECT_EQ(LabelFromName(""), "");
}

TEST(FindEntriesTests, TheNameWinsOverTheOtherWords)
{
    EXPECT_EQ(FindEntries(k_Entries, ""), (std::vector<int32_t>{ 0, 1, 2, 3, 4 }));
    EXPECT_EQ(FindEntries(k_Entries, "   "), (std::vector<int32_t>{ 0, 1, 2, 3, 4 }));
    // "Add" starts with it, and "Scale bias" has it as another word
    EXPECT_EQ(FindEntries(k_Entries, "ADD"), (std::vector<int32_t>{ 3, 2 }));
    // Trailing spaces must not demote prefix/word-start matches
    EXPECT_EQ(FindEntries(k_Entries, "ADD "), (std::vector<int32_t>{ 3, 2 }));
    EXPECT_EQ(FindEntries(k_Entries, "  bias  "), (std::vector<int32_t>{ 2 }));
    // a word of the name comes before a part of a word
    EXPECT_EQ(FindEntries(k_Entries, "b"), (std::vector<int32_t>{ 4, 2, 0 }));
    EXPECT_EQ(FindEntries(k_Entries, "  voronoi"), (std::vector<int32_t>{ 1 }));
    EXPECT_EQ(FindEntries(k_Entries, "sources fractal"), (std::vector<int32_t>{ 0 }));
    EXPECT_TRUE(FindEntries(k_Entries, "fractal lerp").empty());
}

TEST_F(SearchMenuTest, TypingAndEnterChoose)
{
    Open();
    ASSERT_TRUE(menu.IsOpen());
    Type("vor");
    Press(ImGuiKey_Enter);
    EXPECT_EQ(chosen, (std::vector<int32_t>{ 1 }));
    EXPECT_FALSE(menu.IsOpen());

    // the next one starts with an empty search
    Open();
    Press(ImGuiKey_Enter);
    EXPECT_EQ(chosen, (std::vector<int32_t>{ 1, 0 }));
}

TEST_F(SearchMenuTest, TheArrowKeysMoveTheMark)
{
    Open();
    Press(ImGuiKey_DownArrow);
    Press(ImGuiKey_DownArrow);
    Press(ImGuiKey_DownArrow);
    Press(ImGuiKey_UpArrow);
    Press(ImGuiKey_Enter);
    EXPECT_EQ(chosen, (std::vector<int32_t>{ 2 }));

    // up from the first one goes to the last one
    Open();
    Press(ImGuiKey_UpArrow);
    Press(ImGuiKey_Enter);
    EXPECT_EQ(chosen, (std::vector<int32_t>{ 2, 4 }));
}

TEST_F(SearchMenuTest, EscapeClosesAndNothingFoundIsNotChosen)
{
    Open();
    Type("zzz");
    Press(ImGuiKey_Enter);
    EXPECT_TRUE(menu.IsOpen());
    Press(ImGuiKey_Escape);
    Frame();
    EXPECT_FALSE(menu.IsOpen());
    EXPECT_TRUE(chosen.empty());
}
