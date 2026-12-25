#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
#include "UiTheme.hpp"
#include <cstdint>
#include <span>
#include <string_view>

namespace dd::ui
{
    struct SliderParams
    {
        const char* Id{ nullptr };
        std::string_view Label{};
        std::string_view Hint{};
        std::string_view ValueText{};
        std::string_view UnitText{};
        float Min{ 0.0f };
        float Max{ 1.0f };
        bool Logarithmic{ false };
    };

    /** @brief A numeric value field with a relative drag: drag to change the value by an offset, click and
     *  release without a move to type a value (io.ConfigDragClickToInputText). Edits a double, so Float64 fields
     *  keep their precision. */
    struct LitDragParams
    {
        const char* Id{ nullptr };
        // "%.Nf" with N from 0 to 6. Any other format shows four significant digits
        std::string_view Format{};
        std::string_view Unit{};
        // right-aligned in the field, in the hint color: a derived value, for example "8.2 m/s"
        std::string_view Secondary{};
        // the fill and thumb color. 0 means neutral white
        uint32_t Tint{ 0u };
        double Min{ 0.0 };
        double Max{ 0.0 };
        bool HasBounds{ false };
        bool Logarithmic{ false };
        // the value change for one pixel of drag. 0 means the range over twice the field width
        double Speed{ 0.0 };
    };

    [[nodiscard]] bool DrawLitDrag(const LitDragParams& params,
                                   double* value);

    /** @brief A section heading that folds: small caps, a hairline and an arrow. Keeps its state in ImGui's
     *  storage. Returns true while the section is open. */
    [[nodiscard]] bool DrawSectionFold(std::string_view label,
                                       bool default_open);

    void DrawWarning(std::string_view text);

    void DrawSectionHeader(std::string_view label);

    void DrawKeyValue(std::string_view label,
                      std::string_view value,
                      std::string_view unit);

    void DrawNote(std::string_view text);

    [[nodiscard]] bool DrawTelemetryToggle(const char* id,
                                           std::string_view label,
                                           std::string_view state_off,
                                           std::string_view state_on,
                                           bool* value);

    [[nodiscard]] bool DrawSegmentedSelector(const char* id,
                                             std::span<const std::string_view> options,
                                             int32_t& selected,
                                             int32_t columns);

    [[nodiscard]] bool DrawArtistSlider(const SliderParams& params,
                                        float* value);

    [[nodiscard]] bool DrawAngleSlider(const SliderParams& params,
                                       float* degrees);
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
