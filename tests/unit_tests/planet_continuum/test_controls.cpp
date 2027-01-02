#include <gtest/gtest.h>

#include "PlanetDescriptor.hpp"
#include "SphereControls.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include "Units.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using continuum::sphere::RunOptions;

    // Reads the options as the program does, from a planet file with this data and from these flags.
    RunOptions OptionsOf(std::string_view data, std::vector<std::string> flags)
    {
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "planet_controls_test.json";
        std::ofstream{ file, std::ios::binary | std::ios::trunc }
            << std::format(R"({{"schema":"planet.PlanetDescriptor","version":1,"data":{{{}}}}})", data);
        flags.insert(flags.begin(), { "PlanetContinuumSphere", "--planet=" + file.string() });
        std::vector<char*> arguments;

        for (std::string& flag : flags)
        {
            arguments.push_back(flag.data());
        }

        RunOptions options = continuum::sphere::DefaultRunOptions();
        EXPECT_EQ(continuum::sphere::ParseOptions(arguments, options), continuum::sphere::ParseOptionsResult::Success);
        std::filesystem::remove(file);

        return options;
    }

    TEST(ControlsTests, AFileWithoutControlsKeepsTheSettings)
    {
        const RunOptions plain = continuum::sphere::DefaultRunOptions();
        const RunOptions options = OptionsOf(R"("Seed": 7)", {});

        EXPECT_EQ(options.Argand, plain.Argand);
        EXPECT_EQ(options.SpanMy, plain.SpanMy);
        EXPECT_EQ(options.TraitField.VoronoiCount, plain.TraitField.VoronoiCount);
        EXPECT_EQ(options.DriveShape.SpeedScale, plain.DriveShape.SpeedScale);
        EXPECT_EQ(options.World.WaterEarthOceans, 1.0);
    }

    TEST(ControlsTests, OneControlLeavesTheOthersAtTheMiddle)
    {
        const RunOptions one = OptionsOf(R"("Controls": { "Relief": 1 })", {});
        const RunOptions middle = OptionsOf(R"("Controls": { "Land": 0.5 })", {});

        EXPECT_LT(one.RiverWear, middle.RiverWear);
        EXPECT_EQ(one.LandFraction, middle.LandFraction);
        EXPECT_EQ(one.TraitField.VoronoiCount, middle.TraitField.VoronoiCount);
        EXPECT_EQ(one.ArcDepositRate, middle.ArcDepositRate);
        EXPECT_EQ(middle.LandFraction, 0.46);
        EXPECT_EQ(middle.RiverWear, 0.25);
        EXPECT_EQ(middle.RainFromSea, 1.0);
        EXPECT_EQ(middle.TrenchScrape, 1.0);
        EXPECT_EQ(middle.QuietCoast, 40.0);
        EXPECT_EQ(middle.ArcPauses, 1.0);
        EXPECT_EQ(middle.World.WaterEarthOceans, 0.7);
        EXPECT_EQ(middle.TraitField.VoronoiCount, 40);
    }

    TEST(ControlsTests, EachControlRunsOneWayFromEndToEnd)
    {
        RunOptions last{};

        for (int32_t step = 0; step <= 10; ++step)
        {
            const double value = 0.1 * step;
            const planet::PlanetControls controls{ .Land = value, .Relief = value, .Patchwork = value, .Volcanoes = value };
            RunOptions now = continuum::sphere::DefaultRunOptions();
            continuum::sphere::ApplyControls(controls, now);

            if (step > 0)
            {
                EXPECT_GT(now.LandFraction, last.LandFraction);
                EXPECT_LT(now.Planet.Water.Water.Value, last.Planet.Water.Water.Value);
                EXPECT_LT(now.RiverWear, last.RiverWear);
                EXPECT_GT(now.TraitField.VoronoiCount, last.TraitField.VoronoiCount);
                EXPECT_GT(now.ArcDepositRate, last.ArcDepositRate);
                EXPECT_GT(now.LipScale, last.LipScale);
                // another number of floods would deal another map
                EXPECT_EQ(now.DriveShape.LipPerWave, last.DriveShape.LipPerWave);
            }

            last = now;
        }
    }

    TEST(ControlsTests, DrynessMultipliesTheWaterOfLand)
    {
        const auto waterAt = [](double land, double dryness)
        {
            RunOptions options = continuum::sphere::DefaultRunOptions();
            continuum::sphere::ApplyControls(planet::PlanetControls{ .Land = land, .Dryness = dryness }, options);

            return options.Planet.Water.Water.Value;
        };

        for (const double land : { 0.0, 0.3, 0.5, 1.0 })
        {
            const double middle = waterAt(land, 0.5);
            EXPECT_DOUBLE_EQ(waterAt(land, 0.0), 2.0 * middle);
            EXPECT_NEAR(waterAt(land, 1.0), middle / 7.0, 0.01 * middle);

            for (int32_t step = 1; step <= 10; ++step)
            {
                EXPECT_LT(waterAt(land, 0.1 * step), waterAt(land, 0.1 * (step - 1)));
            }
        }

        // alone in a file it counts as a control, and it changes the water only
        const RunOptions dry = OptionsOf(R"("Controls": { "Dryness": 1 })", {});
        const RunOptions middle = OptionsOf(R"("Controls": { "Land": 0.5 })", {});
        EXPECT_LT(dry.World.WaterEarthOceans, 0.2 * middle.World.WaterEarthOceans);
        EXPECT_EQ(dry.LandFraction, middle.LandFraction);
        EXPECT_EQ(dry.RiverWear, middle.RiverWear);
        EXPECT_EQ(dry.RainFromSea, middle.RainFromSea);
        EXPECT_EQ(dry.Argand, middle.Argand);
    }

    TEST(ControlsTests, ADirectSettingWinsOverAControl)
    {
        const RunOptions fromFile = OptionsOf(R"("Crust": { "ContinentShare": 0.6 },
                                                 "Water": { "Water": { "value": 0.3, "units": "earth_ocean" } },
                                                 "Art": { "HotspotFrequency": 3, "FloodBasaltScale": 0.7 },
                                                 "Controls": { "Land": 0, "Volcanoes": 0, "Dryness": 1 })", {});
        EXPECT_EQ(fromFile.LandFraction, 0.6);
        EXPECT_EQ(fromFile.World.WaterEarthOceans, 0.3);
        EXPECT_EQ(fromFile.DriveShape.HotspotFrequency, 3.0);
        EXPECT_EQ(fromFile.HotspotScale, 1.4);
        EXPECT_EQ(fromFile.LipScale, 0.7);

        const RunOptions fromFlags = OptionsOf(R"("Controls": { "Land": 0, "Relief": 0, "Dryness": 1 })",
                                               { "--river-wear=0.33", "--water-oceans=0.4", "--land-fraction=0.5" });
        EXPECT_EQ(fromFlags.RiverWear, 0.33);
        EXPECT_EQ(fromFlags.World.WaterEarthOceans, 0.4);
        EXPECT_EQ(fromFlags.LandFraction, 0.5);
    }

    // The climate and the erosion read the planet that the run stores.
    TEST(ControlsTests, TheStoredPlanetHasTheWaterOfTheRun)
    {
        const RunOptions options = OptionsOf(R"("Controls": { "Land": 1, "Dryness": 0.8 })", {});

        EXPECT_EQ(options.Planet.Water.Water.Value, options.World.WaterEarthOceans);
        EXPECT_EQ(options.Planet.Crust.ContinentShare, options.LandFraction);
        EXPECT_EQ(options.Planet.Art.HotspotScale, options.HotspotScale);
    }
}
