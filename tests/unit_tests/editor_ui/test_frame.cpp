#include "ImGuiModule.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <gtest/gtest.h>

TEST(DataColorRegistryTests, SetGetReplaceAndMissing)
{
    dd::ui::DataColorRegistry registry;
    EXPECT_EQ(registry.Count(), 0);
    EXPECT_EQ(registry.Get("Ocean.Wind"), dd::ui::DataColorRegistry::k_MissingColor);
    EXPECT_FALSE(registry.Contains("Ocean.Wind"));

    registry.Set("Ocean.Wind", IM_COL32(142, 176, 255, 255));
    registry.Set("Ocean.Swell", IM_COL32(236, 186, 112, 255));
    EXPECT_EQ(registry.Count(), 2);
    EXPECT_TRUE(registry.Contains("Ocean.Wind"));
    EXPECT_EQ(registry.Get("Ocean.Wind"), IM_COL32(142, 176, 255, 255));
    EXPECT_EQ(registry.Get("Ocean.Swell"), IM_COL32(236, 186, 112, 255));

    registry.Set("Ocean.Wind", IM_COL32(1, 2, 3, 255));
    EXPECT_EQ(registry.Count(), 2);
    EXPECT_EQ(registry.Get("Ocean.Wind"), IM_COL32(1, 2, 3, 255));
}

TEST(UiFrameTests, ScopeMakesTheFrameCurrentAndRestoresTheFallback)
{
    const dd::ui::UiTheme fallbackTheme = dd::ui::CurrentTheme();
    EXPECT_EQ(fallbackTheme.Colors.Surface, dd::ui::MakeEditorTheme().Colors.Surface);
    EXPECT_EQ(dd::ui::CurrentFrame().Fonts, nullptr);
    EXPECT_FLOAT_EQ(dd::ui::Px(10.0f), 10.0f);
    EXPECT_EQ(dd::ui::DataColor("Profiler.GraphicsQueue"), dd::ui::DataColorRegistry::k_MissingColor);

    dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    theme.Colors.Accent = IM_COL32(9, 8, 7, 255);
    dd::ui::DataColorRegistry colors;
    colors.Set("Profiler.GraphicsQueue", IM_COL32(104, 198, 168, 255));
    const ImGuiFontSet fonts{};
    const dd::ui::Frame frame{ .Theme = &theme, .Fonts = &fonts, .DataColors = &colors, .Proposals = nullptr,
                               .DpiScale = 1.5f, .TimeSeconds = 2.0 };

    {
        const dd::ui::FrameScope scope{ frame };
        EXPECT_EQ(&dd::ui::CurrentFrame(), &frame);
        EXPECT_EQ(dd::ui::CurrentTheme().Colors.Accent, IM_COL32(9, 8, 7, 255));
        EXPECT_FLOAT_EQ(dd::ui::Px(10.0f), 15.0f);
        EXPECT_EQ(dd::ui::DataColor("Profiler.GraphicsQueue"), IM_COL32(104, 198, 168, 255));
        // the role size scales with the frame's DPI scale
        EXPECT_FLOAT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Row).Size, 13.5f * 1.5f);
        EXPECT_FLOAT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Hero).Size, 56.0f * 1.5f);
    }

    EXPECT_NE(&dd::ui::CurrentFrame(), &frame);
    EXPECT_FLOAT_EQ(dd::ui::Px(10.0f), 10.0f);
}

TEST(UiFrameTests, RolesPickTheirFaces)
{
    // distinct non-null pointers stand in for the faces; ResolveFont only compares them
    alignas(8) unsigned char storage[5] = {};
    ImFont* light = reinterpret_cast<ImFont*>(&storage[0]);
    ImFont* regular = reinterpret_cast<ImFont*>(&storage[1]);
    ImFont* bold = reinterpret_cast<ImFont*>(&storage[2]);
    ImFont* caption = reinterpret_cast<ImFont*>(&storage[3]);
    ImFont* hero = reinterpret_cast<ImFont*>(&storage[4]);
    const ImGuiFontSet fonts{ .Light = light, .Regular = regular, .Bold = bold, .Caption = caption, .Hero = hero };
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    const dd::ui::Frame frame{ .Theme = &theme, .Fonts = &fonts, .DataColors = nullptr, .Proposals = nullptr,
                               .DpiScale = 1.0f, .TimeSeconds = 0.0 };
    const dd::ui::FrameScope scope{ frame };

    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Hero).Font, hero);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::HeroNarrow).Font, hero);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Title).Font, light);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Note).Font, light);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Caption).Font, caption);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Body).Font, regular);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Row).Font, regular);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Unit).Font, regular);
    EXPECT_EQ(dd::ui::ResolveFont(dd::ui::TextRole::Log).Font, regular);
    // emphasis is color and fill, so no role uses the bold face
    EXPECT_NE(dd::ui::ResolveFont(dd::ui::TextRole::Title).Font, bold);
}

TEST(UiLayoutTests, LabelColumnIsAClampedFractionOfTheRow)
{
    // the fallback frame: the editor theme at DPI 1. Fraction 0.38, min 96, max 190
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(100.0f), 96.0f);
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(300.0f), 114.0f);
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(1000.0f), 190.0f);

    // the limits scale with the frame's DPI, the fraction does not need to
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    const dd::ui::Frame frame{ .Theme = &theme, .Fonts = nullptr, .DataColors = nullptr, .Proposals = nullptr,
                               .DpiScale = 2.0f, .TimeSeconds = 0.0 };
    const dd::ui::FrameScope scope{ frame };
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(100.0f), 192.0f);
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(600.0f), 228.0f);
    EXPECT_FLOAT_EQ(dd::ui::LabelColumnWidth(2000.0f), 380.0f);
}
