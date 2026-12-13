#include "CaptureImport.hpp"
#include "ViewOptions.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    // An order-1 capture (48 cells) with three frames, written to a temporary folder
    class FakeCapture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            dir = std::filesystem::temp_directory_path() / "planet_view_tests" /
                  ::testing::UnitTest::GetInstance()->current_test_info()->name();
            std::filesystem::remove_all(dir);
            std::filesystem::create_directories(dir);

            std::vector<float> thickness(3u * k_Cells);

            for (uint32_t frame = 0u; frame < 3u; ++frame)
            {
                for (uint32_t cell = 0u; cell < k_Cells; ++cell)
                {
                    // even cells ocean (T = 0), odd cells land at T = 40 + frame km
                    thickness[(frame * k_Cells) + cell] = (cell % 2u == 0u) ? 0.0f : 40.0f + static_cast<float>(frame);
                }
            }

            std::ofstream frames(dir / "T_frames.f32", std::ios::binary);
            frames.write(reinterpret_cast<const char*>(thickness.data()),
                         static_cast<std::streamsize>(thickness.size() * sizeof(float)));
        }

        void WriteIndex(bool withLaw)
        {
            std::ofstream index(dir / "raw_frames.json");
            index << "{\n  \"order\": 1,\n  \"cells\": 48,\n";

            if (withLaw)
            {
                index << "  \"elevation\": { \"t0_km\": 30.0, \"elev_per_t\": 0.5, \"ocean_floor_km\": -3.0, "
                         "\"land_eps_km\": 0.5 },\n";
            }

            index << "  \"frames\": [\n"
                     "    { \"t_my\": 10.0, \"sea_level_km\": 0.0 },\n"
                     "    { \"t_my\": 11.0, \"sea_level_km\": -0.5 },\n"
                     "    { \"t_my\": 12.5, \"sea_level_km\": 0.25 }\n"
                     "  ]\n}\n";
        }

        static constexpr uint32_t k_Cells = 48u;
        std::filesystem::path dir;
    };
}

TEST_F(FakeCapture, ReadsIndexAndLaw)
{
    WriteIndex(true);
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value()) << index.error();
    EXPECT_EQ(index->Order, 1u);
    EXPECT_EQ(index->Frames.size(), 3u);
    EXPECT_TRUE(index->LawFromCapture);
    EXPECT_DOUBLE_EQ(index->Law.T0Km, 30.0);
}

TEST_F(FakeCapture, MissingLawUsesV1)
{
    WriteIndex(false);
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value()) << index.error();
    EXPECT_FALSE(index->LawFromCapture);
    EXPECT_DOUBLE_EQ(index->Law.T0Km, planet_view::k_ContinuumV1ElevationLaw.T0Km);
}

TEST_F(FakeCapture, PicksNearestFrame)
{
    WriteIndex(true);
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value());
    EXPECT_EQ(planet_view::PickFrame(*index, 10.0).value(), 0u);
    EXPECT_EQ(planet_view::PickFrame(*index, 10.5).value(), 0u);
    EXPECT_EQ(planet_view::PickFrame(*index, 10.6).value(), 1u);
    EXPECT_EQ(planet_view::PickFrame(*index, 12.5).value(), 2u);

    const auto outside = planet_view::PickFrame(*index, 13.0);
    ASSERT_FALSE(outside.has_value());
    EXPECT_NE(outside.error().find("10.0000, 11.0000, 12.5000"), std::string::npos) << outside.error();
}

TEST_F(FakeCapture, ImportsElevation)
{
    WriteIndex(true);
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value());
    const auto field = planet_view::ImportHeightField(*index, 1u);
    ASSERT_TRUE(field.has_value()) << field.error();
    ASSERT_EQ(field->Elevation_m.size(), 48u);

    // frame 1: land T = 41 -> (41 - 30) * 0.5 = 5.5 km; ocean -3 km; sea level -0.5 km
    EXPECT_FLOAT_EQ(field->Elevation_m[1], 6000.0f);
    EXPECT_FLOAT_EQ(field->Elevation_m[0], -2500.0f);
}

TEST_F(FakeCapture, RejectsShortFrameFile)
{
    WriteIndex(true);
    std::filesystem::resize_file(dir / "T_frames.f32", 100u);
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value());
    EXPECT_FALSE(planet_view::ImportHeightField(*index, 0u).has_value());
}

TEST(ViewOptions, ParsesAndRejects)
{
    const std::array<std::string_view, 2> good{ "--capture=C:/captures/run", "--time-my=81.5" };
    const auto options = planet_view::ParseViewOptions(good);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->CaptureDir, std::filesystem::path("C:/captures/run"));
    EXPECT_DOUBLE_EQ(options->TimeMy, 81.5);

    const std::array<std::string_view, 1> missing{ "--capture=C:/captures/run" };
    EXPECT_FALSE(planet_view::ParseViewOptions(missing).has_value());

    const std::array<std::string_view, 2> badNumber{ "--capture=x", "--time-my=81.5abc" };
    EXPECT_FALSE(planet_view::ParseViewOptions(badNumber).has_value());

    const std::array<std::string_view, 3> unknown{ "--capture=x", "--time-my=1", "--fly" };
    EXPECT_FALSE(planet_view::ParseViewOptions(unknown).has_value());
}

