#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_THEME_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_THEME_HPP
#include <cstdint>
#include <optional>
#include <string_view>

struct ImFont;

namespace dd::ui
{
    /** @brief The type roles. Each role is one face and one size; emphasis is color and fill, not weight */
    enum class TextRole : uint8_t
    {
        Invalid = 0,
        /** @brief Saira Tab Medium, 56 px: hero numbers only */
        Hero,
        /** @brief Saira Tab Medium, 40 px: hero numbers in a narrow docked panel */
        HeroNarrow,
        /** @brief Light, 19 px */
        Title,
        /** @brief Regular, 15 px */
        Body,
        /** @brief Regular, 13.5 px: the label and the value of a row */
        Row,
        /** @brief Regular, 12.5 px, capitals, +6 % tracking */
        Caption,
        /** @brief Regular, 12 px, in the hint color */
        Unit,
        /** @brief Regular, 12.5 px: the output log */
        Log,
        /** @brief Light, 12.5 px, in the hint color: help text */
        Note,
    };

    /** @brief A color scheme of the editor */
    enum class ThemeName : int32_t
    {
        Invalid = 0,
        /** @brief Neutral grey-blue with a cyan accent */
        Slate,
        /** @brief Navy black with an ice accent */
        DeepSpace,
        /** @brief Cool neutral grey with a glacial accent */
        Fjord,
        /** @brief Ink blue with a gold accent */
        GildedInk,
    };

    struct UiColors
    {
        /** @brief Tab strip, dock gaps, menu bar, and map backdrop */
        uint32_t Chrome{ 0u };
        uint32_t Surface{ 0u };
        /** @brief Popups, tooltips, and combo lists */
        uint32_t SurfaceRaised{ 0u };
        uint32_t FieldRest{ 0u };
        uint32_t FieldHover{ 0u };
        uint32_t FieldActive{ 0u };
        /** @brief Neutral fill left of the thumb inside bounded value fields */
        uint32_t FieldFill{ 0u };
        /** @brief Bottom hairline of a value field at rest, and the slider track */
        uint32_t FieldEdge{ 0u };
        uint32_t TextValue{ 0u };
        uint32_t TextLabel{ 0u };
        uint32_t TextHint{ 0u };
        uint32_t LineWeak{ 0u };
        uint32_t LineStrong{ 0u };
        uint32_t Accent{ 0u };
        uint32_t AccentHover{ 0u };
        /** @brief Text drawn over Accent fills */
        uint32_t OnAccent{ 0u };
        uint32_t Warning{ 0u };
        /** @brief Behind the 3D scene */
        uint32_t Backdrop{ 0u };
    };

    struct UiSpacing
    {
        float Space1{ 4.0f };
        float Space2{ 8.0f };
        float Space3{ 12.0f };
        float Space4{ 16.0f };
        float PanelMargin{ 16.0f };
        float LabelColumnWidth{ 150.0f };
        // the Inspector's label column: this fraction of the row, clamped to the minimum and maximum
        float LabelColumnFraction{ 0.38f };
        float LabelColumnMin{ 96.0f };
        float LabelColumnMax{ 190.0f };
        float SliderRowHeight{ 34.0f };
        float OptionHeight{ 28.0f };
        float KeyValueHeight{ 22.0f };
        float Radius{ 4.0f };
        float ControlHeight{ 26.0f };
        float SectionGap{ 16.0f };
    };

    struct UiTheme
    {
        UiColors Colors{};
        UiSpacing Spacing{};
    };

    struct ResolvedFont
    {
        ImFont* Font{ nullptr };
        float Size{ 0.0f };
    };

    /** @brief The editor tokens (sRGB, 8 bits a channel), as constants */
    [[nodiscard]] UiTheme MakeEditorTheme() noexcept;
    /** @brief The tokens of a scheme. Slate and Invalid give MakeEditorTheme() */
    [[nodiscard]] UiTheme MakeEditorTheme(ThemeName name) noexcept;
    /** @brief The text for a menu, for example "Gilded ink" */
    [[nodiscard]] std::string_view ToString(ThemeName name) noexcept;
    /** @brief Reads a command line value: slate, deep-space, fjord or gilded-ink */
    [[nodiscard]] std::optional<ThemeName> ParseThemeName(std::string_view text) noexcept;
    [[nodiscard]] uint32_t WithAlpha(uint32_t color, float alpha_scale) noexcept;
    /** @brief The only code that writes ImGuiStyle. Call once per ImGui frame, before any window */
    void ApplyImGuiTheme(const UiTheme& theme) noexcept;
    /** @brief The size of a role in pixels at a DPI scale of 1 */
    [[nodiscard]] float RoleSize(TextRole role) noexcept;
    /** @brief The face and the scaled size of a role, from the current frame's fonts */
    [[nodiscard]] ResolvedFont ResolveFont(TextRole role) noexcept;
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_THEME_HPP
