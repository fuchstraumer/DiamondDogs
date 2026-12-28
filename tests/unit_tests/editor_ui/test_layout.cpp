#include "UiControls.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "ImGuiModule.hpp"
#include "containers/SmallVector.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace
{
    class HeadlessImGuiFrame
    {
    public:
        HeadlessImGuiFrame() :
            context{ ImGui::CreateContext() }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1280.0f, 720.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            // headless: no renderer uploads the atlas, so declare one that takes textures (1.92 protocol)
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            ImGui::NewFrame();
        }

        ~HeadlessImGuiFrame()
        {
            if (ended)
            {
                ImGui::DestroyContext(context);
                return;
            }

            if (begunWindow)
            {
                ImGui::End();
            }

            ImGui::Render();
            ImGui::EndFrame();
            ImGui::DestroyContext(context);
        }

        HeadlessImGuiFrame(const HeadlessImGuiFrame&) = delete;
        HeadlessImGuiFrame& operator=(const HeadlessImGuiFrame&) = delete;

        void BeginWindow(const char* name, float width, float height)
        {
            ImGui::SetNextWindowPos(ImVec2{ 20.0f, 30.0f }, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2{ width, height }, ImGuiCond_Always);
            begunWindow = ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration);
            EXPECT_TRUE(begunWindow);
        }

        void EndFrameAndRender()
        {
            if (begunWindow)
            {
                ImGui::End();
                begunWindow = false;
            }

            ImGui::Render();
            ImGui::EndFrame();
            ended = true;
        }

    private:
        ImGuiContext* context{ nullptr };
        bool begunWindow{ false };
        bool ended{ false };
    };
}

TEST(UiLayoutRect, GeometryAndInsetClamping)
{
    const dd::ui::Rect rect{ 10.0f, 20.0f, 110.0f, 70.0f };
    EXPECT_FLOAT_EQ(rect.Width(), 100.0f);
    EXPECT_FLOAT_EQ(rect.Height(), 50.0f);
    EXPECT_FALSE(rect.IsEmpty());

    const dd::ui::Rect inset = rect.Inset(8.0f, 5.0f);
    EXPECT_FLOAT_EQ(inset.MinX, 18.0f);
    EXPECT_FLOAT_EQ(inset.MinY, 25.0f);
    EXPECT_FLOAT_EQ(inset.MaxX, 102.0f);
    EXPECT_FLOAT_EQ(inset.MaxY, 65.0f);
    EXPECT_FLOAT_EQ(inset.Width(), 84.0f);
    EXPECT_FLOAT_EQ(inset.Height(), 40.0f);

    const dd::ui::Rect collapsed = rect.Inset(60.0f, 30.0f);
    EXPECT_FLOAT_EQ(collapsed.Width(), 0.0f);
    EXPECT_FLOAT_EQ(collapsed.Height(), 0.0f);
    EXPECT_TRUE(collapsed.IsEmpty());

    const dd::ui::Rect inverted{ 50.0f, 40.0f, 20.0f, 10.0f };
    EXPECT_FLOAT_EQ(inverted.Width(), 0.0f);
    EXPECT_FLOAT_EQ(inverted.Height(), 0.0f);
    EXPECT_TRUE(inverted.IsEmpty());
}