TEST(ViewOptions, ParsesOptionalFlags)
{
    const std::array<std::string_view, 2> bare{ "--capture=x", "--time-my=1" };
    const auto defaults = planet_view::ParseViewOptions(bare);
    ASSERT_TRUE(defaults.has_value()) << defaults.error();
    EXPECT_EQ(defaults->FrameLimit, 0);
    EXPECT_TRUE(defaults->Validation);
    EXPECT_FALSE(defaults->ScreenshotFrame.has_value());
    EXPECT_FALSE(defaults->SkyCube.has_value());

    const std::array<std::string_view, 6> full{
        "--capture=x", "--time-my=1", "--frames=120", "--validation=off", "--screenshot-frame=60",
        "--sky=D:/sky/cube.ktx" };
    const auto options = planet_view::ParseViewOptions(full);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->FrameLimit, 120);
    EXPECT_FALSE(options->Validation);
    ASSERT_TRUE(options->ScreenshotFrame.has_value());
    EXPECT_EQ(*options->ScreenshotFrame, 60);
    ASSERT_TRUE(options->SkyCube.has_value());
    EXPECT_EQ(*options->SkyCube, std::filesystem::path("D:/sky/cube.ktx"));

    const std::array<std::string_view, 3> emptySky{ "--capture=x", "--time-my=1", "--sky=" };
    EXPECT_FALSE(planet_view::ParseViewOptions(emptySky).has_value());

    const std::array<std::string_view, 3> badFrames{ "--capture=x", "--time-my=1", "--frames=-3" };
    EXPECT_FALSE(planet_view::ParseViewOptions(badFrames).has_value());
}

TEST(ViewOptions, ParsesCameraPose)
{
    const std::array<std::string_view, 2> bare{ "--capture=x", "--time-my=1" };
    const auto defaults = planet_view::ParseViewOptions(bare);
    ASSERT_TRUE(defaults.has_value()) << defaults.error();
    EXPECT_FALSE(defaults->Camera.has_value());

    const std::array<std::string_view, 3> good{ "--capture=x", "--time-my=1", "--camera=12.5,-40,268,30,1e1" };
    const auto options = planet_view::ParseViewOptions(good);
    ASSERT_TRUE(options.has_value()) << options.error();
    ASSERT_TRUE(options->Camera.has_value());
    EXPECT_DOUBLE_EQ(options->Camera->LatitudeDeg, 12.5);
    EXPECT_DOUBLE_EQ(options->Camera->LongitudeDeg, -40.0);
    EXPECT_DOUBLE_EQ(options->Camera->DistanceKm, 268.0);
    EXPECT_DOUBLE_EQ(options->Camera->HeadingDeg, 30.0);
    EXPECT_DOUBLE_EQ(options->Camera->TiltDeg, 10.0);

    const std::array<std::string_view, 6> bad{ "--camera=1,2,3,4", "--camera=1,2,3,4,5,6", "--camera=1,2,,4,5",
                                               "--camera=91,0,10,0,0", "--camera=0,0,0,0,0", "--camera=0,0,10,0,x" };

    for (const std::string_view argument : bad)
    {
        const std::array<std::string_view, 3> arguments{ "--capture=x", "--time-my=1", argument };
        EXPECT_FALSE(planet_view::ParseViewOptions(arguments).has_value()) << argument;
    }
}

TEST(CameraPose, RoundTripsThroughState)
{
    const planet_view::CameraPose pose{ .LatitudeDeg = -33.25, .LongitudeDeg = 151.5, .DistanceKm = 600.0,
                                        .HeadingDeg = -45.0, .TiltDeg = 60.0 };
    const planet_view::PlanetCamera::State state = planet_view::StateFromPose(pose);
    EXPECT_NEAR(state.TargetDirection.Length(), 1.0, 1e-15);
    EXPECT_NEAR(state.TargetDirection.z, std::sin(-33.25 * std::numbers::pi / 180.0), 1e-15);

    const planet_view::CameraPose back = planet_view::PoseFromState(state);
    EXPECT_NEAR(back.LatitudeDeg, pose.LatitudeDeg, 1e-12);
    EXPECT_NEAR(back.LongitudeDeg, pose.LongitudeDeg, 1e-12);
    EXPECT_NEAR(back.DistanceKm, pose.DistanceKm, 1e-12);
    EXPECT_NEAR(back.HeadingDeg, pose.HeadingDeg, 1e-12);
    EXPECT_NEAR(back.TiltDeg, pose.TiltDeg, 1e-12);
}
