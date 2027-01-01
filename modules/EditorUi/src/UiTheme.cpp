#include "UiTheme.hpp"
#include "ImGuiModule.hpp"
#include "UiFrame.hpp"
#include "imgui.h"
#include <algorithm>

namespace
{
    // the colors that differ between schemes; the rest are alphas over these
    struct Scheme
    {
        uint32_t Chrome;
        uint32_t Surface;
        uint32_t Raised;
        uint32_t Field;
        uint32_t FieldHover;
        uint32_t FieldActive;
        uint32_t FieldEdge;
        uint32_t Text;
        uint32_t Label;
        uint32_t Hint;
        uint32_t Accent;
        uint32_t AccentHover;
        uint32_t OnAccent;
    };

    [[nodiscard]] dd::ui::UiTheme MakeSchemeTheme(const Scheme& scheme) noexcept;
}

namespace dd::ui
{
    UiTheme MakeEditorTheme() noexcept
    {
        // the review's proposed values (WCAG ratios against the surface): value 12.9:1, label 6.6:1, hint 4.8:1,
        // field edge 3.2:1, accent 9.4:1
        UiTheme theme{};
        theme.Colors = UiColors
        {
            .Chrome = IM_COL32(11, 13, 16, 255),
            .Surface = IM_COL32(20, 23, 28, 255),
            .SurfaceRaised = IM_COL32(30, 34, 41, 255),
            .FieldRest = IM_COL32(255, 255, 255, 14),
            .FieldHover = IM_COL32(255, 255, 255, 26),
            .FieldActive = IM_COL32(255, 255, 255, 38),
            .FieldFill = IM_COL32(255, 255, 255, 20),
            .FieldEdge = IM_COL32(96, 103, 114, 255),
            .TextValue = IM_COL32(214, 219, 226, 255),
            .TextLabel = IM_COL32(150, 158, 170, 255),
            .TextHint = IM_COL32(124, 133, 146, 255),
            .LineWeak = IM_COL32(255, 255, 255, 28),
            .LineStrong = IM_COL32(255, 255, 255, 70),
            .Accent = IM_COL32(110, 200, 222, 255),
            .AccentHover = IM_COL32(138, 214, 232, 255),
            .OnAccent = IM_COL32(10, 24, 29, 255),
            .Warning = IM_COL32(242, 112, 82, 255),
            .Backdrop = IM_COL32(30, 35, 43, 255),
        };
        theme.Spacing = UiSpacing{};
        return theme;
    }

    UiTheme MakeEditorTheme(ThemeName name) noexcept
    {
        switch (name)
        {
        case ThemeName::DeepSpace:
            return MakeSchemeTheme(Scheme
            {
                IM_COL32(7, 11, 18, 255), IM_COL32(13, 19, 30, 255), IM_COL32(21, 30, 44, 255),
                IM_COL32(26, 36, 53, 255), IM_COL32(34, 47, 68, 255), IM_COL32(43, 58, 83, 255),
                IM_COL32(84, 101, 128, 255), IM_COL32(228, 234, 243, 255), IM_COL32(142, 155, 176, 255),
                IM_COL32(112, 124, 145, 255), IM_COL32(110, 200, 222, 255), IM_COL32(143, 216, 234, 255),
                IM_COL32(6, 19, 25, 255),
            });
        case ThemeName::Fjord:
            return MakeSchemeTheme(Scheme
            {
                IM_COL32(15, 18, 20, 255), IM_COL32(23, 27, 30, 255), IM_COL32(31, 37, 41, 255),
                IM_COL32(36, 43, 48, 255), IM_COL32(47, 55, 61, 255), IM_COL32(58, 68, 75, 255),
                IM_COL32(100, 111, 118, 255), IM_COL32(236, 238, 236, 255), IM_COL32(152, 163, 168, 255),
                IM_COL32(122, 133, 138, 255), IM_COL32(169, 203, 211, 255), IM_COL32(193, 220, 226, 255),
                IM_COL32(15, 26, 29, 255),
            });
        case ThemeName::GildedInk:
            return MakeSchemeTheme(Scheme
            {
                IM_COL32(9, 11, 19, 255), IM_COL32(15, 19, 32, 255), IM_COL32(24, 29, 45, 255),
                IM_COL32(29, 35, 54, 255), IM_COL32(39, 47, 70, 255), IM_COL32(51, 60, 86, 255),
                IM_COL32(94, 101, 128, 255), IM_COL32(234, 230, 220, 255), IM_COL32(145, 143, 163, 255),
                IM_COL32(118, 117, 137, 255), IM_COL32(217, 180, 106, 255), IM_COL32(232, 200, 134, 255),
                IM_COL32(28, 20, 5, 255),
            });
        case ThemeName::Slate:
        case ThemeName::Invalid:
            break;
        }

        return MakeEditorTheme();
    }

