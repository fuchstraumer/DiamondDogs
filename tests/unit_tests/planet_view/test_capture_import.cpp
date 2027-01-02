#include "CaptureImport.hpp"
#include "ViewOptions.hpp"
#include "geo/Healpix.hpp"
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

        // The law, an ocean bathymetry file (every cell at -6 km in every frame) and a 20 km blend
        void WriteIndexWithOcean()
        {
            std::ofstream index(dir / "raw_frames.json");
            index << "{\n  \"order\": 1,\n  \"cells\": 48,\n"
                     "  \"elevation\": { \"t0_km\": 30.0, \"elev_per_t\": 0.5, \"ocean_floor_km\": -3.0, "
                     "\"land_eps_km\": 0.5 },\n"
                     "  \"ocean_elev_file\": \"ocean_elev_frames.f32\",\n  \"ocean_blend_km\": 20.0,\n"
                     "  \"frames\": [\n"
                     "    { \"t_my\": 10.0, \"sea_level_km\": 0.0 },\n"
                     "    { \"t_my\": 11.0, \"sea_level_km\": -0.5 },\n"
                     "    { \"t_my\": 12.5, \"sea_level_km\": 0.25 }\n"
                     "  ]\n}\n";

            const std::vector<float> ocean(3u * k_Cells, -6.0f);
            std::ofstream file(dir / "ocean_elev_frames.f32", std::ios::binary);
            file.write(reinterpret_cast<const char*>(ocean.data()),
                       static_cast<std::streamsize>(ocean.size() * sizeof(float)));
        }

        // The law and a flexure offset file (cell c in frame f at 0.01 * c + f km), Te 85 km, gain 1.5
        void WriteIndexWithFlexure()
        {
            std::ofstream index(dir / "raw_frames.json");
            index << "{\n  \"order\": 1,\n  \"cells\": 48,\n"
                     "  \"elevation\": { \"t0_km\": 30.0, \"elev_per_t\": 0.5, \"ocean_floor_km\": -3.0, "
                     "\"land_eps_km\": 0.5 },\n"
                     "  \"flexure_offset_file\": \"flexure_offset_frames.f32\",\n"
                     "  \"flexure_te_km\": 85.0,\n  \"flexure_gain\": 1.5,\n"
                     "  \"frames\": [\n"
                     "    { \"t_my\": 10.0, \"sea_level_km\": 0.0 },\n"
                     "    { \"t_my\": 11.0, \"sea_level_km\": -0.5 },\n"
                     "    { \"t_my\": 12.5, \"sea_level_km\": 0.25 }\n"
                     "  ]\n}\n";

            std::vector<float> offset(3u * k_Cells);

            for (uint32_t frame = 0u; frame < 3u; ++frame)
            {
                for (uint32_t cell = 0u; cell < k_Cells; ++cell)
                {
                    offset[(frame * k_Cells) + cell] = (0.01f * static_cast<float>(cell)) + static_cast<float>(frame);
                }
            }

            std::ofstream file(dir / "flexure_offset_frames.f32", std::ios::binary);
            file.write(reinterpret_cast<const char*>(offset.data()),
                       static_cast<std::streamsize>(offset.size() * sizeof(float)));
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

TEST_F(FakeCapture, ImportsOceanBathymetry)
{
    WriteIndexWithOcean();
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value()) << index.error();
    ASSERT_TRUE(index->Ocean.has_value());
    EXPECT_DOUBLE_EQ(index->Ocean->BlendKm, 20.0);

    const auto field = planet_view::ImportHeightField(*index, 1u);
    ASSERT_TRUE(field.has_value()) << field.error();

    // frame 1, sea level -0.5 km: ocean T = 0 -> the bathymetry, -6 km; land T = 41 >= 20 km -> Airy, 5.5 km
    EXPECT_FLOAT_EQ(field->Elevation_m[0], -5500.0f);
    EXPECT_FLOAT_EQ(field->Elevation_m[1], 6000.0f);

    std::filesystem::remove(dir / "ocean_elev_frames.f32");
    EXPECT_FALSE(planet_view::ImportHeightField(*index, 1u).has_value());
}