TEST(UiLayoutSolveTrackSizes, FixedFractionFillFitAndGaps)
{
    foundation::SmallVector<dd::ui::SizeSpec, 4> specs;
    specs.push_back(dd::ui::SizeSpec::Fixed(40.0f));
    specs.push_back(dd::ui::SizeSpec::Fraction(0.25f));
    specs.push_back(dd::ui::SizeSpec::Fill(1.0f));
    specs.push_back(dd::ui::SizeSpec::Fill(2.0f));

    foundation::SmallVector<float, 4> sizes;
    sizes.resize(4);

    // available=230, gap=10 -> totalGap=30, usable=200
    // Fixed=40, Fraction(0.25)=50, remaining=110 split 1:2 -> 36.6667, 73.3333
    dd::ui::SolveTrackSizes(230.0f, 10.0f, specs, sizes);
    EXPECT_FLOAT_EQ(sizes[0], 40.0f);
    EXPECT_FLOAT_EQ(sizes[1], 50.0f);
    EXPECT_NEAR(sizes[2], 110.0f / 3.0f, 1e-4f);
    EXPECT_NEAR(sizes[3], 220.0f / 3.0f, 1e-4f);

    foundation::SmallVector<dd::ui::SizeSpec, 3> fitSpecs;
    fitSpecs.push_back(dd::ui::SizeSpec::Fit());
    fitSpecs.push_back(dd::ui::SizeSpec{ dd::ui::SizeKind::Fit, 30.0f });
    fitSpecs.push_back(dd::ui::SizeSpec::FillEqual());

    foundation::SmallVector<float, 3> fitSizes;
    fitSizes.resize(3);

    // available=150, gap=10 -> totalGap=20, usable=130; explicit Fit(30) takes 30, remaining 100 split 1:1
    dd::ui::SolveTrackSizes(150.0f, 10.0f, fitSpecs, fitSizes);
    EXPECT_FLOAT_EQ(fitSizes[0], 50.0f);
    EXPECT_FLOAT_EQ(fitSizes[1], 30.0f);
    EXPECT_FLOAT_EQ(fitSizes[2], 50.0f);
}

TEST(UiLayoutSolveTrackSizes, EmptyAndUnderBudgetClamping)
{
    foundation::SmallVector<dd::ui::SizeSpec, 2> emptySpecs;
    foundation::SmallVector<float, 2> emptySizes;
    dd::ui::SolveTrackSizes(100.0f, 5.0f, emptySpecs, emptySizes);

    foundation::SmallVector<dd::ui::SizeSpec, 2> specs;
    specs.push_back(dd::ui::SizeSpec::Fixed(80.0f));
    specs.push_back(dd::ui::SizeSpec::FillEqual());

    foundation::SmallVector<float, 2> sizes;
    sizes.resize(2);

    // available=60, gap=10 -> usable=50 < fixed(80), so Fill clamps to 0
    dd::ui::SolveTrackSizes(60.0f, 10.0f, specs, sizes);
    EXPECT_FLOAT_EQ(sizes[0], 80.0f);
    EXPECT_FLOAT_EQ(sizes[1], 0.0f);

    // gap alone exceeds available_extent -> usable=0, Fill clamps to 0
    dd::ui::SolveTrackSizes(5.0f, 20.0f, specs, sizes);
    EXPECT_FLOAT_EQ(sizes[0], 80.0f);
    EXPECT_FLOAT_EQ(sizes[1], 0.0f);
}

