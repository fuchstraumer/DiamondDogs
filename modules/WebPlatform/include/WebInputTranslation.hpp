#pragma once
#ifndef DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_TRANSLATION_HPP
#define DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_TRANSLATION_HPP
#include "InputTypes.hpp"
#include <cstdint>
#include <string_view>

namespace web_platform
{
    enum class DomWheelDeltaMode : uint8_t
    {
        Invalid = 0,
        Pixel = 1,
        Line = 2,
        Page = 3,
    };

    /** @brief Maps a DOM KeyboardEvent.code string to an input::ControlId, including browser aliases. */
    [[nodiscard]] input::ControlId ControlFromDomCode(std::string_view code) noexcept;

    /** @brief Maps a DOM MouseEvent.button index to an input::ControlId. */
    [[nodiscard]] input::ControlId ControlFromDomMouseButton(int32_t dom_button) noexcept;

    /** @brief Converts a DOM wheel delta value into InputSystem wheel notches. */
    [[nodiscard]] float WheelNotchesFromDom(float delta, DomWheelDeltaMode mode, bool invert_sign) noexcept;

    /** @brief Maps a DOM PointerEvent.pointerType string to an input::DeviceKind. */
    [[nodiscard]] input::DeviceKind DeviceFromDomPointerType(std::string_view pointer_type) noexcept;

    /** @brief Converts a packed DOM modifier bitmask into input::ModifierFlags. */
    [[nodiscard]] input::ModifierFlags ModifiersFromDomMask(uint32_t mask) noexcept;

    /** @brief Returns true when the browser default action for a key should be suppressed. */
    [[nodiscard]] bool ShouldPreventDefaultForControl(input::ControlId control, input::ModifierFlags mods) noexcept;
}

#endif // !DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_TRANSLATION_HPP
