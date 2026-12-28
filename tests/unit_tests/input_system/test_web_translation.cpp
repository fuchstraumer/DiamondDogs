#include "WebInputTranslation.hpp"
#include "InputTypes.hpp"
#include <gtest/gtest.h>
#include <cstdint>

TEST(WebInputTranslation, ControlFromDomCodeMapsStandardKeysAndAliases)
{
    EXPECT_EQ(web_platform::ControlFromDomCode("KeyW"), input::ControlId::KeyW);
    EXPECT_EQ(web_platform::ControlFromDomCode("ArrowLeft"), input::ControlId::ArrowLeft);
    EXPECT_EQ(web_platform::ControlFromDomCode("OSLeft"), input::ControlId::MetaLeft);
    EXPECT_EQ(web_platform::ControlFromDomCode("OSRight"), input::ControlId::MetaRight);
    EXPECT_EQ(web_platform::ControlFromDomCode("NumpadReturn"), input::ControlId::NumpadEnter);
    EXPECT_EQ(web_platform::ControlFromDomCode("UnknownCode"), input::ControlId::Invalid);
    EXPECT_EQ(web_platform::ControlFromDomCode(""), input::ControlId::Invalid);
}

TEST(WebInputTranslation, ControlFromDomMouseButtonMapsFiveButtons)
{
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(0), input::ControlId::MouseLeft);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(1), input::ControlId::MouseMiddle);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(2), input::ControlId::MouseRight);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(3), input::ControlId::MouseBack);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(4), input::ControlId::MouseForward);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(-1), input::ControlId::Invalid);
    EXPECT_EQ(web_platform::ControlFromDomMouseButton(5), input::ControlId::Invalid);
}

TEST(WebInputTranslation, WheelNotchesFromDomScalesModesAndInvertsSign)
{
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(100.0f, web_platform::DomWheelDeltaMode::Pixel, false),
        1.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(100.0f, web_platform::DomWheelDeltaMode::Pixel, true),
        -1.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(3.0f, web_platform::DomWheelDeltaMode::Line, false),
        1.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(3.0f, web_platform::DomWheelDeltaMode::Line, true),
        -1.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(2.0f, web_platform::DomWheelDeltaMode::Page, false),
        6.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(2.0f, web_platform::DomWheelDeltaMode::Page, true),
        -6.0f);
    EXPECT_FLOAT_EQ(
        web_platform::WheelNotchesFromDom(100.0f, web_platform::DomWheelDeltaMode::Invalid, false),
        0.0f);
}

TEST(WebInputTranslation, DeviceFromDomPointerTypeMapsKnownTypes)
{
    EXPECT_EQ(web_platform::DeviceFromDomPointerType("mouse"), input::DeviceKind::Mouse);
    EXPECT_EQ(web_platform::DeviceFromDomPointerType("touch"), input::DeviceKind::Touch);
    EXPECT_EQ(web_platform::DeviceFromDomPointerType("pen"), input::DeviceKind::Pen);
    EXPECT_EQ(web_platform::DeviceFromDomPointerType("stylus"), input::DeviceKind::Invalid);
    EXPECT_EQ(web_platform::DeviceFromDomPointerType(""), input::DeviceKind::Invalid);
}

TEST(WebInputTranslation, ModifiersFromDomMaskMapsAllSixBits)
{
    EXPECT_EQ(web_platform::ModifiersFromDomMask(0u), input::ModifierFlags::Invalid);

    const uint32_t allBits = (1u << 0u) | (1u << 1u) | (1u << 2u) | (1u << 3u) | (1u << 4u) | (1u << 5u);
    const input::ModifierFlags flags = web_platform::ModifiersFromDomMask(allBits);

    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::Shift));
    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::Control));
    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::Alt));
    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::Super));
    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::CapsLock));
    EXPECT_TRUE(input::Any(flags & input::ModifierFlags::NumLock));
}

TEST(WebInputTranslation, ShouldPreventDefaultForControlRespectsBrowserShortcuts)
{
    const input::ModifierFlags none = input::ModifierFlags::Invalid;

    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::Space, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::ArrowUp, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::ArrowDown, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::ArrowLeft, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::ArrowRight, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::PageUp, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::PageDown, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::Tab, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::Backspace, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::F1, none));
    EXPECT_TRUE(web_platform::ShouldPreventDefaultForControl(input::ControlId::F12, none));
    EXPECT_FALSE(web_platform::ShouldPreventDefaultForControl(input::ControlId::KeyW, none));

    EXPECT_FALSE(web_platform::ShouldPreventDefaultForControl(
        input::ControlId::Space,
        input::ModifierFlags::Control));
    EXPECT_FALSE(web_platform::ShouldPreventDefaultForControl(
        input::ControlId::F5,
        input::ModifierFlags::Super));
}