TEST_F(FakeCapture, AddsFlexureOffset)
{
    WriteIndexWithFlexure();
    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value()) << index.error();
    ASSERT_TRUE(index->Flexure.has_value());
    EXPECT_DOUBLE_EQ(index->Flexure->TeKm, 85.0);
    EXPECT_DOUBLE_EQ(index->Flexure->Gain, 1.5);

    const auto field = planet_view::ImportHeightField(*index, 1u);
    ASSERT_TRUE(field.has_value()) << field.error();

    // frame 1, sea level -0.5 km: ocean -3 km + 1.00 km; land cell 1 at 5.5 km + 1.01 km
    EXPECT_FLOAT_EQ(field->Elevation_m[0], -1500.0f);
    EXPECT_NEAR(field->Elevation_m[1], 7010.0f, 0.01f);

    std::filesystem::remove(dir / "flexure_offset_frames.f32");
    EXPECT_FALSE(planet_view::ImportHeightField(*index, 1u).has_value());
}

TEST_F(FakeCapture, ReadsFloodBasaltCover)
{
    WriteIndex(true);
    {
        std::ifstream in(dir / "raw_frames.json");
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        text.insert(text.find("  \"frames\""), "  \"lip_file\": \"lip_frames.f32\",\n  \"lip_scale\": 1.0,\n");
        std::ofstream(dir / "raw_frames.json") << text;
    }

    // cell c in frame f: 0.1 * f km of cover on the odd (land) cells
    std::vector<float> cover(3u * 48u);

    for (uint32_t frame = 0u; frame < 3u; ++frame)
    {
        for (uint32_t cell = 1u; cell < 48u; cell += 2u)
        {
            cover[(frame * 48u) + cell] = 0.1f * static_cast<float>(frame);
        }
    }

    {
        std::ofstream file(dir / "lip_frames.f32", std::ios::binary);
        file.write(reinterpret_cast<const char*>(cover.data()), static_cast<std::streamsize>(cover.size() * sizeof(float)));
    }

    const auto index = planet_view::ReadCaptureIndex(dir);
    ASSERT_TRUE(index.has_value()) << index.error();
    ASSERT_TRUE(index->Basalt.has_value());

    const auto field = planet_view::ImportHeightField(*index, 2u);
    ASSERT_TRUE(field.has_value()) << field.error();
    ASSERT_EQ(field->FloodBasalt_km.size(), 48u);
    EXPECT_FLOAT_EQ(field->FloodBasalt_km[0], 0.0f);
    EXPECT_FLOAT_EQ(field->FloodBasalt_km[1], 0.2f);

    std::filesystem::remove(dir / "lip_frames.f32");
    EXPECT_FALSE(planet_view::ImportHeightField(*index, 2u).has_value());
}

TEST(ElevationLaw, BlendRunsFromTheOceanFloorToAiry)
{
    const planet_view::ElevationLaw law{ .T0Km = 36.0, .ElevPerT = 0.15, .OceanFloorKm = -4.0, .LandEpsKm = 0.5 };
    const double ocean = -6.5;
    const double blend = 20.0;

    EXPECT_DOUBLE_EQ(planet_view::BlendedElevationKm(law, 0.0, ocean, blend), ocean);
    EXPECT_DOUBLE_EQ(planet_view::BlendedElevationKm(law, 20.0, ocean, blend), (20.0 - 36.0) * 0.15);
    EXPECT_DOUBLE_EQ(planet_view::BlendedElevationKm(law, 45.0, ocean, blend), (45.0 - 36.0) * 0.15);
    EXPECT_DOUBLE_EQ(planet_view::ElevationKm(law, 0.2), -4.0);
    EXPECT_DOUBLE_EQ(planet_view::ElevationKm(law, 40.0), (40.0 - 36.0) * 0.15);

    // no step: neighbouring thicknesses differ by little everywhere in the blend
    double previous = planet_view::BlendedElevationKm(law, 0.0, ocean, blend);

    for (int32_t step = 1; step <= 300; ++step)
    {
        const double value = planet_view::BlendedElevationKm(law, 0.1 * step, ocean, blend);
        EXPECT_LT(std::abs(value - previous), 0.05) << "T = " << 0.1 * step;
        previous = value;
    }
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
    EXPECT_FALSE(defaults->GpuTimings);
    EXPECT_EQ(defaults->Overlay, 0u);
    EXPECT_FALSE(defaults->Sun.has_value());
    EXPECT_FALSE(defaults->ExposureEv.has_value());

    const std::array<std::string_view, 8> full{
        "--capture=x", "--time-my=1", "--frames=120", "--validation=off", "--screenshot-frame=60",
        "--sky=D:/sky/cube.ktx", "--gpu-timings", "--overlay=basins" };
    const auto options = planet_view::ParseViewOptions(full);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->FrameLimit, 120);
    EXPECT_FALSE(options->Validation);
    ASSERT_TRUE(options->ScreenshotFrame.has_value());
    EXPECT_EQ(*options->ScreenshotFrame, 60);
    ASSERT_TRUE(options->SkyCube.has_value());
    EXPECT_EQ(*options->SkyCube, std::filesystem::path("D:/sky/cube.ktx"));
    EXPECT_TRUE(options->GpuTimings);
    EXPECT_EQ(options->Overlay, 2u);

    const std::array<std::string_view, 4> lit{ "--capture=x", "--time-my=1", "--sun=20,95.5", "--exposure=-1.5" };
    const auto litOptions = planet_view::ParseViewOptions(lit);
    ASSERT_TRUE(litOptions.has_value()) << litOptions.error();
    ASSERT_TRUE(litOptions->Sun.has_value());
    EXPECT_DOUBLE_EQ((*litOptions->Sun)[1], 95.5);
    EXPECT_DOUBLE_EQ(*litOptions->ExposureEv, -1.5);

    const std::array<std::string_view, 3> badSun{ "--capture=x", "--time-my=1", "--sun=95,0" };
    EXPECT_FALSE(planet_view::ParseViewOptions(badSun).has_value());

    const std::array<std::string_view, 3> badOverlay{ "--capture=x", "--time-my=1", "--overlay=lakes" };
    EXPECT_FALSE(planet_view::ParseViewOptions(badOverlay).has_value());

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

    const std::array<std::string_view, 7> bad{ "--camera=1,2,3,4", "--camera=1,2,3,4,5,6", "--camera=1,2,,4,5",
                                               "--camera=91,0,10,0,0", "--camera=0,0,0,0,0", "--camera=0,0,10,0,x",
                                               "--camera=nan,0,1,0,0" };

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

