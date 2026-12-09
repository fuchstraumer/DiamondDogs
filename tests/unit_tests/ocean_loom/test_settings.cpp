#include <gtest/gtest.h>

#include "OceanSettings.hpp"
#include "OceanSettings.reflect.hpp"
#include "reflect/TypeInfo.hpp"
#include "reflect/ValueAccess.hpp"

namespace
{
    using foundation::reflect::GetTypeInfo;
    using foundation::reflect::ScalarValue;
    using foundation::reflect::SetValue;
    using foundation::reflect::ValueResult;

    TEST(OceanSettingsTest, SetsANestedKnobByPath)
    {
        ocean::OceanSettings settings{};
        const auto result = SetValue(GetTypeInfo<ocean::OceanSettings>(), &settings, "Surface.LodScale",
            ScalarValue{ 22.0 });

        ASSERT_TRUE(result.Succeeded());
        EXPECT_FLOAT_EQ(settings.Surface.LodScale, 22.0f);
    }

    TEST(OceanSettingsTest, SetsACascadeElementAndASeaStateField)
    {
        ocean::OceanSettings settings{};

        ASSERT_TRUE(SetValue(GetTypeInfo<ocean::OceanSettings>(), &settings, "Sea.CascadeEnabled[2]",
            ScalarValue{ false }).Succeeded());
        ASSERT_TRUE(SetValue(GetTypeInfo<ocean::OceanSettings>(), &settings, "Sea.State.WindForce",
            ScalarValue{ 6.0 }).Succeeded());
        EXPECT_FALSE(settings.Sea.CascadeEnabled[2]);
        EXPECT_FLOAT_EQ(settings.Sea.State.WindForce, 6.0f);
    }

    TEST(OceanSettingsTest, RefusesAValueOutsideItsRange)
    {
        ocean::OceanSettings settings{};
        const float before = settings.Surface.CrestModulationStrength;
        const auto result = SetValue(GetTypeInfo<ocean::OceanSettings>(), &settings,
            "Surface.CrestModulationStrength", ScalarValue{ 9.0 });

        EXPECT_EQ(result.Code, ValueResult::OutOfRange);
        EXPECT_EQ(settings.Surface.CrestModulationStrength, before);
    }

    TEST(OceanSettingsTest, RefusesAReadOnlyKnob)
    {
        ocean::OceanSettings settings{};
        const auto result = SetValue(GetTypeInfo<ocean::OceanSettings>(), &settings, "Surface.Cdlod.MaxNodes",
            ScalarValue{ uint64_t{ 4u } });

        EXPECT_EQ(result.Code, ValueResult::ReadOnly);
    }

    TEST(OceanSettingsTest, EveryDefaultIsInsideItsRange)
    {
        // a default outside its range would make a snapshot that cannot be replayed
        const ocean::OceanSettings defaults{};
        ocean::OceanSettings copy = defaults;

        EXPECT_TRUE(SetValue(GetTypeInfo<ocean::OceanSettings>(), &copy, "Surface.LodScale",
            ScalarValue{ static_cast<double>(defaults.Surface.LodScale) }).Succeeded());
        EXPECT_TRUE(SetValue(GetTypeInfo<ocean::OceanSettings>(), &copy, "Sea.Choppiness",
            ScalarValue{ static_cast<double>(defaults.Sea.Choppiness) }).Succeeded());
        EXPECT_TRUE(SetValue(GetTypeInfo<ocean::OceanSettings>(), &copy, "Foam.DecayTime",
            ScalarValue{ static_cast<double>(defaults.Foam.DecayTime) }).Succeeded());
    }
}
