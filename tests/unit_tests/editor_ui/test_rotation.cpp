#include "Rotation.hpp"
#include "UiTheme.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstddef>

namespace
{
    // a quaternion and its negative are one rotation
    void ExpectSameRotation(const std::array<double, 4>& a, const std::array<double, 4>& b)
    {
        double dot = 0.0;

        for (size_t index = 0; index < a.size(); ++index)
        {
            dot += a[index] * b[index];
        }

        EXPECT_NEAR(std::abs(dot), 1.0, 1e-6);
    }
}

TEST(RotationTests, AnglesSurviveTheQuaternion)
{
    const std::array<double, 3> angles{ 20.0, -135.0, 60.0 };
    const std::array<double, 3> back =
        dd::ui::EulerDegreesFromQuaternion(dd::ui::QuaternionFromEulerDegrees(angles));

    for (size_t axis = 0; axis < angles.size(); ++axis)
    {
        EXPECT_NEAR(back[axis], angles[axis], 1e-9);
    }
}

TEST(RotationTests, EveryRotationSurvivesTheAnglesPolesIncluded)
{
    for (double pitch = -90.0; pitch <= 90.0; pitch += 22.5)
    {
        for (double yaw = -180.0; yaw <= 180.0; yaw += 45.0)
        {
            for (double roll = -180.0; roll <= 180.0; roll += 45.0)
            {
                const std::array<double, 4> rotation = dd::ui::QuaternionFromEulerDegrees({ pitch, yaw, roll });
                EXPECT_GE(rotation[3], 0.0);
                ExpectSameRotation(rotation,
                                   dd::ui::QuaternionFromEulerDegrees(dd::ui::EulerDegreesFromQuaternion(rotation)));
            }
        }
    }
}

TEST(RotationTests, YawTurnsAboutY)
{
    const std::array<double, 4> rotation = dd::ui::QuaternionFromEulerDegrees({ 0.0, 90.0, 0.0 });
    EXPECT_NEAR(rotation[1], std::sqrt(0.5), 1e-9);
    EXPECT_NEAR(rotation[3], std::sqrt(0.5), 1e-9);
}

TEST(ThemeNameTests, CommandLineValuesName4Schemes)
{
    EXPECT_EQ(dd::ui::ParseThemeName("slate"), dd::ui::ThemeName::Slate);
    EXPECT_EQ(dd::ui::ParseThemeName("deep-space"), dd::ui::ThemeName::DeepSpace);
    EXPECT_EQ(dd::ui::ParseThemeName("fjord"), dd::ui::ThemeName::Fjord);
    EXPECT_EQ(dd::ui::ParseThemeName("gilded-ink"), dd::ui::ThemeName::GildedInk);
    EXPECT_FALSE(dd::ui::ParseThemeName("neon").has_value());
    EXPECT_EQ(dd::ui::MakeEditorTheme(dd::ui::ThemeName::Slate).Colors.Accent,
              dd::ui::MakeEditorTheme().Colors.Accent);
    EXPECT_NE(dd::ui::MakeEditorTheme(dd::ui::ThemeName::GildedInk).Colors.Accent,
              dd::ui::MakeEditorTheme().Colors.Accent);
}