TEST(UiLayoutSolveHorizontalRects, PaddingGapAlignAndOverflowColumns)
{
    const dd::ui::Rect bounds{ 10.0f, 20.0f, 230.0f, 80.0f };
    foundation::SmallVector<dd::ui::SizeSpec, 2> fixedCols;
    fixedCols.push_back(dd::ui::SizeSpec::Fixed(40.0f));
    fixedCols.push_back(dd::ui::SizeSpec::Fixed(60.0f));

    foundation::SmallVector<dd::ui::Rect, 2> rects;
    rects.resize(2);

    // inner width = 220 - 2*10 = 200; totalWidth = 40 + 10 + 60 = 110; slack = 90
    dd::ui::BoxStyle style{};
    style.PaddingX = 10.0f;
    style.PaddingY = 5.0f;
    style.Gap = 10.0f;

    style.Align = dd::ui::CrossAlign::Start;
    dd::ui::SolveHorizontalRects(bounds, fixedCols, style, rects);
    EXPECT_FLOAT_EQ(rects[0].MinX, 20.0f);
    EXPECT_FLOAT_EQ(rects[0].MaxX, 60.0f);
    EXPECT_FLOAT_EQ(rects[0].MinY, 25.0f);
    EXPECT_FLOAT_EQ(rects[0].MaxY, 75.0f);
    EXPECT_FLOAT_EQ(rects[1].MinX, 70.0f);
    EXPECT_FLOAT_EQ(rects[1].MaxX, 130.0f);

    style.Align = dd::ui::CrossAlign::Center;
    dd::ui::SolveHorizontalRects(bounds, fixedCols, style, rects);
    EXPECT_FLOAT_EQ(rects[0].MinX, 65.0f);
    EXPECT_FLOAT_EQ(rects[1].MaxX, 175.0f);

    style.Align = dd::ui::CrossAlign::End;
    dd::ui::SolveHorizontalRects(bounds, fixedCols, style, rects);
    EXPECT_FLOAT_EQ(rects[0].MinX, 110.0f);
    EXPECT_FLOAT_EQ(rects[1].MaxX, 220.0f);

    style.Align = dd::ui::CrossAlign::Stretch;
    dd::ui::SolveHorizontalRects(bounds, fixedCols, style, rects);
    EXPECT_FLOAT_EQ(rects[0].MinX, 20.0f);
    EXPECT_FLOAT_EQ(rects[1].MaxX, 130.0f);

    // 6 columns (> inline capacity 4 in HBox) verifies SmallVector fallback cleanly
    foundation::SmallVector<dd::ui::SizeSpec, 8> sixCols;
    for (int32_t index = 0; index < 6; ++index)
    {
        sixCols.push_back(dd::ui::SizeSpec::FillEqual());
    }

    foundation::SmallVector<dd::ui::Rect, 4> sixRects;
    sixRects.resize(6);
    EXPECT_FALSE(sixRects.is_inline());

    dd::ui::BoxStyle sixStyle{};
    sixStyle.Gap = 4.0f;
    dd::ui::SolveHorizontalRects(dd::ui::Rect{ 0.0f, 0.0f, 140.0f, 20.0f }, sixCols, sixStyle, sixRects);
    // usable = 140 - 5*4 = 120, each = 20
    for (int32_t index = 0; index < 6; ++index)
    {
        EXPECT_FLOAT_EQ(sixRects[static_cast<size_t>(index)].MinX, static_cast<float>(index) * 24.0f);
        EXPECT_FLOAT_EQ(sixRects[static_cast<size_t>(index)].Width(), 20.0f);
    }
}

TEST(UiLayoutGrid, MultiRowCellPositions)
{
    const dd::ui::Rect origin{ 10.0f, 20.0f, 230.0f, 200.0f };
    // width=220, columns=3, gapX=10 -> cellWidth = (220 - 20)/3 = 200/3
    const float expectedWidth = 200.0f / 3.0f;

    const dd::ui::Rect c0 = dd::ui::SolveGridCellRect(origin, 3, 24.0f, 10.0f, 6.0f, 0);
    EXPECT_FLOAT_EQ(c0.MinX, 10.0f);
    EXPECT_FLOAT_EQ(c0.MinY, 20.0f);
    EXPECT_NEAR(c0.Width(), expectedWidth, 1e-4f);
    EXPECT_FLOAT_EQ(c0.Height(), 24.0f);

    const dd::ui::Rect c4 = dd::ui::SolveGridCellRect(origin, 3, 24.0f, 10.0f, 6.0f, 4);
    EXPECT_NEAR(c4.MinX, 10.0f + expectedWidth + 10.0f, 1e-4f);
    EXPECT_FLOAT_EQ(c4.MinY, 50.0f);
    EXPECT_NEAR(c4.Width(), expectedWidth, 1e-4f);
    EXPECT_FLOAT_EQ(c4.Height(), 24.0f);
}

