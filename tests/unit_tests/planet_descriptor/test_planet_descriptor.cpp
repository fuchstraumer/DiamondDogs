#include <gtest/gtest.h>

#include "DescriptorFile.hpp"
#include "PlanetConstants.hpp"
#include "PlanetDescriptor.hpp"
#include "Units.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using planet::DescriptorIssueKind;

    // Wraps the inside of "data" in a whole document.
    std::string Document(std::string_view data)
    {
        return std::format(R"({{"schema":"planet.PlanetDescriptor","version":1,"data":{{{}}}}})", data);
    }

    // Prints every issue, so that a failed test shows the text that a person would read.
    std::string Describe(const planet::DescriptorResult& result)
    {
        std::string text;

        for (const planet::DescriptorIssue& issue : result.Issues)
        {
            text += std::format("[{}] {}: {}\n", ToString(issue.Kind), issue.Field, issue.Message);
        }

        return text;
    }

    // Git may change the line endings of the file.
    std::string ReadText(const std::filesystem::path& file_path)
    {
        std::ifstream file{ file_path };

        return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    }

    std::string_view StripBlankEnds(std::string_view text)
    {
        return text.substr(0u, text.find_last_not_of(" \r\n") + 1u);
    }

    void ExpectOneIssue(std::string_view data,
                        DescriptorIssueKind kind,
                        std::string_view field,
                        const std::vector<std::string>& words)
    {
        const planet::DescriptorResult result = planet::ParsePlanetDescriptor(Document(data));
        ASSERT_EQ(result.Issues.size(), 1u) << data << "\n" << Describe(result);

        const planet::DescriptorIssue& issue = result.Issues.front();
        EXPECT_EQ(issue.Kind, kind) << Describe(result);
        EXPECT_EQ(issue.Field, field);

        for (const std::string& word : words)
        {
            EXPECT_TRUE(issue.Message.contains(word)) << "no '" << word << "' in: " << issue.Message;
        }
    }

    planet::PlanetConstants ConstantsOf(std::string_view data)
    {
        const planet::DescriptorResult result = planet::ParsePlanetDescriptor(Document(data));
        EXPECT_TRUE(result.Succeeded()) << Describe(result);

        return planet::MakePlanetConstants(result.Descriptor);
    }

    // The numbers on the right are the constants of the programs today. They must match to the last bit.
    TEST(PlanetConstantsTests, EarthGivesTheExactConstantsOfThePrograms)
    {
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});

        EXPECT_EQ(earth.SunlightWPerM2, 1360.0);
        EXPECT_EQ(earth.StarTemperatureK, 5770.0);
        EXPECT_EQ(earth.YearSeconds, 365.25 * 86400.0);
        EXPECT_EQ(earth.ObliquityDeg, 23.45);
        EXPECT_EQ(earth.SpinRateRadPerS, 7.292115e-5);
        EXPECT_EQ(earth.RadiusKm, 6371.0);
        EXPECT_EQ(earth.RadiusM, 6371000.0);
        EXPECT_EQ(earth.GravityMPerS2, 9.81);
        EXPECT_EQ(earth.AgeMy, 4500.0);
        EXPECT_EQ(earth.HeatFlowWPerM2, 0.09);
        EXPECT_EQ(earth.CrustThicknessKm, 36.0);
        EXPECT_EQ(earth.ElasticThicknessKm, 40.0);
        EXPECT_EQ(earth.CrustDensityKgPerM3, 2800.0);
        EXPECT_EQ(earth.MantleDensityKgPerM3, 3300.0);
        EXPECT_EQ(earth.CrustBuoyancy, 1.0 - (2800.0 / 3300.0));
        EXPECT_EQ(earth.WaterEarthOceans, 1.0);
        EXPECT_EQ(earth.SeaWaterDensityKgPerM3, 1025.0);
        EXPECT_EQ(earth.SeaFreezingC, -1.8);
        EXPECT_EQ(earth.WarmSeaDepthM, 75.0);
        EXPECT_EQ(earth.SurfacePressurePa, 101325.0);
        EXPECT_EQ(earth.AirHeatCapacityJPerKgK, 1004.0);
        EXPECT_EQ(earth.WaterToAirMassRatio, 0.622);
        EXPECT_EQ(earth.LapseRateKPerKm, 6.5);
        EXPECT_EQ(earth.PlantRecycling, 0.65);
    }

    // An independent check of the scaled values, from the gas law and the law of gravity.
    TEST(PlanetConstantsTests, EarthAgreesWithPhysics)
    {
        constexpr double k_GravitationalConstant = 6.6743e-11;
        constexpr double k_GasConstant = 8.314462;
        constexpr double k_ReferenceK = 288.15;
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        const double molarMass = 0.001 * earth.AirMolarMassGPerMol;
        const double gravity = k_GravitationalConstant * earth.MassKg / (earth.RadiusM * earth.RadiusM);
        const double density = earth.SurfacePressurePa * molarMass / (k_GasConstant * k_ReferenceK);
        const double scaleHeight = 0.001 * k_GasConstant * k_ReferenceK / (molarMass * earth.GravityMPerS2);
        const double heatCapacity = 3.5 * k_GasConstant / molarMass;

        EXPECT_NEAR(earth.GravityMPerS2, gravity, 0.02);
        EXPECT_NEAR(earth.AirDensityKgPerM3, density, 0.002);
        EXPECT_NEAR(earth.ScaleHeightKm, scaleHeight, 0.01);
        EXPECT_NEAR(earth.AirHeatCapacityJPerKgK, heatCapacity, 1.0);
        EXPECT_NEAR(earth.WaterToAirMassRatio, 18.015 / earth.AirMolarMassGPerMol, 0.001);
    }

    TEST(PlanetConstantsTests, MarsHasItsMeasuredGravityAndAir)
    {
        const planet::PlanetConstants mars = ConstantsOf(R"(
            "Orbit": { "Rotation": { "value": 24.6229, "units": "h" },
                       "Year": { "value": 686.98, "units": "d" } },
            "Body": { "Mass": { "value": 0.10745, "units": "earth_mass" },
                      "Radius": { "value": 3389.5, "units": "km" } },
            "Water": { "SurfacePressure": { "value": 6.36, "units": "hPa" },
                       "AirMolarMass": { "value": 43.34, "units": "g/mol" },
                       "CarbonDioxide": { "value": 6.1, "units": "hPa" } })");

        EXPECT_NEAR(mars.GravityMPerS2, 3.72, 0.02);
        EXPECT_NEAR(mars.SpinRateRadPerS, 7.088e-5, 1.0e-8);
        // 0.0115 at 288.15 K. The real air of Mars is colder and so denser, about 0.020
        EXPECT_NEAR(mars.AirDensityKgPerM3, 0.0115, 0.0001);
        EXPECT_NEAR(mars.CarbonDioxideBar, 0.0061, 1.0e-12);
    }

    TEST(PlanetConstantsTests, AWorldLockedToItsStarTurnsOncePerYear)
    {
        const planet::PlanetConstants world =
            ConstantsOf(R"("Orbit": { "Year": { "value": 10, "units": "d" }, "Spin": "LockedToStar" })");
        const planet::PlanetConstants moon = ConstantsOf(
            R"("Orbit": { "Spin": "LockedToPlanet", "Rotation": { "value": 5, "units": "d" } })");

        EXPECT_EQ(world.RotationSeconds, 10.0 * 86400.0);
        EXPECT_NEAR(world.SpinRateRadPerS, 7.292115e-6, 0.03e-6);
        EXPECT_EQ(moon.RotationSeconds, 5.0 * 86400.0);
    }

    // Charette and Smith (2010) measured 1.335e9 km3 of sea on Earth
    TEST(PlanetConstantsTests, WaterVolumeFollowsMassAndSalt)
    {
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        const planet::PlanetConstants dry = ConstantsOf(R"("Water": { "Water": { "value": 0, "units": "kg" } })");
        const planet::PlanetConstants fresh = ConstantsOf(R"("Water": { "Salinity": 0 })");

        EXPECT_NEAR(earth.WaterVolumeKm3, 1.335e9, 0.04e9);
        EXPECT_EQ(dry.WaterVolumeKm3, 0.0);
        EXPECT_NEAR(fresh.WaterVolumeKm3, 1.4e9, 1.0);
    }

    TEST(PlanetConstantsTests, SaltLowersTheFreezingPoint)
    {
        EXPECT_EQ(ConstantsOf(R"("Water": { "Salinity": 0 })").SeaFreezingC, 0.0);
        EXPECT_EQ(ConstantsOf(R"("Water": { "Salinity": 0.3 })").SeaFreezingC, -1.8 * (0.3 / 0.035));
    }

    // The content compiler key comes from the constants, so another spelling must not change one bit.
    TEST(DescriptorFileTests, OtherSpellingsOfEarthGiveTheSameConstants)
    {
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        const planet::PlanetConstants other = ConstantsOf(R"(
            "Orbit": { "Year": { "value": 1, "units": "yr" },
                       "Rotation": { "value": 86164.2, "units": "s" } },
            "Body": { "Radius": { "value": 6371000, "units": "m" }, "Age": { "value": 4.5, "units": "Gy" },
                      "HeatFlow": { "value": 0.09, "units": "W/m2" } },
            "Crust": { "MeanThickness": { "value": 36000, "units": "m" },
                       "CrustDensity": { "value": 2.8, "units": "g/cm3" },
                       "MantleDensity": { "value": 3.3, "units": "g/cm3" } },
            "Water": { "WarmSeaDepth": { "value": 0.075, "units": "km" },
                       "SurfacePressure": { "value": 1, "units": "atm" } })");
        const planet::PlanetConstants radii =
            ConstantsOf(R"("Body": { "Radius": { "value": 1, "units": "earth_radius" } })");

        EXPECT_TRUE(earth == other);
        EXPECT_TRUE(earth == radii);
    }

    TEST(DescriptorFileTests, AWrongUnitNamesTheFieldTheUnitAndTheChoices)
    {
        ExpectOneIssue(R"("Body": { "Radius": { "value": 6371, "units": "kg" } })",
                       DescriptorIssueKind::UnknownUnits, "Body.Radius",
                       { "'kg'", "a length", "m, km, earth_radius" });
        ExpectOneIssue(R"("Body": { "Mass": { "value": 1, "units": "km" } })",
                       DescriptorIssueKind::UnknownUnits, "Body.Mass",
                       { "'km'", "a mass", "earth_mass" });
        ExpectOneIssue(R"("Orbit": { "Year": { "value": 1, "units": "Year" } })",
                       DescriptorIssueKind::UnknownUnits, "Orbit.Year", { "'Year'", "yr" });
        ExpectOneIssue(R"("Orbit": { "Obliquity": { "value": 1, "units": 3 } })",
                       DescriptorIssueKind::UnknownUnits, "Orbit.Obliquity", { "'3'", "deg, rad" });
    }

    // Without this check the reader would keep Earth's kilometers beside the new number.
    TEST(DescriptorFileTests, AQuantityNeedsBothItsValueAndItsUnits)
    {
        ExpectOneIssue(R"("Body": { "Radius": { "value": 3389500 } })",
                       DescriptorIssueKind::MissingUnits, "Body.Radius", { "a length", "km" });
        ExpectOneIssue(R"("Body": { "Radius": { "units": "m" } })",
                       DescriptorIssueKind::MissingValue, "Body.Radius", {});
        ExpectOneIssue(R"("Body": { "Radius": 6371 })",
                       DescriptorIssueKind::NotAQuantity, "Body.Radius", { "\"value\"", "\"units\"" });
    }

    TEST(DescriptorFileTests, AValueOutsideTheLimitsIsReportedInTheUnitsOfTheFile)
    {
        ExpectOneIssue(R"("Body": { "Radius": { "value": 6371000, "units": "km" } })",
                       DescriptorIssueKind::OutOfRange, "Body.Radius", { "6.371e+06 km", "200 to 20000 km" });
        ExpectOneIssue(R"("Crust": { "ContinentShare": 45 })",
                       DescriptorIssueKind::OutOfRange, "Crust.ContinentShare", { "45", "0 to 1" });
        ExpectOneIssue(R"("Art": { "BiomeCount": 6 })",
                       DescriptorIssueKind::OutOfRange, "Art.BiomeCount", { "6", "0 to 5" });
    }

    TEST(DescriptorFileTests, ControlsAreOptionalAndGoFromZeroToOne)
    {
        ExpectOneIssue(R"("Controls": { "Relief": 1.5 })", DescriptorIssueKind::OutOfRange, "Controls.Relief", { "1.5", "0 to 1" });

        const planet::DescriptorResult result = planet::ParsePlanetDescriptor(Document(R"("Controls": { "Land": 0.25, "Relief": null })"));
        ASSERT_TRUE(result.Succeeded()) << Describe(result);
        EXPECT_EQ(result.Descriptor.Controls.Land, 0.25);
        EXPECT_FALSE(result.Descriptor.Controls.Relief.has_value());
        EXPECT_TRUE(result.FileNames("Controls", "Land"));
        EXPECT_FALSE(result.FileNames("Controls", "Volcanoes"));
        EXPECT_FALSE(result.FileNames("Crust", "ContinentShare"));

        planet::PlanetDescriptor world{};
        world.Controls.Patchwork = -0.1;
        EXPECT_EQ(planet::FindDescriptorIssues(world).size(), 1u);
    }

    TEST(DescriptorFileTests, UnknownNamesAreRefused)
    {
        ExpectOneIssue(R"("Body": { "RadiusKm": 6371 })", DescriptorIssueKind::BadDocument, "Body.RadiusKm",
                       { "RadiusKm" });
        ExpectOneIssue(R"("Orbit": { "Spin": "Locked" })", DescriptorIssueKind::UnknownCase, "Orbit.Spin",
                       { "'Locked'", "LockedToStar", "LockedToPlanet" });
    }

    TEST(DescriptorFileTests, ContradictionsAreRefused)
    {
        ExpectOneIssue(R"("Crust": { "CrustDensity": { "value": 3.4, "units": "g/cm3" } })",
                       DescriptorIssueKind::Contradiction, "Crust.CrustDensity", { "3400", "3300" });
        ExpectOneIssue(R"("Water": { "CarbonDioxide": { "value": 2, "units": "bar" } })",
                       DescriptorIssueKind::Contradiction, "Water.CarbonDioxide", { "200000", "101325" });
    }

    TEST(DescriptorFileTests, OneReadReportsEveryProblem)
    {
        const planet::DescriptorResult result = planet::ParsePlanetDescriptor(Document(R"(
            "Body": { "Radius": { "value": 1, "units": "kg" }, "Mass": 3 },
            "Crust": { "ContinentShare": 45 }, "Sea": 1)"));

        EXPECT_EQ(result.Issues.size(), 4u) << Describe(result);
    }

    TEST(DescriptorFileTests, BrokenDocumentsAndMissingFilesAreRefused)
    {
        const std::string wrongSchema = R"({"schema":"ocean.SeaState","version":1,"data":{}})";
        const std::string wrongVersion = R"({"schema":"planet.PlanetDescriptor","version":2,"data":{}})";

        for (const std::string_view text : { std::string_view{ "" }, std::string_view{ "[1]" },
                                            std::string_view{ "{\"schema\":" },
                                            std::string_view{ wrongSchema },
                                            std::string_view{ wrongVersion } })
        {
            const planet::DescriptorResult result = planet::ParsePlanetDescriptor(text);
            ASSERT_EQ(result.Issues.size(), 1u) << text;
            EXPECT_EQ(result.Issues.front().Kind, DescriptorIssueKind::BadDocument);
        }

        const planet::DescriptorResult absent = planet::LoadPlanetDescriptor("no_such_world.json");
        ASSERT_EQ(absent.Issues.size(), 1u);
        EXPECT_EQ(absent.Issues.front().Kind, DescriptorIssueKind::FileNotReadable);
        EXPECT_TRUE(absent.Issues.front().Message.contains("no_such_world.json"));
    }

    // An editor changes the struct directly, so the struct needs the same checks as a file.
    TEST(DescriptorFileTests, AChangedStructIsCheckedToo)
    {
        planet::PlanetDescriptor world{};
        EXPECT_TRUE(planet::FindDescriptorIssues(world).empty());

        world.Body.Radius = planet::Length{ 3.0, planet::LengthUnit::Invalid };
        world.Orbit.Eccentricity = std::numeric_limits<double>::quiet_NaN();
        const std::vector<planet::DescriptorIssue> issues = planet::FindDescriptorIssues(world);

        ASSERT_EQ(issues.size(), 2u);
        EXPECT_EQ(issues[0].Field, "Orbit.Eccentricity");
        EXPECT_EQ(issues[1].Field, "Body.Radius");
        EXPECT_EQ(issues[1].Kind, DescriptorIssueKind::MissingUnits);
    }

    TEST(DescriptorFileTests, AWrittenWorldReadsBackTheSame)
    {
        planet::PlanetDescriptor world{};
        world.Name = "a { strange } \"name\"";
        world.Seed = 4294967295u;
        world.Orbit.Spin = planet::SpinKind::LockedToPlanet;
        world.Orbit.Year = planet::Duration{ 0.1 + 0.2, planet::DurationUnit::Year };
        world.Body.Radius = planet::Length{ 1.0 / 3.0, planet::LengthUnit::EarthRadius };
        world.Crust.Regime = planet::TectonicRegime::StagnantLid;
        world.Art.BiomeCount = 3;
        world.Controls.Relief = 0.1 + 0.2;

        const std::string text = planet::WritePlanetDescriptor(world);
        const planet::DescriptorResult result = planet::ParsePlanetDescriptor(text);

        EXPECT_TRUE(result.Succeeded()) << Describe(result);
        EXPECT_TRUE(result.EarthFields.empty());
        EXPECT_TRUE(result.Descriptor == world);
        EXPECT_TRUE(text.contains(R"("units": "earth_radius" })")) << text;
    }

    TEST(DescriptorFileTests, ARunHandsItsPlanetToTheNextStage)
    {
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "planet_record_test.json";
        const auto writeFile = [&file](std::string_view text)
        {
            std::ofstream{ file, std::ios::binary | std::ios::trunc } << text;
        };
        planet::PlanetDescriptor world{};
        world.Name = "small";
        world.Body.Radius = planet::Length{ 0.6, planet::LengthUnit::EarthRadius };

        writeFile(std::format(R"({{ "order": 6, "{}": {} }})",
                              planet::k_PlanetRecordMember,
                              planet::WritePlanetDescriptor(world)));
        const std::optional<planet::DescriptorResult> recorded = planet::LoadRecordedPlanet(file);
        ASSERT_TRUE(recorded.has_value());
        EXPECT_TRUE(recorded->Succeeded()) << Describe(*recorded);
        EXPECT_TRUE(recorded->Descriptor == world);

        writeFile(R"({ "order": 6 })");
        EXPECT_FALSE(planet::LoadRecordedPlanet(file).has_value());

        writeFile(R"({ "planet": { "radius_km": 3000 } })");
        const std::optional<planet::DescriptorResult> broken = planet::LoadRecordedPlanet(file);
        ASSERT_TRUE(broken.has_value());
        EXPECT_FALSE(broken->Succeeded());

        std::filesystem::remove(file);
        const std::optional<planet::DescriptorResult> absent = planet::LoadRecordedPlanet(file);
        ASSERT_TRUE(absent.has_value());
        EXPECT_FALSE(absent->Succeeded());
    }

    TEST(DescriptorFileTests, TheEarthFileContainsEveryFieldAndIsEarth)
    {
        const std::filesystem::path file = std::filesystem::path{ PLANET_WORLDS_DIR } / "earth.json";
        const planet::DescriptorResult result = planet::LoadPlanetDescriptor(file);

        ASSERT_TRUE(result.Succeeded()) << Describe(result);
        EXPECT_TRUE(result.EarthFields.empty()) << "for example " << result.EarthFields.front();
        EXPECT_TRUE(result.Descriptor == planet::PlanetDescriptor{});

        // the file also shows the layout that the writer gives to every other world
        const std::string text = planet::WritePlanetDescriptor(planet::PlanetDescriptor{});
        const std::string onDisk = ReadText(file);
        EXPECT_EQ(StripBlankEnds(onDisk), StripBlankEnds(text));
    }

    TEST(DescriptorFileTests, AShortFileListsTheFieldsThatStayEarth)
    {
        const std::filesystem::path file = std::filesystem::path{ PLANET_WORLDS_DIR } / "our_planet.json";
        const planet::DescriptorResult result = planet::LoadPlanetDescriptor(file);

        ASSERT_TRUE(result.Succeeded()) << Describe(result);
        EXPECT_EQ(result.Descriptor.Seed, 804129517u);
        EXPECT_EQ(planet::MakePlanetConstants(result.Descriptor).ObliquityDeg, 35.0);
        EXPECT_TRUE(std::ranges::contains(result.EarthFields, "Body"));
        EXPECT_TRUE(std::ranges::contains(result.EarthFields, "Orbit.Rotation"));
        EXPECT_FALSE(std::ranges::contains(result.EarthFields, "Orbit.Obliquity"));
    }
}
