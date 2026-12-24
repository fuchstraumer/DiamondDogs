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