TEST(UiThemeTests, TokensAlphaAndRoleSizes)
{
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    EXPECT_EQ(theme.Colors.Chrome, IM_COL32(11, 13, 16, 255));
    EXPECT_EQ(theme.Colors.Surface, IM_COL32(20, 23, 28, 255));
    EXPECT_EQ(theme.Colors.SurfaceRaised, IM_COL32(30, 34, 41, 255));
    EXPECT_EQ(theme.Colors.FieldFill, IM_COL32(255, 255, 255, 20));
    EXPECT_EQ(theme.Colors.TextValue, IM_COL32(214, 219, 226, 255));
    EXPECT_EQ(theme.Colors.TextLabel, IM_COL32(150, 158, 170, 255));
    EXPECT_EQ(theme.Colors.TextHint, IM_COL32(124, 133, 146, 255));
    EXPECT_EQ(theme.Colors.FieldEdge, IM_COL32(96, 103, 114, 255));
    EXPECT_EQ(theme.Colors.Accent, IM_COL32(110, 200, 222, 255));
    EXPECT_EQ(theme.Colors.AccentHover, IM_COL32(138, 214, 232, 255));
    EXPECT_EQ(theme.Colors.OnAccent, IM_COL32(10, 24, 29, 255));
    EXPECT_FLOAT_EQ(theme.Spacing.Radius, 4.0f);
    EXPECT_FLOAT_EQ(theme.Spacing.ControlHeight, 26.0f);
    EXPECT_FLOAT_EQ(theme.Spacing.SectionGap, 16.0f);

    const uint32_t halfAlpha = dd::ui::WithAlpha(IM_COL32(72, 208, 232, 200), 0.5f);
    EXPECT_EQ((halfAlpha >> IM_COL32_A_SHIFT) & 0xFFu, 100u);
    EXPECT_EQ(halfAlpha & ~IM_COL32_A_MASK, IM_COL32(72, 208, 232, 200) & ~IM_COL32_A_MASK);

    const uint32_t clampedAlpha = dd::ui::WithAlpha(IM_COL32(72, 208, 232, 200), 2.0f);
    EXPECT_EQ((clampedAlpha >> IM_COL32_A_SHIFT) & 0xFFu, 255u);

    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Hero), 56.0f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::HeroNarrow), 40.0f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Title), 19.0f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Body), 15.0f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Row), 13.5f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Caption), 12.5f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Unit), 12.0f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Log), 12.5f);
    EXPECT_FLOAT_EQ(dd::ui::RoleSize(dd::ui::TextRole::Note), 12.5f);
}

