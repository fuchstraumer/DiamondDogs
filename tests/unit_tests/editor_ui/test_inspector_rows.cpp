#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
    struct RowPoint
    {
        float Input{ 0.0f };
        float Output{ 0.0f };
    };

    struct RowScene
    {
        int32_t Octaves{ 8 };
        uint32_t Seed{ 5 };
        uint32_t Size{ 512 };
        std::vector<RowPoint> Points{ RowPoint{ 0.0f, 0.0f }, RowPoint{ 1.0f, 1.0f } };
    };
}

template<>
struct foundation::reflect::Describe<RowPoint>
{
    static constexpr std::string_view Name = "RowPoint";
    static constexpr std::tuple Fields
    {
        Field<RowPoint, float>{ "Input", &RowPoint::Input },
        Field<RowPoint, float>{ "Output", &RowPoint::Output },
    };
};

template<>
struct foundation::reflect::Describe<RowScene>
{
    static constexpr std::string_view Name = "RowScene";
    static constexpr std::tuple Fields
    {
        Field<RowScene, int32_t>{ "Octaves", &RowScene::Octaves, { .Range = FieldRange{ 1.0, 16.0 } } },
        Field<RowScene, uint32_t>{ "Seed", &RowScene::Seed, { .Ui = { .Widget = "Seed" } } },
        Field<RowScene, uint32_t>
        {
            "Size", &RowScene::Size, { .Range = FieldRange{ 1.0, 4096.0 }, .Ui = { .Widget = "PowerOfTwo" } },
        },
        Field<RowScene, std::vector<RowPoint>>
        {
            "Points", &RowScene::Points, { .Ui = { .ElementCount = FieldRange{ 2.0, 3.0 } } },
        },
    };
};

namespace
{
    using namespace dd::ui;

    // Draws an Inspector over a scene and makes its proposals, as an application does.
    class InspectorRowsTest : public ::testing::Test
    {
    protected:
        InspectorRowsTest() : context{ ImGui::CreateContext() }, inspector{ widgets }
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

        ~InspectorRowsTest() override
        {
            ImGui::DestroyContext(context);
        }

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
            inspector.Draw(3u, "", scene, buffer, k_NoDecorator);
            ImGui::End();
            ImGui::Render();

            for (const EditProposal& proposal : buffer.Proposals())
            {
                EXPECT_TRUE(ApplyEditProposal(foundation::reflect::GetTypeInfo<RowScene>(), &scene, proposal));
                proposals.push_back(proposal);
            }
        }

        void MoveTo(float x, float y)
        {
            ImGui::GetIO().AddMousePosEvent(x, y);
            Frame();
        }

        void Button(bool down)
        {
            ImGui::GetIO().AddMouseButtonEvent(0, down);
            Frame();
        }

        void Click(float x, float y)
        {
            MoveTo(x, y);
            Button(true);
            Button(false);
            // two clicks at one place would be a double click, which starts to type
            ImGui::GetIO().DeltaTime = 1.0f;
            Frame();
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        }

        // The middle of the row where a drag at this x makes a proposal for the path.
        float RowOf(std::string_view path, float x)
        {
            const RowScene before = scene;
            float first = 0.0f;
            float last = 0.0f;

            for (float y = 6.0f; y < 400.0f; y += 4.0f)
            {
                proposals.clear();
                MoveTo(x, y);
                Button(true);
                MoveTo(x + 40.0f, y);
                Button(false);
                const bool isRow = !proposals.empty() && proposals.front().Path == path;
                scene = before;
                ImGui::ClosePopupsOverWindow(nullptr, false);
                // the scan also clicks on the heading of the list, which folds it
                ImGui::FindWindowByName("Host")->StateStorage.Clear();
                Frame();

                if (isRow)
                {
                    first = first == 0.0f ? y : first;
                    last = y;
                }
            }

            proposals.clear();
            EXPECT_GT(first, 0.0f) << "no row for " << path;

            return (first + last) * 0.5f;
        }