    std::string_view ToString(ThemeName name) noexcept
    {
        switch (name)
        {
        case ThemeName::Slate:
            return "Slate";
        case ThemeName::DeepSpace:
            return "Deep space";
        case ThemeName::Fjord:
            return "Fjord";
        case ThemeName::GildedInk:
            return "Gilded ink";
        case ThemeName::Invalid:
            break;
        }

        return "Invalid";
    }

    std::optional<ThemeName> ParseThemeName(std::string_view text) noexcept
    {
        if (text == "slate")
        {
            return ThemeName::Slate;
        }

        if (text == "deep-space")
        {
            return ThemeName::DeepSpace;
        }

        if (text == "fjord")
        {
            return ThemeName::Fjord;
        }

        if (text == "gilded-ink")
        {
            return ThemeName::GildedInk;
        }

        return std::nullopt;
    }

    uint32_t WithAlpha(uint32_t color, float alpha_scale) noexcept
    {
        const float alpha = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFFu) * alpha_scale;
        const uint32_t alphaByte = static_cast<uint32_t>(std::clamp(alpha, 0.0f, 255.0f));
        return (color & ~IM_COL32_A_MASK) | (alphaByte << IM_COL32_A_SHIFT);
    }

    void ApplyImGuiTheme(const UiTheme& theme) noexcept
    {
        if (ImGui::GetCurrentContext() == nullptr)
        {
            return;
        }

        // the editor's one input behavior: a click and release on a drag field types a value
        ImGui::GetIO().ConfigDragClickToInputText = true;

        constexpr float k_FramePaddingY = 5.0f;
        constexpr float k_CellPaddingY = 3.0f;
        constexpr float k_ScrollbarSize = 4.0f;
        constexpr float k_GrabMinSize = 12.0f;
        constexpr float k_PopupBorderSize = 1.0f;
        constexpr float k_SelectionAlpha = 0.3f;

        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowPadding = ImVec2{ Px(theme.Spacing.Space4), Px(theme.Spacing.Space4) };
        style.FramePadding = ImVec2{ Px(theme.Spacing.Space2), Px(k_FramePaddingY) };
        style.ItemSpacing = ImVec2{ Px(theme.Spacing.Space2), Px(theme.Spacing.Space1) };
        style.ItemInnerSpacing = ImVec2{ Px(theme.Spacing.Space2), Px(theme.Spacing.Space1) };
        style.CellPadding = ImVec2{ Px(theme.Spacing.Space2), Px(k_CellPaddingY) };
        style.ScrollbarSize = Px(k_ScrollbarSize);
        // a 2 px grab inside the 4 px bar; the default padding of 2 leaves it 0 px wide, which 1.93 does not draw
        style.ScrollbarPadding = Px(1.0f);
        style.GrabMinSize = Px(k_GrabMinSize);

        style.WindowRounding = 0.0f;
        style.ChildRounding = 0.0f;
        style.FrameRounding = Px(theme.Spacing.Radius);
        style.PopupRounding = Px(theme.Spacing.Radius);
        style.ScrollbarRounding = Px(theme.Spacing.Radius);
        style.GrabRounding = Px(theme.Spacing.Radius);
        style.WindowBorderSize = 0.0f;
        style.FrameBorderSize = 0.0f;
        style.PopupBorderSize = k_PopupBorderSize;
        style.WindowMenuButtonPosition = ImGuiDir_None;

        ImVec4* colors = style.Colors;
        colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(theme.Colors.TextValue);
        colors[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(theme.Colors.TextHint);
        colors[ImGuiCol_TextSelectedBg] =
            ImGui::ColorConvertU32ToFloat4(WithAlpha(theme.Colors.Accent, k_SelectionAlpha));
        // docked panels are opaque; the scene shows through the dockspace's central node only
        colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Surface);
        colors[ImGuiCol_ChildBg] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_PopupBg] = ImGui::ColorConvertU32ToFloat4(theme.Colors.SurfaceRaised);
        colors[ImGuiCol_Border] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineWeak);
        colors[ImGuiCol_FrameBg] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldRest);
        colors[ImGuiCol_BorderShadow] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_FrameBgHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldHover);
        colors[ImGuiCol_FrameBgActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldActive);
        colors[ImGuiCol_Button] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldRest);
        colors[ImGuiCol_ButtonHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldHover);
        colors[ImGuiCol_ButtonActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldActive);
        colors[ImGuiCol_Header] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldRest);
        colors[ImGuiCol_HeaderHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldHover);
        colors[ImGuiCol_HeaderActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldActive);
        colors[ImGuiCol_CheckMark] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);
        colors[ImGuiCol_SliderGrab] = ImGui::ColorConvertU32ToFloat4(theme.Colors.TextValue);
        colors[ImGuiCol_SliderGrabActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);
        colors[ImGuiCol_ScrollbarBg] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_ScrollbarGrab] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineStrong);
        colors[ImGuiCol_ScrollbarGrabHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.TextLabel);
        colors[ImGuiCol_ScrollbarGrabActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);
        colors[ImGuiCol_Separator] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Chrome);
        colors[ImGuiCol_TableHeaderBg] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_TableBorderStrong] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineStrong);
        colors[ImGuiCol_TableBorderLight] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineWeak);
        colors[ImGuiCol_TableRowBg] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_TableRowBgAlt] = ImVec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        colors[ImGuiCol_ResizeGrip] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineWeak);
        colors[ImGuiCol_ResizeGripHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineStrong);
        colors[ImGuiCol_ResizeGripActive] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);
        colors[ImGuiCol_NavCursor] = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);

        // tabs: chrome strip darker than panels; selected tab matches panel with a thin accent overline
        const ImVec4 clear{ 0.0f, 0.0f, 0.0f, 0.0f };
        const ImVec4 chrome = ImGui::ColorConvertU32ToFloat4(theme.Colors.Chrome);
        const ImVec4 surface = ImGui::ColorConvertU32ToFloat4(theme.Colors.Surface);
        const ImVec4 accent = ImGui::ColorConvertU32ToFloat4(theme.Colors.Accent);
        colors[ImGuiCol_TitleBg] = chrome;
        colors[ImGuiCol_TitleBgActive] = chrome;
        colors[ImGuiCol_TitleBgCollapsed] = chrome;
        colors[ImGuiCol_MenuBarBg] = chrome;
        colors[ImGuiCol_Tab] = clear;
        colors[ImGuiCol_TabHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.FieldHover);
        colors[ImGuiCol_TabSelected] = surface;
        colors[ImGuiCol_TabSelectedOverline] = accent;
        colors[ImGuiCol_TabDimmed] = clear;
        colors[ImGuiCol_TabDimmedSelected] = surface;
        colors[ImGuiCol_TabDimmedSelectedOverline] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineStrong);
        colors[ImGuiCol_DockingPreview] = ImGui::ColorConvertU32ToFloat4(WithAlpha(theme.Colors.Accent, 0.35f));
        colors[ImGuiCol_DockingEmptyBg] = clear;
        colors[ImGuiCol_SeparatorHovered] = ImGui::ColorConvertU32ToFloat4(theme.Colors.LineStrong);
        colors[ImGuiCol_SeparatorActive] = accent;
        style.TabRounding = Px(theme.Spacing.Radius);
        style.TabBarBorderSize = 1.0f;
        style.TabBarOverlineSize = Px(1.0f);
        style.DockingSeparatorSize = Px(2.0f);
    }

    float RoleSize(TextRole role) noexcept
    {
        switch (role)
        {
        case TextRole::Hero:
            return 56.0f;
        case TextRole::HeroNarrow:
            return 40.0f;
        case TextRole::Title:
            return 19.0f;
        case TextRole::Body:
            return 15.0f;
        case TextRole::Row:
            return 13.5f;
        case TextRole::Caption:
        case TextRole::Log:
        case TextRole::Note:
            return 12.5f;
        case TextRole::Unit:
            return 12.0f;
        case TextRole::Invalid:
            break;
        }

        return 15.0f;
    }

    ResolvedFont ResolveFont(TextRole role) noexcept
    {
        const Frame& frame = CurrentFrame();
        const float size = RoleSize(role) * frame.DpiScale;

        if (frame.Fonts == nullptr)
        {
            // null keeps the current face; ImGui still applies the size
            return ResolvedFont{ nullptr, size };
        }

        const ImGuiFontSet& fonts = *frame.Fonts;

        switch (role)
        {
        case TextRole::Hero:
        case TextRole::HeroNarrow:
            return ResolvedFont{ fonts.Hero, size };
        case TextRole::Title:
        case TextRole::Note:
            return ResolvedFont{ fonts.Light, size };
        case TextRole::Caption:
            return ResolvedFont{ fonts.Caption, size };
        case TextRole::Body:
        case TextRole::Row:
        case TextRole::Unit:
        case TextRole::Log:
        case TextRole::Invalid:
            break;
        }

        return ResolvedFont{ fonts.Regular, size };
    }
}

namespace
{
    dd::ui::UiTheme MakeSchemeTheme(const Scheme& scheme) noexcept
    {
        dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
        theme.Colors.Chrome = scheme.Chrome;
        theme.Colors.Surface = scheme.Surface;
        theme.Colors.SurfaceRaised = scheme.Raised;
        theme.Colors.FieldRest = scheme.Field;
        theme.Colors.FieldHover = scheme.FieldHover;
        theme.Colors.FieldActive = scheme.FieldActive;
        theme.Colors.FieldEdge = scheme.FieldEdge;
        theme.Colors.TextValue = scheme.Text;
        theme.Colors.TextLabel = scheme.Label;
        theme.Colors.TextHint = scheme.Hint;
        theme.Colors.Accent = scheme.Accent;
        theme.Colors.AccentHover = scheme.AccentHover;
        theme.Colors.OnAccent = scheme.OnAccent;
        theme.Colors.Backdrop = scheme.Surface;
        return theme;
    }
}