TEST(UiThemeTests, WcagContrastRatios)
{
    const auto blendOver = [](uint32_t fg, uint32_t bg) noexcept -> uint32_t
    {
        const double a = static_cast<double>((fg >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0;
        const auto mixCh = [a](uint32_t f, uint32_t b) noexcept -> uint32_t
        {
            return static_cast<uint32_t>(std::lround((a * static_cast<double>(f)) + ((1.0 - a) * static_cast<double>(b))));
        };
        const uint32_t r = mixCh((fg >> IM_COL32_R_SHIFT) & 0xFFu, (bg >> IM_COL32_R_SHIFT) & 0xFFu);
        const uint32_t g = mixCh((fg >> IM_COL32_G_SHIFT) & 0xFFu, (bg >> IM_COL32_G_SHIFT) & 0xFFu);
        const uint32_t b = mixCh((fg >> IM_COL32_B_SHIFT) & 0xFFu, (bg >> IM_COL32_B_SHIFT) & 0xFFu);
        return IM_COL32(r, g, b, 255);
    };

    const auto luminance = [](uint32_t col) noexcept -> double
    {
        const auto toLin = [](uint32_t ch) noexcept -> double
        {
            const double c = static_cast<double>(ch) / 255.0;
            return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
        };
        const double r = toLin((col >> IM_COL32_R_SHIFT) & 0xFFu);
        const double g = toLin((col >> IM_COL32_G_SHIFT) & 0xFFu);
        const double b = toLin((col >> IM_COL32_B_SHIFT) & 0xFFu);
        return (0.2126 * r) + (0.7152 * g) + (0.0722 * b);
    };

    const auto contrast = [&luminance](uint32_t a, uint32_t b) noexcept -> double
    {
        const double la = luminance(a);
        const double lb = luminance(b);
        return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
    };

    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    const uint32_t fieldOnSurface = blendOver(theme.Colors.FieldRest, theme.Colors.Surface);
    const uint32_t fillOnField = blendOver(theme.Colors.FieldFill, fieldOnSurface);

    EXPECT_GE(contrast(theme.Colors.TextValue, theme.Colors.Surface), 7.0);
    EXPECT_GE(contrast(theme.Colors.TextValue, fillOnField), 7.0);
    EXPECT_GE(contrast(theme.Colors.TextLabel, fieldOnSurface), 4.5);
    EXPECT_GE(contrast(theme.Colors.TextLabel, fillOnField), 4.5);
    EXPECT_GE(contrast(theme.Colors.TextHint, theme.Colors.Surface), 4.5);
    EXPECT_GE(contrast(theme.Colors.OnAccent, theme.Colors.Accent), 4.5);
}

TEST(UiControlsTests, SegmentedSelectorSameLineAndWidth)
{
    HeadlessImGuiFrame frame;
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::ApplyImGuiTheme(theme);
    frame.BeginWindow("SegmentedRow", 800.0f, 200.0f);

    const std::array<std::string_view, 2> leftOpts{ "Start preview", "Sim frames" };
    const std::array<std::string_view, 3> rightOpts{ "Combined", "Crust", "Stiffness" };
    int32_t leftSel = 0;
    int32_t rightSel = 0;

    ImGui::SetNextItemWidth(200.0f);
    (void)dd::ui::DrawSegmentedSelector("##left_seg", leftOpts, leftSel, 2);
    const ImVec2 firstMin = ImGui::GetItemRectMin();
    const ImVec2 firstMax = ImGui::GetItemRectMax();
    EXPECT_NEAR(firstMax.x - firstMin.x, 200.0f, 1.0f);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(260.0f);
    (void)dd::ui::DrawSegmentedSelector("##right_seg", rightOpts, rightSel, 3);
    const ImVec2 secondMin = ImGui::GetItemRectMin();
    const ImVec2 secondMax = ImGui::GetItemRectMax();

    EXPECT_NEAR(secondMin.y, firstMin.y, 1.0f);
    EXPECT_NEAR(secondMin.x, firstMax.x + ImGui::GetStyle().ItemSpacing.x, 1.0f);
    EXPECT_NEAR(secondMax.x - secondMin.x, 260.0f, 1.0f);

    frame.EndFrameAndRender();
}

TEST(UiControlsTests, ScrubberFrameFromXAndNewKitWidgets)
{
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(100.0f, 100.0f, 200.0f, 11), 0);
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(150.0f, 100.0f, 200.0f, 11), 5);
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(200.0f, 100.0f, 200.0f, 11), 10);
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(50.0f, 100.0f, 200.0f, 11), 0);
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(250.0f, 100.0f, 200.0f, 11), 10);
    EXPECT_EQ(dd::ui::ScrubberFrameFromX(150.0f, 100.0f, 200.0f, 1), 0);

    HeadlessImGuiFrame frame;
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::ApplyImGuiTheme(theme);
    frame.BeginWindow("KitSmoke", 640.0f, 480.0f);

    {
        const dd::ui::PanelBody body("##body", 60.0f);
        const std::array<std::string_view, 2> tabs{ "Start preview", "Sim frames" };
        int32_t tabIdx = 0;
        EXPECT_FALSE(dd::ui::DrawViewTabs("##tabs", tabs, tabIdx));
        ImGui::SameLine();
        bool follow = true;
        EXPECT_FALSE(dd::ui::DrawToggle("##follow", "Follow", &follow));
        int32_t curFrame = 2;
        EXPECT_FALSE(dd::ui::DrawScrubber(dd::ui::ScrubberParams{ .Id = "##scrub", .FrameLabel = "10 My", .FrameCount = 10, .Width = 200.0f }, &curFrame));

        int32_t choice = 0;
        const std::array<std::string_view, 2> presets{ "Default", "Blocky" };
        EXPECT_FALSE(dd::ui::DrawChoiceRow(dd::ui::ChoiceRowParams{ .Id = "##choice", .Label = "Preset" }, presets, choice));

        int32_t seed = 42;
        const dd::ui::IntFieldResult intRes = dd::ui::DrawIntField(dd::ui::IntFieldParams{ .Id = "##seed", .ActionIcon = dd::ui::IconKind::Dice }, &seed);
        EXPECT_FALSE(intRes.Changed);
        EXPECT_FALSE(intRes.ActionClicked);
    }

    {
        const dd::ui::PanelFooter footer("##footer");
        EXPECT_FALSE(dd::ui::DrawButton(dd::ui::ButtonParams{ .Id = "##run", .Label = "Run", .Kind = dd::ui::ButtonKind::Primary, .Icon = dd::ui::IconKind::Play }));
    }

    frame.EndFrameAndRender();
}