        ImGuiContext* context{ nullptr };
        WidgetRegistry widgets;
        Inspector inspector;
        RowScene scene;
        std::vector<EditProposal> proposals;
    };
}

TEST_F(InspectorRowsTest, ASlowDragOfAnIntegerAddsUp)
{
    const float y = RowOf("Octaves", 250.0f);
    MoveTo(250.0f, y);
    Button(true);

    // one pixel in each frame is less than one step
    for (int32_t pixel = 1; pixel <= 90; ++pixel)
    {
        MoveTo(250.0f + static_cast<float>(pixel), y);
    }

    EXPECT_GT(scene.Octaves, 9);
    EXPECT_LT(scene.Octaves, 13);
    ASSERT_FALSE(proposals.empty());
    EXPECT_EQ(proposals.back().Commit, CommitKind::Preview);
    Button(false);
    EXPECT_EQ(proposals.back().Commit, CommitKind::Commit);

    MoveTo(250.0f, y);
    Button(true);
    MoveTo(2500.0f, y);
    Button(false);
    EXPECT_EQ(scene.Octaves, 16);
}

TEST_F(InspectorRowsTest, AnUnsignedNumberStopsAtZero)
{
    const float y = RowOf("Seed", 200.0f);
    MoveTo(300.0f, y);
    Button(true);
    MoveTo(200.0f, y);
    MoveTo(10.0f, y);
    Button(false);
    EXPECT_EQ(scene.Seed, 0u);
}

TEST_F(InspectorRowsTest, TheDiceGivesAnotherSeedEachTime)
{
    const float y = RowOf("Seed", 200.0f);
    std::vector<uint32_t> seeds{ scene.Seed };

    for (int32_t roll = 0; roll < 4; ++roll)
    {
        proposals.clear();
        // the button is at the right end of the row
        Click(378.0f, y);
        ASSERT_EQ(proposals.size(), 1u);
        EXPECT_EQ(proposals.front().Commit, CommitKind::Commit);
        EXPECT_LT(scene.Seed, 100'000u);
        EXPECT_FALSE(std::ranges::contains(seeds, scene.Seed));
        seeds.push_back(scene.Seed);
    }
}

TEST_F(InspectorRowsTest, APointIsOneRowWithACellForEachField)
{
    const float left = RowOf("Points[1].Input", 170.0f);
    const float right = RowOf("Points[1].Output", 300.0f);
    EXPECT_NEAR(left, right, 1.0f);
    EXPECT_NEAR(RowOf("Points[0].Input", 170.0f), left - 30.0f, 6.0f);
}

TEST_F(InspectorRowsTest, AListStaysInsideItsLimits)
{
    // plus and minus are the only controls between the size and the first point
    const float buttons = RowOf("Points[0].Input", 170.0f) - 30.0f;
    constexpr float k_Minus = 20.0f;
    constexpr float k_Plus = 50.0f;

    Click(k_Minus, buttons);
    EXPECT_EQ(scene.Points.size(), 2u);
    Click(k_Plus, buttons);
    EXPECT_EQ(scene.Points.size(), 3u);
    Click(k_Plus, buttons);
    EXPECT_EQ(scene.Points.size(), 3u);
    Click(k_Minus, buttons);
    EXPECT_EQ(scene.Points.size(), 2u);
}

TEST_F(InspectorRowsTest, ASizeIsAPowerOfTwo)
{
    // 100 is not in the list, and is shown until the author chooses another one
    const float y = RowOf("Seed", 200.0f) + 30.0f;
    scene.Size = 100;
    Click(300.0f, y);
    EXPECT_TRUE(proposals.empty());
    Click(300.0f, y + 50.0f);
    ASSERT_EQ(proposals.size(), 1u);
    EXPECT_EQ(proposals.front().Path, "Size");
    EXPECT_NE(scene.Size, 100u);
    EXPECT_EQ(scene.Size & (scene.Size - 1u), 0u);
}
