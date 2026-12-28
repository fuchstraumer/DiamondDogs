#include "WebInputTranslation.hpp"
#include "InputTypes.hpp"
#include <cstdint>
#include <optional>
#include <string_view>

namespace
{
    constexpr float k_PixelsPerWheelNotch = 100.0f;
    constexpr float k_LinesPerWheelNotch = 3.0f;
    constexpr float k_WheelNotchesPerPage = 3.0f;

    constexpr uint32_t k_DomModShift = 1u << 0u;
    constexpr uint32_t k_DomModControl = 1u << 1u;
    constexpr uint32_t k_DomModAlt = 1u << 2u;
    constexpr uint32_t k_DomModSuper = 1u << 3u;
    constexpr uint32_t k_DomModCapsLock = 1u << 4u;
    constexpr uint32_t k_DomModNumLock = 1u << 5u;
}

namespace web_platform
{
    input::ControlId ControlFromDomCode(std::string_view code) noexcept
    {
        if (code == "OSLeft")
        {
            return input::ControlId::MetaLeft;
        }

        if (code == "OSRight")
        {
            return input::ControlId::MetaRight;
        }

        if (code == "NumpadReturn")
        {
            return input::ControlId::NumpadEnter;
        }

        const std::optional<input::ControlId> parsed = input::ParseControlId(code);

        if (!parsed)
        {
            return input::ControlId::Invalid;
        }

        return *parsed;
    }

    input::ControlId ControlFromDomMouseButton(int32_t dom_button) noexcept
    {
        switch (dom_button)
        {
        case 0:
            return input::ControlId::MouseLeft;
        case 1:
            return input::ControlId::MouseMiddle;
        case 2:
            return input::ControlId::MouseRight;
        case 3:
            return input::ControlId::MouseBack;
        case 4:
            return input::ControlId::MouseForward;
        default:
            return input::ControlId::Invalid;
        }
    }

    float WheelNotchesFromDom(float delta, DomWheelDeltaMode mode, bool invert_sign) noexcept
    {
        float notches = 0.0f;

        switch (mode)
        {
        case DomWheelDeltaMode::Pixel:
            notches = delta / k_PixelsPerWheelNotch;
            break;
        case DomWheelDeltaMode::Line:
            notches = delta / k_LinesPerWheelNotch;
            break;
        case DomWheelDeltaMode::Page:
            notches = delta * k_WheelNotchesPerPage;
            break;
        case DomWheelDeltaMode::Invalid:
        default:
            return 0.0f;
        }

        if (invert_sign)
        {
            notches = -notches;
        }

        return notches;
    }

    input::DeviceKind DeviceFromDomPointerType(std::string_view pointer_type) noexcept
    {
        if (pointer_type == "mouse")
        {
            return input::DeviceKind::Mouse;
        }

        if (pointer_type == "touch")
        {
            return input::DeviceKind::Touch;
        }

        if (pointer_type == "pen")
        {
            return input::DeviceKind::Pen;
        }

        return input::DeviceKind::Invalid;
    }

    input::ModifierFlags ModifiersFromDomMask(uint32_t mask) noexcept
    {
        input::ModifierFlags flags = input::ModifierFlags::Invalid;

        if ((mask & k_DomModShift) != 0u)
        {
            flags |= input::ModifierFlags::Shift;
        }

        if ((mask & k_DomModControl) != 0u)
        {
            flags |= input::ModifierFlags::Control;
        }

        if ((mask & k_DomModAlt) != 0u)
        {
            flags |= input::ModifierFlags::Alt;
        }

        if ((mask & k_DomModSuper) != 0u)
        {
            flags |= input::ModifierFlags::Super;
        }

        if ((mask & k_DomModCapsLock) != 0u)
        {
            flags |= input::ModifierFlags::CapsLock;
        }

        if ((mask & k_DomModNumLock) != 0u)
        {
            flags |= input::ModifierFlags::NumLock;
        }

        return flags;
    }

    bool ShouldPreventDefaultForControl(input::ControlId control, input::ModifierFlags mods) noexcept
    {
        // allow browser shortcuts such as Ctrl+R, Ctrl+W, and Cmd+T
        const input::ModifierFlags shortcutMods = input::ModifierFlags::Control | input::ModifierFlags::Super;

        if (input::Any(mods & shortcutMods))
        {
            return false;
        }

        switch (control)
        {
        case input::ControlId::Space:
        case input::ControlId::ArrowUp:
        case input::ControlId::ArrowDown:
        case input::ControlId::ArrowLeft:
        case input::ControlId::ArrowRight:
        case input::ControlId::PageUp:
        case input::ControlId::PageDown:
        case input::ControlId::Tab:
        case input::ControlId::Backspace:
        case input::ControlId::F1:
        case input::ControlId::F2:
        case input::ControlId::F3:
        case input::ControlId::F4:
        case input::ControlId::F5:
        case input::ControlId::F6:
        case input::ControlId::F7:
        case input::ControlId::F8:
        case input::ControlId::F9:
        case input::ControlId::F10:
        case input::ControlId::F11:
        case input::ControlId::F12:
            return true;
        default:
            return false;
        }
    }
}