TEST(UiLayoutHeadlessImGui, ContainersAndControlsSmokeAndStackBalance)
{
    HeadlessImGuiFrame frame;
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::ApplyImGuiTheme(theme);

    frame.BeginWindow("EditorUiSmoke", 640.0f, 480.0f);
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const int32_t initialItemWidthDepth = window->DC.ItemWidthStack.Size;

    {
        dd::ui::BoxStyle outerStyle{};
        outerStyle.Gap = 8.0f;
        outerStyle.PaddingX = 12.0f;
        outerStyle.PaddingY = 10.0f;

        dd::ui::VBox outer(dd::ui::Rect{ 40.0f, 50.0f, 540.0f, 450.0f }, outerStyle);

        const dd::ui::Rect headerSlot = outer.Slot(dd::ui::SizeSpec::Fixed(30.0f));
        EXPECT_FLOAT_EQ(headerSlot.MinX, 52.0f);
        EXPECT_FLOAT_EQ(headerSlot.MinY, 60.0f);
        EXPECT_FLOAT_EQ(headerSlot.Width(), 476.0f);
        EXPECT_FLOAT_EQ(headerSlot.Height(), 30.0f);
        EXPECT_FLOAT_EQ(ImGui::GetCursorScreenPos().x, 52.0f);
        EXPECT_FLOAT_EQ(ImGui::GetCursorScreenPos().y, 60.0f);
        dd::ui::DrawSectionHeader("SIMULATION");

        outer.Spacer(6.0f);
        outer.Divider();

        const dd::ui::Rect nestedSlot = outer.Slot(dd::ui::SizeSpec::Fixed(90.0f));
        {
            dd::ui::BoxStyle innerStyle{};
            innerStyle.Gap = 4.0f;
            dd::ui::VBox inner(innerStyle);
            const dd::ui::Rect innerFirst = inner.Slot(dd::ui::SizeSpec::Fixed(24.0f));
            EXPECT_FLOAT_EQ(innerFirst.MinX, nestedSlot.MinX);
            EXPECT_FLOAT_EQ(innerFirst.MinY, nestedSlot.MinY);
            EXPECT_FLOAT_EQ(innerFirst.Width(), nestedSlot.Width());
            dd::ui::DrawKeyValue("Wind Speed", "12.4", "m/s");

            const dd::ui::Rect innerSecond = inner.Slot(dd::ui::SizeSpec::Fixed(24.0f));
            EXPECT_FLOAT_EQ(innerSecond.MinY, innerFirst.MaxY + 4.0f);
            dd::ui::DrawNote("Telemetry note");
        }

        const dd::ui::Rect hboxSlot = outer.Slot(dd::ui::SizeSpec::Fixed(32.0f));
        {
            foundation::SmallVector<dd::ui::SizeSpec, 6> cols;
            cols.push_back(dd::ui::SizeSpec::Fixed(80.0f));
            cols.push_back(dd::ui::SizeSpec::FillEqual());
            cols.push_back(dd::ui::SizeSpec::Fill(2.0f));
            cols.push_back(dd::ui::SizeSpec::Fixed(50.0f));
            cols.push_back(dd::ui::SizeSpec::FillEqual());
            cols.push_back(dd::ui::SizeSpec::Fixed(40.0f));

            dd::ui::BoxStyle hboxStyle{};
            hboxStyle.Gap = 4.0f;
            dd::ui::HBox row(0.0f, cols, hboxStyle);
            EXPECT_EQ(row.ColumnCount(), 6);

            const dd::ui::Rect c0 = row.Next();
            EXPECT_FLOAT_EQ(c0.MinX, hboxSlot.MinX);
            EXPECT_FLOAT_EQ(c0.Width(), 80.0f);
            EXPECT_FLOAT_EQ(c0.Height(), hboxSlot.Height());

            const dd::ui::Rect c1 = row.Next();
            EXPECT_FLOAT_EQ(c1.MinX, c0.MaxX + 4.0f);

            for (int32_t colIndex = 2; colIndex < 6; ++colIndex)
            {
                const dd::ui::Rect col = row.Next();
                EXPECT_FALSE(col.IsEmpty());
            }

            const dd::ui::Rect pastEnd = row.Next();
            EXPECT_TRUE(pastEnd.IsEmpty());
        }

        const dd::ui::Rect gridSlot = outer.Slot(dd::ui::SizeSpec::Fixed(60.0f));
        {
            dd::ui::Grid grid(2, 24.0f, 8.0f, 6.0f);
            const dd::ui::Rect g0 = grid.NextCell();
            const dd::ui::Rect g1 = grid.NextCell();
            const dd::ui::Rect g2 = grid.NextCell();
            EXPECT_FLOAT_EQ(g0.MinX, gridSlot.MinX);
            EXPECT_FLOAT_EQ(g0.MinY, gridSlot.MinY);
            EXPECT_FLOAT_EQ(g1.MinX, g0.MaxX + 8.0f);
            EXPECT_FLOAT_EQ(g2.MinY, g0.MaxY + 6.0f);
        }

        const dd::ui::Rect cardSlot = outer.Slot(dd::ui::SizeSpec::Fixed(150.0f));
        {
            dd::ui::Card card("OCEAN CARD");
            EXPECT_GE(ImGui::GetCursorScreenPos().x, cardSlot.MinX);

            {
                dd::ui::PropertyRow prop("Enable Swell", 28.0f);
                EXPECT_GT(prop.ValueRect().Width(), 0.0f);
                bool enabled = true;
                EXPECT_FALSE(dd::ui::DrawTelemetryToggle("##swell_toggle",
                                                          "",
                                                          "OFF",
                                                          "ON",
                                                          &enabled));
            }

            foundation::SmallVector<std::string_view, 3> options;
            options.push_back("LOW");
            options.push_back("MED");
            options.push_back("HIGH");
            int32_t selected = 1;
            EXPECT_FALSE(dd::ui::DrawSegmentedSelector("##quality", options, selected, 3));

            float windSpeed = 10.0f;
            const dd::ui::SliderParams windParams
            {
                .Id = "##wind_speed",
                .Label = "Wind",
                .Hint = "Wind speed in m/s",
                .ValueText = "10.0",
                .UnitText = "m/s",
                .Min = 0.0f,
                .Max = 30.0f,
            };
            EXPECT_FALSE(dd::ui::DrawArtistSlider(windParams, &windSpeed));

            float directionDeg = 45.0f;
            const dd::ui::SliderParams angleParams
            {
                .Id = "##wind_dir",
                .Label = "Direction",
                .Hint = "Degrees",
                .Min = -180.0f,
                .Max = 180.0f,
            };
            EXPECT_FALSE(dd::ui::DrawAngleSlider(angleParams, &directionDeg));
        }
    }

    EXPECT_EQ(window->DC.ItemWidthStack.Size, initialItemWidthDepth);
    frame.EndFrameAndRender();
}