// Every apron texel holds the elevation of the HEALPix pixel across the face edge, and the interior is the face
TEST(FaceLayersWithApron, BorderHoldsTheNeighbourAcrossTheEdge)
{
    constexpr uint32_t order = 3u;
    const int32_t side = 1 << order;
    const int32_t padded = side + 2;

    planet_view::HeightField field{ .Order = order, .Elevation_m = {}, .FloodBasalt_km = {} };
    field.Elevation_m.resize(size_t{ geo::k_HealpixFaceCount } << (2u * order));

    for (size_t index = 0u; index < field.Elevation_m.size(); ++index)
    {
        field.Elevation_m[index] = static_cast<float>(index);
    }

    const std::vector<float> layers = planet_view::FaceLayersWithApron(field.Order, field.Elevation_m);
    ASSERT_EQ(layers.size(), size_t{ geo::k_HealpixFaceCount } * padded * padded);

    const auto texel = [&](uint32_t face, int32_t px, int32_t py)
    {
        return layers[(size_t{ face } * padded + py) * padded + px];
    };

    for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
    {
        for (int32_t i = 0; i < side; ++i)
        {
            const auto indexOf = [&](int32_t x, int32_t y)
            {
                return geo::HealpixFromFacePixel(
                    geo::HealpixFacePixel{ .Face = face, .X = static_cast<uint32_t>(x), .Y = static_cast<uint32_t>(y) },
                    order);
            };

            // slots: W 0, N 2, E 4, S 6
            const uint64_t west = indexOf(0, i);
            const uint64_t east = indexOf(side - 1, i);
            const uint64_t south = indexOf(i, 0);
            const uint64_t north = indexOf(i, side - 1);
            EXPECT_EQ(texel(face, 0, i + 1), static_cast<float>(geo::HealpixNeighbors8(west, order)[0]));
            EXPECT_EQ(texel(face, padded - 1, i + 1), static_cast<float>(geo::HealpixNeighbors8(east, order)[4]));
            EXPECT_EQ(texel(face, i + 1, 0), static_cast<float>(geo::HealpixNeighbors8(south, order)[6]));
            EXPECT_EQ(texel(face, i + 1, padded - 1), static_cast<float>(geo::HealpixNeighbors8(north, order)[2]));
            EXPECT_EQ(texel(face, i + 1, 1), static_cast<float>(south));

            // the pixel across an edge is on another face
            EXPECT_NE(geo::HealpixToFacePixel(static_cast<uint64_t>(geo::HealpixNeighbors8(west, order)[0]), order).Face, face);
        }
    }
}
