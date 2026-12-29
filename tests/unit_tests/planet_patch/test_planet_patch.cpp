#include <gtest/gtest.h>

#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "BasinRim.hpp"
#include "ContinuumArchive.hpp"
#include "DescriptorFile.hpp"
#include "PatchIo.hpp"
#include "PatchKinds.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include "RecipeTable.hpp"
#include "RockCracks.hpp"
#include "async/Scheduler.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <vector>

namespace
{
    using namespace planet::patch;
    using StorageIntent = foundation::io::MappedFile::StorageIntent;

    TEST(PlanetPatchTests, ConnectedOceanSphereSeparatesEnclosedRiftBasin)
    {
        const uint32_t order = 3u;
        const int32_t nCells = static_cast<int32_t>(geo::HealpixPixelCount(order));
        std::vector<float> thickness(static_cast<size_t>(nCells), 36.0f);
        std::vector<float> elev(static_cast<size_t>(nCells), 1.0f);

        // Northern hemisphere (z > 0.3): open ocean (thin crust, elev = -3 km)
        // Southern polar cap (z < -0.85): enclosed below-sea rift basin (thick crust 30 km, elev = -0.5 km)
        int32_t expectedOcean = 0;
        int32_t expectedBasin = 0;

        for (int32_t i = 0; i < nCells; ++i)
        {
            const math::Double3 dir = geo::HealpixPixelCenter(static_cast<uint64_t>(i), order);

            if (dir.z > 0.3)
            {
                thickness[static_cast<size_t>(i)] = 5.0f;
                elev[static_cast<size_t>(i)] = -3.0f;
                ++expectedOcean;
            }
            else if (dir.z < -0.85)
            {
                thickness[static_cast<size_t>(i)] = 30.0f;
                elev[static_cast<size_t>(i)] = -0.5f;
                ++expectedBasin;
            }
        }

        std::vector<uint8_t> connected;
        const ConnectedOceanStats stats = FloodConnectedOceanSphere(order, thickness, elev, 20.0f, connected);

        EXPECT_EQ(stats.ConnectedOceanCells, expectedOcean);
        EXPECT_EQ(stats.EnclosedBasinCells, expectedBasin);
        EXPECT_GT(expectedBasin, 0);

        for (int32_t i = 0; i < nCells; ++i)
        {
            const math::Double3 dir = geo::HealpixPixelCenter(static_cast<uint64_t>(i), order);

            if (dir.z > 0.3)
            {
                EXPECT_EQ(connected[static_cast<size_t>(i)], 1u);
            }
            else
            {
                EXPECT_EQ(connected[static_cast<size_t>(i)], 0u);
            }
        }
    }

    TEST(PlanetPatchTests, ConnectedOceanPatchDropsInteriorPond)
    {
        const int32_t w = 9;
        const int32_t h = 9;
        std::vector<float> raw(static_cast<size_t>(w * h), 0.0f);

        // Top-left 2x2 touches border -> stays ocean (4 cells)
        raw[0 * w + 0] = 1.0f;
        raw[0 * w + 1] = 1.0f;
        raw[1 * w + 0] = 1.0f;
        raw[1 * w + 1] = 1.0f;

        // Center 3x3 pond is enclosed -> becomes inland basin (9 cells)
        for (int32_t y = 3; y <= 5; ++y)
        {
            for (int32_t x = 3; x <= 5; ++x)
            {
                raw[static_cast<size_t>(y * w + x)] = 1.0f;
            }
        }

        std::vector<float> connected;
        const ConnectedOceanStats stats = FloodConnectedOceanPatch(w, h, raw, connected);

        EXPECT_EQ(stats.TotalBelowSeaCells, 13);
        EXPECT_EQ(stats.ConnectedOceanCells, 4);
        EXPECT_EQ(stats.EnclosedBasinCells, 9);
        EXPECT_FLOAT_EQ(connected[0], 1.0f);
        EXPECT_FLOAT_EQ(connected[4 * w + 4], 0.0f);
    }

    TEST(PlanetPatchTests, SampleGnomonicPatchMatchesSmoothSphericalField)
    {
        const uint32_t order = 5u;
        const int32_t nCells = static_cast<int32_t>(geo::HealpixPixelCount(order));
        ContinuumFrameData frame{};
        frame.Order = order;
        frame.CellCount = nCells;
        frame.TimeMy = 100.0;
        frame.DtMy = 5.0;
        frame.CellKm = std::sqrt((4.0 * std::numbers::pi * 6371.0 * 6371.0) / static_cast<double>(nCells));
        frame.ElevationAboveSeaKm.resize(static_cast<size_t>(nCells));
        frame.UpliftMmYr.assign(static_cast<size_t>(nCells), 0.5f);
        frame.ThicknessKm.assign(static_cast<size_t>(nCells), 40.0f);
        frame.KMult.assign(static_cast<size_t>(nCells), 1.0f);

        for (int32_t i = 0; i < nCells; ++i)
        {
            const math::Double3 d = geo::HealpixPixelCenter(static_cast<uint64_t>(i), order);
            frame.ElevationAboveSeaKm[static_cast<size_t>(i)] = static_cast<float>(2.0 + 1.5 * d.z + 0.5 * d.x);
        }

        PatchGridSpec spec{};
        spec.CenterLatDeg = 25.0;
        spec.CenterLonDeg = 45.0;
        spec.SizeKm = 400.0;
        spec.InnerPx = 32;
        spec.MarginPx = 8;
        spec.InflowContext = 0.0;

        PatchResult<PatchGrid2D> res = SampleGnomonicPatch(frame, spec);
        ASSERT_TRUE(res.has_value());

        const PatchGrid2D& patch = *res;
        EXPECT_EQ(patch.Width, 48);
        EXPECT_EQ(patch.Height, 48);

        // Verify center pixel matches analytical elevation within ~15 m
        const int32_t c = (patch.Height / 2) * patch.Width + (patch.Width / 2);
        const double latR = static_cast<double>(patch.LatDeg[static_cast<size_t>(c)]) * (std::numbers::pi / 180.0);
        const double lonR = static_cast<double>(patch.LonDeg[static_cast<size_t>(c)]) * (std::numbers::pi / 180.0);
        const double exactM = (2.0 + 1.5 * std::sin(latR) + 0.5 * std::cos(latR) * std::cos(lonR)) * 1000.0;
        EXPECT_NEAR(static_cast<double>(patch.StartM[static_cast<size_t>(c)]), exactM, 20.0);
    }

    // The erosion knows the planet only from patch_meta.json, so a patch that loses it silently becomes a piece of Earth.
    TEST(PlanetPatchTests, APatchHandsThePlanetOnAndUsesItsRadius)
    {
        const uint32_t order = 4u;
        const size_t cellCount = static_cast<size_t>(geo::HealpixPixelCount(order));
        planet::PlanetDescriptor world{};
        world.Name = "small";
        world.Body.Radius = planet::Length{ 0.5, planet::LengthUnit::EarthRadius };
        ContinuumFrameData frame{};
        frame.Order = order;
        frame.CellCount = static_cast<int32_t>(cellCount);
        frame.CellKm = 200.0;
        frame.ElevationAboveSeaKm.assign(cellCount, 1.0f);
        frame.UpliftMmYr.assign(cellCount, 0.5f);
        frame.ThicknessKm.assign(cellCount, 40.0f);
        frame.KMult.assign(cellCount, 1.0f);
        PatchGridSpec spec{};
        spec.SizeKm = 400.0;
        spec.InnerPx = 32;
        spec.MarginPx = 0;
        spec.InflowContext = 0.0;

        const PatchResult<PatchGrid2D> onEarth = SampleGnomonicPatch(frame, spec);
        frame.Planet = world;
        frame.PlanetRadiusKm = 0.5 * 6371.0;
        const PatchResult<PatchGrid2D> onSmall = SampleGnomonicPatch(frame, spec);
        ASSERT_TRUE(onEarth.has_value());
        ASSERT_TRUE(onSmall.has_value());

        // the same kilometers are twice the angle on half the radius
        const double earthDeg = static_cast<double>(onEarth->LatDeg.front() - onEarth->LatDeg.back());
        const double smallDeg = static_cast<double>(onSmall->LatDeg.front() - onSmall->LatDeg.back());
        EXPECT_NEAR(smallDeg / earthDeg, 2.0, 0.01);

        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "dd_patch_planet_test";
        ASSERT_EQ(WritePatchDirectory(folder, *onEarth, "run"), PatchError::Success);
        EXPECT_FALSE(planet::LoadRecordedPlanet(folder / "patch_meta.json").has_value());
        ASSERT_EQ(WritePatchDirectory(folder, *onSmall, "run"), PatchError::Success);
        const std::optional<planet::DescriptorResult> recorded =
            planet::LoadRecordedPlanet(folder / "patch_meta.json");
        ASSERT_TRUE(recorded.has_value());
        EXPECT_TRUE(recorded->Descriptor == world);
        std::filesystem::remove_all(folder);
    }

    TEST(PlanetPatchTests, AStackFollowsTheCoverOfItsTerrane)
    {
        TerraneFacts facts{};
        facts.Id = 4711;
        facts.Cells = 500;
        facts.FoldShortening = 0.4;
        facts.Broken = 1.0;
        facts.FamilyShare[static_cast<size_t>(geo::RockFamily::Metamorphic)] = 0.6;
        facts.FamilyShare[static_cast<size_t>(geo::RockFamily::ShaleSlate)] = 0.4;
        facts.WarmShelfM = 900.0;
        facts.CoolShelfM = 100.0;
        facts.DesertM = 30.0;
        const TerraneStack warm = BuildTerraneStack(facts);

        EXPECT_EQ(warm.Kind, StackKind::CarbonatePlatform);
        EXPECT_EQ(warm.Stack.Basement.Family, geo::RockFamily::Metamorphic);
        EXPECT_EQ(warm.Stack.Bands.Rock.Family, geo::RockFamily::ShaleSlate);
        EXPECT_NEAR(warm.Structure.BandShare, 0.4, 1.0e-9);
        EXPECT_LT(warm.Stack.LayerCount, geo::k_StrataMaxLayers);

        // the same terrane gives the same rock in every patch
        const TerraneStack again = BuildTerraneStack(facts);
        EXPECT_EQ(warm.Params.Seed, again.Params.Seed);
        EXPECT_EQ(warm.Params.Datum_m, again.Params.Datum_m);

        facts.WarmShelfM = 100.0;
        facts.CoolShelfM = 900.0;
        const TerraneStack cold = BuildTerraneStack(facts);
        EXPECT_EQ(cold.Kind, StackKind::ColdShelf);

        // another cover on the same terrane: other layers, the same basement and faults
        const TerraneStack warmPart = WithKind(cold, StackKind::CarbonatePlatform);
        EXPECT_EQ(warmPart.Stack.Layers[0].Family, geo::RockFamily::Limestone);
        EXPECT_EQ(warmPart.Stack.LayerCount, warm.Stack.LayerCount);
        EXPECT_EQ(warmPart.Params.Datum_m, warm.Params.Datum_m);
        EXPECT_EQ(warmPart.Stack.Basement.Family, cold.Stack.Basement.Family);
        EXPECT_EQ(warmPart.Params.Seed, cold.Params.Seed);
        EXPECT_NE(StackId(facts.Id, warmPart.Kind), StackId(facts.Id, cold.Kind));
        EXPECT_NE(StackId(facts.Id, StackKind::VolcanicPile), StackId(facts.Id + 1, StackKind::Invalid));
        facts.WarmShelfM = 5.0;
        facts.CoolShelfM = 0.0;
        facts.DesertM = 40.0;
        EXPECT_EQ(BuildTerraneStack(facts).Kind, StackKind::RedBeds);
        facts.FamilyShare = {};
        facts.FamilyShare[static_cast<size_t>(geo::RockFamily::MaficVolcanic)] = 0.9;
        facts.LipKm = 8.0;
        EXPECT_EQ(BuildTerraneStack(facts).Kind, StackKind::Traps);
    }

    // An arc on a meridian, a hot spot under thick crust, one under thin crust, and an arc that went out long ago.
    TEST(PlanetPatchTests, EachKindOfVolcanoComesFromItsSource)
    {
        ContinuumFrameData frame{};
        frame.Order = 6u;
        frame.CellCount = static_cast<int32_t>(geo::HealpixPixelCount(frame.Order));
        frame.TimeMy = 425.0;
        frame.VolcSource.assign(static_cast<size_t>(frame.CellCount), 0.0f);
        frame.LastEruptionMy.assign(static_cast<size_t>(frame.CellCount), -1.0f);
        frame.ThicknessKm.assign(static_cast<size_t>(frame.CellCount), 36.0f);
        const math::Double3 thick = math::Double3{ -1.0, 0.0, 0.3 }.Normalized();
        const math::Double3 thin = math::Double3{ -1.0, 0.0, -0.3 }.Normalized();

        for (int32_t cell = 0; cell < frame.CellCount; ++cell)
        {
            const size_t i = static_cast<size_t>(cell);
            const math::Double3 place = geo::HealpixPixelCenter(static_cast<uint64_t>(cell), frame.Order);
            const bool onArc = place.x > 0.3 && std::abs(place.y) < 0.012;
            const bool onOldArc = place.y > 0.3 && std::abs(place.x) < 0.012;
            const bool onThick = place.Dot(thick) > 0.999;
            const bool onThin = place.Dot(thin) > 0.999;
            frame.VolcSource[i] = (onArc || onOldArc) ? 1.0f : ((onThick || onThin) ? 2.0f : 0.0f);
            frame.LastEruptionMy[i] = onOldArc ? 380.0f : ((onArc || onThick || onThin) ? 425.0f : -1.0f);
            frame.ThicknessKm[i] = onThin ? 9.0f : 36.0f;
        }

        const std::vector<Eruption> eruptions = PlanEruptions(frame, 25.0);
        std::vector<math::Double3> arcSites;
        int32_t cones = 0;
        int32_t calderas = 0;
        int32_t shields = 0;

        for (const Eruption& eruption : eruptions)
        {
            EXPECT_GT(eruption.EndMy, 0.0);
            EXPECT_GT(eruption.VolumeKm3, 0.0);
            EXPECT_LT(std::abs(eruption.Direction.x) < 0.25 ? 1.0 : 0.0, 0.5) << "the old arc must stay quiet";

            if (eruption.Kind == EruptionKind::Stratovolcano)
            {
                ++cones;
                EXPECT_LT(std::abs(eruption.Direction.y), 0.03);
            }

            calderas += (eruption.Kind == EruptionKind::AshFlow) ? 1 : 0;
            shields += (eruption.Kind == EruptionKind::Shield) ? 1 : 0;
            EXPECT_EQ(eruption.SinkM > 0.0, eruption.Kind == EruptionKind::AshFlow);
        }

        EXPECT_GT(calderas, 0);
        EXPECT_GT(shields, 0);
        // 145 degrees of arc hold about 160 sites, 65 to 130 km apart, with many eruptions in 25 My
        EXPECT_GT(cones, 1000);

        const std::vector<Eruption> again = PlanEruptions(frame, 25.0);
        ASSERT_EQ(again.size(), eruptions.size());
        EXPECT_EQ(again.back().StartMy, eruptions.back().StartMy);
        EXPECT_EQ(again.back().VolumeKm3, eruptions.back().VolumeKm3);
    }

    TEST(PlanetPatchTests, TheClockCountsDryLowlandInTheDesertBelt)
    {
        constexpr uint32_t k_Order = 3u;
        const size_t cells = geo::HealpixPixelCount(k_Order);
        std::vector<float> id(cells, 5.0f);
        std::vector<float> thickness(cells, 35.0f);
        std::vector<float> height(cells, 3.0f);
        double desertCells = 0.0;
        double crustCells = 0.0;

        for (size_t cell = 0u; cell < cells; ++cell)
        {
            const double latDeg = std::abs(std::asin(geo::HealpixPixelCenter(cell, k_Order).z)) * 180.0 / std::numbers::pi;
            const bool isShelf = (cell % 2u) == 0u;
            // sea level stands at -0.5 km
            height[cell] = isShelf ? -0.7f : -0.2f;
            // thin crust is ocean floor and does not count
            thickness[cell] = (cell % 5u == 0u) ? 7.0f : 35.0f;

            if (thickness[cell] > 20.0f)
            {
                crustCells += 1.0;
                desertCells += (!isShelf && latDeg > 15.0 && latDeg < 35.0) ? 1.0 : 0.0;
            }
        }

        // a run that goes on starts with the time that it had
        std::vector<double> before(k_TerraneIdCount, 0.0);
        before[5u] = 7.0;
        DesertClock clock{ k_Order, before };
        clock.Add(id, thickness, height, -0.5, 10.0);
        clock.Add(id, thickness, height, -0.5, 6.0);
        const double expected = 7.0 + (16.0 * desertCells / crustCells);
        EXPECT_GT(desertCells, 0.0);
        EXPECT_NEAR(clock.MyByTerrane()[5u], expected, 1.0e-9);
        EXPECT_EQ(clock.MyByTerrane()[6u], 0.0);

        std::vector<float> perCell(cells, -1.0f);
        clock.WriteCells(id, thickness, perCell);
        EXPECT_EQ(perCell[0], 0.0f);
        EXPECT_FLOAT_EQ(perCell[1], static_cast<float>(expected));
    }

    // One terrane can have limestone at its warm end and shale at its cold one
    TEST(PlanetPatchTests, TheKindOfCoverIsLocal)
    {
        const std::vector<float> warm{ 900.0f, 100.0f, 0.0f, 10.0f, 0.0f, 0.4f, 900.0f, 900.0f, 100.0f };
        const std::vector<float> cool{ 100.0f, 900.0f, 0.0f, 10.0f, 0.0f, 0.4f, 100.0f, 100.0f, 900.0f };
        const std::vector<float> desert{ 60.0f, 60.0f, 60.0f, 60.0f, 60.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        const std::vector<float> worn{ 0.0f, 0.0f, 0.0f, 0.03f, 6.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        const std::vector<float> none(9u, 0.0f);
        const CoverLayers layers
        {
            .WarmShelfM = warm,
            .CoolShelfM = cool,
            .DesertM = desert,
            .FillKm = none,
            .LavaKm = none,
            .WornKm = worn,
        };
        const std::vector<StackKind> expected
        {
            StackKind::CarbonatePlatform,
            StackKind::ColdShelf,
            StackKind::RedBeds,
            // 30 m of sand are left on 20 m of shelf rock
            StackKind::RedBeds,
            // worn to the basement
            StackKind::Invalid,
            StackKind::Invalid,
            StackKind::CarbonatePlatform,
            StackKind::CarbonatePlatform,
            StackKind::ColdShelf,
        };
        EXPECT_EQ(CoverKinds(layers), expected);
    }

    // One basin across the edge of the desert belt: its dry half holds red beds, and the limestone under it stays limestone.
    TEST(PlanetPatchTests, DryBasinsHoldRedBeds)
    {
        constexpr uint32_t k_Order = 6u;
        constexpr float k_TerraneId = 5.0f;
        const size_t cells = geo::HealpixPixelCount(k_Order);
        ContinuumFrameData frame{};
        frame.Order = k_Order;
        frame.CellCount = static_cast<int32_t>(cells);
        frame.CellKm = 102.0;
        frame.ElevationAboveSeaKm.assign(cells, 0.5f);
        frame.UpliftMmYr.assign(cells, 0.0f);
        frame.ThicknessKm.assign(cells, 36.0f);
        frame.KMult.assign(cells, 1.0f);
        frame.WarmShelfM.assign(cells, 900.0f);
        frame.CoolShelfM.assign(cells, 0.0f);
        frame.DesertM.assign(cells, 60.0f);
        frame.ExhumationKm.assign(cells, 1.0f);
        frame.BasinFillKm.assign(cells, 0.5f);
        frame.LipKm.assign(cells, 0.2f);
        frame.TerraneId.assign(cells, k_TerraneId);
        frame.DryBasin = DesertBelt(k_Order);
        PatchGridSpec spec{};
        spec.CenterLatDeg = 35.0;
        spec.SizeKm = 2000.0;
        spec.InnerPx = 64;
        spec.MarginPx = 0;
        spec.InflowContext = 0.0;
        PatchResult<PatchGrid2D> cut = SampleGnomonicPatch(frame, spec);
        ASSERT_TRUE(cut.has_value());
        DeriveTerraneRock(frame, spec, *cut);

        const float limestone = static_cast<float>(StackId(5, StackKind::CarbonatePlatform));
        const float redBeds = static_cast<float>(StackId(5, StackKind::RedBeds));
        ASSERT_EQ(cut->FillStackId.size(), cut->StackId.size());
        int32_t dry = 0;
        int32_t wet = 0;

        for (size_t i = 0u; i < cut->StackId.size(); ++i)
        {
            EXPECT_EQ(cut->StackId[i], limestone);
            EXPECT_NEAR(cut->CoverM[i], 1600.0f, 0.1f);
            EXPECT_NEAR(cut->CoverFillM[i], 500.0f, 0.1f);

            // the edge bends, and a cell of the planet is one degree wide
            if (cut->LatDeg[i] < 32.0f)
            {
                ++dry;
                EXPECT_EQ(cut->FillStackId[i], redBeds);
            }
            else if (cut->LatDeg[i] > 38.0f)
            {
                ++wet;
                EXPECT_EQ(cut->FillStackId[i], 0.0f);
            }
        }

        EXPECT_GT(dry, 100);
        EXPECT_GT(wet, 100);
        ASSERT_EQ(cut->Strata.size(), 2u);
        EXPECT_EQ(cut->Strata[0].Kind, StackKind::CarbonatePlatform);
        EXPECT_EQ(cut->Strata[1].Kind, StackKind::RedBeds);
        // the same beds in every patch, and the same basement under them
        EXPECT_EQ(cut->Strata[0].Params.Seed, cut->Strata[1].Params.Seed);
    }

    // Three basins across the edge of the belt at 35 degrees: most of the first is dry, most of the second is wet, and
    // the third is wet by area but has most of its fill in the dry part. A fourth has no neighbour in the belt.
    TEST(PlanetPatchTests, AWholeBasinHasOneKindOfFill)
    {
        constexpr uint32_t k_Order = 6u;
        const size_t cells = geo::HealpixPixelCount(k_Order);
        std::vector<float> fill(cells, 0.0f);
        std::vector<uint8_t> ocean(cells, 0u);
        std::vector<int32_t> basinOf(cells, -1);
        const std::array<std::array<double, 2>, 4> latRange{ { { 24.0, 38.0 }, { 32.0, 46.0 }, { 31.0, 42.0 }, { 50.0, 60.0 } } };

        for (size_t cell = 0u; cell < cells; ++cell)
        {
            const math::Double3 at = geo::HealpixPixelCenter(cell, k_Order);
            const double latDeg = std::asin(at.z) * 180.0 / std::numbers::pi;
            const double lonDeg = (std::atan2(at.y, at.x) * 180.0 / std::numbers::pi) + 180.0;
            const size_t basin = static_cast<size_t>(lonDeg / 90.0) % 4u;
            const double inside = lonDeg - (90.0 * std::floor(lonDeg / 90.0));

            if (inside > 20.0 && inside < 50.0 && latDeg > latRange[basin][0] && latDeg < latRange[basin][1])
            {
                basinOf[cell] = static_cast<int32_t>(basin);
                fill[cell] = (basin == 2u && latDeg < 35.0) ? 2.0f : 0.5f;
            }
        }

        const std::vector<float> belt = DesertBelt(k_Order);
        const std::vector<float> dry = DryBasins(k_Order, fill, ocean);
        const std::array<float, 4> expected{ 1.0f, 0.0f, 1.0f, 0.0f };
        std::array<int32_t, 4> changed{};

        for (size_t cell = 0u; cell < cells; ++cell)
        {
            int32_t basin = basinOf[cell];

            for (const int64_t neighbor : geo::HealpixNeighbors8(cell, k_Order))
            {
                basin = (basin < 0 && neighbor >= 0) ? basinOf[static_cast<size_t>(neighbor)] : basin;
            }

            const float want = (basin < 0) ? belt[cell] : expected[static_cast<size_t>(basin)];
            EXPECT_EQ(dry[cell], want) << cell;

            if (basin >= 0 && belt[cell] != dry[cell])
            {
                ++changed[static_cast<size_t>(basin)];
            }
        }

        // the belt alone cuts the first three
        EXPECT_GT(changed[0], 10);
        EXPECT_GT(changed[1], 10);
        EXPECT_GT(changed[2], 10);
        EXPECT_EQ(changed[3], 0);

        // fill under the sea joins no basin
        std::ranges::fill(ocean, uint8_t{ 1u });
        EXPECT_EQ(DryBasins(k_Order, fill, ocean), belt);
    }

    TEST(PlanetPatchTests, TheDesertBeltIsTheSameNorthAndSouth)
    {
        constexpr uint32_t k_Order = 5u;
        const std::vector<float> belt = DesertBelt(k_Order);
        ASSERT_EQ(belt.size(), geo::HealpixPixelCount(k_Order));

        for (size_t cell = 0u; cell < belt.size(); ++cell)
        {
            const double z = geo::HealpixPixelCenter(cell, k_Order).z;
            const double latDeg = std::abs(std::asin(z)) * 180.0 / std::numbers::pi;
            EXPECT_EQ(belt[cell], (latDeg > 15.0 && latDeg < 35.0) ? 1.0f : 0.0f) << latDeg;
        }
    }

    // Folds that run in circles around a point outside the patch, as in a curved mountain range.
    struct CurvedRange
    {
        FoldDirections Directions;
        std::vector<float> Shortening;
        std::vector<float> TerraneId;
        std::vector<TerraneStack> Stacks;

        CurvedRange(int32_t size, double dx_m)
        {
            const size_t cells = static_cast<size_t>(size) * static_cast<size_t>(size);
            const double cornerM = -0.5 * dx_m * static_cast<double>(size);
            Directions = FoldDirections{ .Width = size, .Height = size, .DxM = dx_m, .OriginM = { cornerM, cornerM }, .Cos2 = std::vector<float>(cells), .Sin2 = std::vector<float>(cells) };
            Shortening.assign(cells, 0.4f);
            TerraneId.assign(cells, 12.0f);

            for (size_t i = 0u; i < cells; ++i)
            {
                const double angle = CircleAngle(PlaceOf(i));
                Directions.Cos2[i] = static_cast<float>(0.6 * std::cos(2.0 * angle));
                Directions.Sin2[i] = static_cast<float>(0.6 * std::sin(2.0 * angle));
            }

            TerraneFacts facts{};
            facts.Id = 12;
            facts.Cells = 300;
            facts.FoldShortening = 0.4;
            facts.Broken = 1.0;
            facts.FamilyShare[static_cast<size_t>(geo::RockFamily::Metamorphic)] = 0.7;
            facts.FamilyShare[static_cast<size_t>(geo::RockFamily::ShaleSlate)] = 0.3;
            Stacks.push_back(BuildTerraneStack(facts));
        }

        [[nodiscard]] std::array<double, 2> PlaceOf(size_t cell) const
        {
            const size_t width = static_cast<size_t>(Directions.Width);
            return { Directions.OriginM[0] + (static_cast<double>(cell % width) * Directions.DxM), Directions.OriginM[1] + (static_cast<double>(cell / width) * Directions.DxM) };
        }

        [[nodiscard]] static double CircleAngle(std::array<double, 2> place)
        {
            return std::atan2(place[1] - 500000.0, place[0] - 300000.0) + (0.5 * std::numbers::pi);
        }
    };

    TEST(PlanetPatchTests, BandsCurveWithTheFolds)
    {
        CurvedRange range{ 192, 2500.0 };
        const FoldFields fields = BuildFoldFields(range.Directions, range.Shortening, {}, range.TerraneId, range.Stacks);
        const size_t width = 192u;
        double along = 0.0;
        double across = 0.0;
        double under = 0.0;
        double nearFault = 0.0;
        double cells = 0.0;

        for (size_t y = 16u; y < width - 16u; ++y)
        {
            for (size_t x = 16u; x < width - 16u; ++x)
            {
                const size_t i = (y * width) + x;
                const double slopeX = static_cast<double>(fields.Band[i + 1u] - fields.Band[i - 1u]);
                const double slopeY = static_cast<double>(fields.Band[i + width] - fields.Band[i - width]);
                const double angle = CurvedRange::CircleAngle(range.PlaceOf(i));
                along += std::pow((slopeX * std::cos(angle)) + (slopeY * std::sin(angle)), 2.0);
                across += std::pow((slopeY * std::cos(angle)) - (slopeX * std::sin(angle)), 2.0);
                under += (static_cast<double>(fields.Band[i]) < range.Stacks[0].Stack.Bands.Threshold) ? 1.0 : 0.0;
                nearFault += (fields.FaultM[i] < 1000.0f) ? 1.0 : 0.0;
                cells += 1.0;
            }
        }

        // the noise changes at least three times faster across the folds than along them, everywhere on the curve
        EXPECT_GT(across / along, 9.0);
        EXPECT_NEAR(under / cells, 0.3, 0.06);
        EXPECT_GT(nearFault / cells, 0.05);
        EXPECT_LT(nearFault / cells, 0.35);
    }

    TEST(PlanetPatchTests, ParentAndPatchDrawTheSameBands)
    {
        CurvedRange coarse{ 96, 5000.0 };
        CurvedRange fine{ 192, 2500.0 };
        const FoldFields parent = BuildFoldFields(coarse.Directions, coarse.Shortening, {}, coarse.TerraneId, coarse.Stacks);
        const FoldFields patch = BuildFoldFields(fine.Directions, fine.Shortening, {}, fine.TerraneId, fine.Stacks);
        double both = 0.0;
        double parentSquares = 0.0;
        double patchSquares = 0.0;

        for (size_t y = 8u; y < 88u; ++y)
        {
            for (size_t x = 8u; x < 88u; ++x)
            {
                // the two grids share their corner, so every second cell of the patch lies on a cell of the parent
                const double a = static_cast<double>(parent.Band[(y * 96u) + x]);
                const double b = static_cast<double>(patch.Band[(2u * y * 192u) + (2u * x)]);
                both += a * b;
                parentSquares += a * a;
                patchSquares += b * b;
            }
        }

        EXPECT_EQ(coarse.Stacks[0].Stack.Bands.Threshold, fine.Stacks[0].Stack.Bands.Threshold);
        EXPECT_GT(both / std::sqrt(parentSquares * patchSquares), 0.95);
    }

    TEST(PlanetPatchTests, FoldsGrowOnlyWhereTheCrustIsSqueezed)
    {
        CurvedRange range{ 96, 5000.0 };
        const size_t width = 96u;
        std::vector<float> squeeze(range.TerraneId.size(), 0.0f);

        // the right half is squeezed by 1 % per My
        for (size_t i = 0u; i < squeeze.size(); ++i)
        {
            squeeze[i] = ((i % width) >= (width / 2u)) ? 0.01f : 0.0f;
        }

        // no faults, so the lift is the folds alone
        range.Stacks[0].Structure.FaultThrowM = 0.0;
        const FoldFields fields = BuildFoldFields(range.Directions, range.Shortening, squeeze, range.TerraneId, range.Stacks);
        double sumSquares = 0.0;
        double cells = 0.0;

        for (size_t i = 0u; i < squeeze.size(); ++i)
        {
            if (squeeze[i] == 0.0f)
            {
                EXPECT_EQ(fields.GrowthMPerYr[i], 0.0f);
                continue;
            }

            // an arch in the rock rises and a trough sinks, both by 25 times the squeeze
            const double want = 1.0e-8 * 25.02 * static_cast<double>(fields.LiftM[i]);
            EXPECT_NEAR(static_cast<double>(fields.GrowthMPerYr[i]), want, (0.002 * std::abs(want)) + 1.0e-12);
            sumSquares += static_cast<double>(fields.GrowthMPerYr[i]) * static_cast<double>(fields.GrowthMPerYr[i]);
            cells += 1.0;
        }

        EXPECT_GT(1000.0 * std::sqrt(sumSquares / cells), 0.05);
    }

    TEST(PlanetPatchTests, ASeamKeepsItsTotalOnACoarseGrid)
    {
        // two terranes that meet at one straight line: the extra softness summed across it is the same for both cell sizes
        const auto softnessAcross = [](int32_t size, double dx_m) -> double
        {
            std::vector<float> id(static_cast<size_t>(size * size), 1.0f);

            for (size_t i = 0u; i < id.size(); ++i)
            {
                id[i] = (static_cast<int32_t>(i) % size < size / 2) ? 1.0f : 2.0f;
            }

            const std::vector<float> factors = SeamFactors(id, {}, size, size, dx_m, 1.0);
            double sum = 0.0;

            for (int32_t x = 0; x < size; ++x)
            {
                sum += dx_m * static_cast<double>(factors[static_cast<size_t>(((size / 2) * size) + x)] - 1.0f);
            }

            return sum;
        };

        const double fine = softnessAcross(64, 625.0);
        EXPECT_GT(fine, 3000.0);
        EXPECT_NEAR(softnessAcross(16, 5000.0) / fine, 1.0, 0.12);
        EXPECT_NEAR(softnessAcross(32, 1250.0) / fine, 1.0, 0.05);
    }

    // The damage marker counts stretching alone, so folds must break a belt too.
    TEST(PlanetPatchTests, FoldsAndStretchingBothBreakATerrane)
    {
        const std::vector<int32_t> ids{ 1, 2, 3 };
        ContinuumFrameData frame{};
        frame.CellCount = 3;
        frame.TerraneId = { 1.0f, 2.0f, 3.0f };
        frame.ThicknessKm = { 36.0f, 60.0f, 30.0f };
        frame.ElevationAboveSeaKm = { 0.5f, 4.0f, 0.2f };
        // a quiet platform, a belt, a rift
        frame.FoldShortening = { 1.0f, 0.3f, 1.0f };
        frame.PeakDamage = { 0.0f, 0.0f, 0.9f };
        const math::Double3 east{ 0.0, 1.0, 0.0 };
        const math::Double3 north{ 0.0, 0.0, 1.0 };
        const std::vector<TerraneFacts> facts = GatherTerraneFacts(frame, ids, east, north);
        ASSERT_EQ(facts.size(), 3u);
        EXPECT_NEAR(facts[0].Broken, 0.0, 1.0e-9);
        EXPECT_NEAR(facts[1].Broken, 1.0, 1.0e-9);
        EXPECT_NEAR(facts[2].Broken, 1.0, 1.0e-9);
    }

    // The planet takes its wear off the shelf rock, the fill and the lava itself, so taking it off again removes cover that is there.
    TEST(PlanetPatchTests, TheCoverOfACellIsNotWornTwice)
    {
        const std::vector<float> warm{ 0.0f, 0.4f, 0.4f, 8.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
        const std::vector<float> cool{ 0.0f, 0.0f, 0.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        const ShelfRock shelf = ShelfRockM(warm, cool);
        EXPECT_FLOAT_EQ(shelf.WarmM[1], 400.0f);
        EXPECT_FLOAT_EQ(shelf.WarmM[2] + shelf.CoolM[2], 600.0f);
        EXPECT_FLOAT_EQ(shelf.WarmM[3], 3500.0f);
        EXPECT_FLOAT_EQ(shelf.WarmM[8], 1000.0f);

        const std::vector<float> desert(9u, 100.0f);
        const std::vector<float> fill{ 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f };
        const std::vector<float> lava{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f };
        const std::vector<float> worn{ 0.0f, 6.0f, 0.0f, 6.0f, 1.5f, 6.0f, 6.0f, 0.05f, 6.0f };
        const CoverLayers layers
        {
            .WarmShelfM = shelf.WarmM,
            .CoolShelfM = shelf.CoolM,
            .DesertM = desert,
            .FillKm = fill,
            .LavaKm = lava,
            .WornKm = worn,
        };
        const std::vector<float> net = CellCoverM(layers);
        EXPECT_FLOAT_EQ(net[0], 100.0f);
        EXPECT_FLOAT_EQ(net[1], 400.0f);
        EXPECT_FLOAT_EQ(net[4], 2000.0f);
        EXPECT_FLOAT_EQ(net[5], 1000.0f);
        EXPECT_FLOAT_EQ(net[6], 0.0f);
        EXPECT_FLOAT_EQ(net[7], 50.0f);
        EXPECT_FLOAT_EQ(net[8], 3000.0f);
    }

    TEST(PlanetPatchTests, JointsGrowWithTheColdStrain)
    {
        const std::array<float, 8> strain{ 0.0f, 0.02f, 0.2f, 2.0f, 4.0f, 0.02f, 2.0f, 0.2f };
        // the last three cells: one of land, two of sea floor
        const std::array<float, 8> thickness{ 35.0f, 35.0f, 35.0f, 35.0f, 35.0f, 35.0f, 7.0f, 7.0f };
        const std::vector<float> joints = JointsPerMetreLog10(strain, thickness, 20.0f);
        const std::array<float, 8> expected{ -1.0f, -1.0f, 0.199f, 1.398f, 1.398f, -1.0f, 1.0f, 1.0f };

        for (size_t i = 0u; i < expected.size(); ++i)
        {
            EXPECT_NEAR(joints[i], expected[i], 1.0e-3f) << i;
        }
    }

    TEST(PlanetPatchTests, OldFaultsHealAndBreakingCrustStaysFresh)
    {
        // age 0, 100 and 300 My; no belt on record; no belt, but the crust breaks now; three cells to fill the group
        const std::vector<float> lastOrogeny{ 400.0f, 300.0f, 100.0f, -1.0f, -1.0f, 400.0f, 400.0f, 400.0f };
        const std::vector<float> damage{ 0.0f, 0.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f, 0.0f };
        const std::vector<float> fresh = FaultFreshness(lastOrogeny, damage, 400.0, 100.0);
        EXPECT_FLOAT_EQ(fresh[0], 1.0f);
        EXPECT_FLOAT_EQ(fresh[1], 0.675f);
        EXPECT_FLOAT_EQ(fresh[2], 0.5125f);
        EXPECT_FLOAT_EQ(fresh[3], 0.35f);
        EXPECT_FLOAT_EQ(fresh[4], 1.0f);
    }

    TEST(PlanetPatchTests, NpyRoundTripExact)
    {
        const std::filesystem::path tmpPath = std::filesystem::temp_directory_path() / "planet_patch_roundtrip_test.npy";
        const std::vector<float> expected{ 1.5f, -2.25f, 0.0f, 42.0f, 100.5f, -999.0f };
        ASSERT_EQ(WriteNpyFloat2D(tmpPath, 2, 3, expected), PatchError::Success);

        int32_t h = 0;
        int32_t w = 0;
        PatchResult<std::vector<float>> readRes = ReadNpyFloat2D(tmpPath, h, w);
        std::filesystem::remove(tmpPath);

        ASSERT_TRUE(readRes.has_value());
        EXPECT_EQ(h, 2);
        EXPECT_EQ(w, 3);
        EXPECT_EQ(*readRes, expected);
    }

    TEST(PlanetPatchTests, ContentCompilerConnectedOceanKindRunsInExecutor)
    {
        cc::KindRegistry registry;
        ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
        ASSERT_TRUE(RegisterPatchKinds(registry).empty());
        registry.Freeze();

        cc::RecipeTable recipes;
        cc::AuthoredGraph graph;

        // Node 0: 8x8 constant -50 m height field -> all below sea and connected to border
        graph.Nodes.push_back(cc::AuthoredNode{
            .KindName = std::string{ cc::field::ConstKind::Name },
            .Params = cc::ParamsBox::Make(cc::field::ConstParams{ .Width = 8u, .Height = 8u, .Value = -50.0f }),
        });

        // Node 1: planet.ConnectedOceanPatch consuming Node 0
        graph.Nodes.push_back(cc::AuthoredNode{
            .KindName = std::string{ ConnectedOceanPatchKind::Name },
            .Params = cc::ParamsBox::Make(ConnectedOceanPatchParams{ .SeaLevelM = 0.0f }),
        });

        graph.Edges.push_back(cc::AuthoredEdge{
            .FromNode = 0u,
            .FromOutput = std::string{ cc::field::k_FieldOutput },
            .ToNode = 1u,
            .ToSlot = "Height",
        });

        const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
            cc::Ingest(graph, registry, recipes);
        ASSERT_TRUE(ingest.has_value());
        ASSERT_EQ(ingest->NodeRecipes.size(), 2u);

        foundation::Scheduler scheduler;
        cc::Executor executor{ scheduler, registry, recipes };
        {
            cc::Root root{ executor };
            root.Retarget(ingest->NodeRecipes[1], cc::Transience::Committed);

            for (int32_t tick = 0; tick < 32 && !executor.Idle(); ++tick)
            {
                scheduler.Tick();
            }

            ASSERT_TRUE(executor.Idle());
            const cc::RootView view = root.View();
            ASSERT_EQ(view.Shown, ingest->NodeRecipes[1]);
            ASSERT_EQ(view.Outputs.size(), 2u);

            const cc::Artifact& oceanArt = executor.Artifacts().Get(view.Outputs[0]);
            const cc::Artifact& basinArt = executor.Artifacts().Get(view.Outputs[1]);

            const auto oceanField = cc::field::ReadFieldArtifact(oceanArt);
            const auto basinField = cc::field::ReadFieldArtifact(basinArt);
            ASSERT_TRUE(oceanField.has_value());
            ASSERT_TRUE(basinField.has_value());
            EXPECT_EQ(oceanField->Width, 8u);
            EXPECT_EQ(oceanField->Height, 8u);
            EXPECT_FLOAT_EQ(oceanField->Samples[0], 1.0f);
            EXPECT_FLOAT_EQ(basinField->Samples[0], 0.0f);
        }

        executor.Shutdown();

        for (int32_t tick = 0; tick < 32 && !executor.Idle(); ++tick)
        {
            scheduler.Tick();
        }
    }
    // Walks along a cell diagonal from start: the cells of the walk touch at their corners only.
    [[nodiscard]] std::vector<int32_t> DiagonalWalk(int32_t start, int32_t steps, uint32_t order)
    {
        constexpr size_t k_NorthEast = 3u;
        std::vector<int32_t> cells{ start };

        for (int32_t s = 1; s < steps; ++s)
        {
            const int64_t next = geo::HealpixNeighbors8(static_cast<uint64_t>(cells.back()), order)[k_NorthEast];
            cells.push_back(static_cast<int32_t>(next));
        }

        return cells;
    }

    constexpr uint32_t k_WeldOrder = 5u;
    constexpr int32_t k_WeldMinCells = 10;

    struct WeldPlanet
    {
        std::vector<float> Thickness;
        std::vector<float> Terrane;

        WeldPlanet() :
            Thickness(static_cast<size_t>(geo::HealpixPixelCount(k_WeldOrder)), 36.0f),
            Terrane(static_cast<size_t>(geo::HealpixPixelCount(k_WeldOrder)), 1.0f)
        {
        }

        void Paint(const std::vector<int32_t>& cells, float id)
        {
            for (const int32_t cell : cells)
            {
                Terrane[static_cast<size_t>(cell)] = id;
            }
        }

        [[nodiscard]] TerraneWeldStats Weld()
        {
            return WeldSmallTerranes(k_WeldOrder, Thickness, 20.0f, k_WeldMinCells, Terrane);
        }

        [[nodiscard]] int64_t Count(float id) const
        {
            return std::ranges::count(Terrane, id);
        }
    };

    TEST(PlanetPatchTests, OceanGrowsToTheShoreButNotIntoABasin)
    {
        constexpr int32_t k_Size = 96;
        constexpr int32_t k_Block = 8;
        constexpr int32_t k_Reach = k_Block;
        const auto indexOf = [](int32_t x, int32_t y) -> size_t
        {
            return static_cast<size_t>((y * k_Size) + x);
        };
        std::vector<float> start(static_cast<size_t>(k_Size * k_Size), 100.0f);
        std::vector<float> ocean(start.size(), 0.0f);

        for (int32_t y = 0; y < k_Size; ++y)
        {
            for (int32_t x = 0; x < k_Size; ++x)
            {
                const bool isSea = x + y < 70;
                // a basin on the right, with a neck of one row to the sea
                const bool isBasin = (x >= 60 && x < 90 && y >= 30 && y < 60) || (y == 32 && x >= 30 && x < 60);
                start[indexOf(x, y)] = (isSea || isBasin) ? -50.0f : 100.0f;

                // the planet's mask: blocks with their centre in the sea, and only the ground below the sea in them
                const int32_t centreX = ((x / k_Block) * k_Block) + (k_Block / 2);
                const int32_t centreY = ((y / k_Block) * k_Block) + (k_Block / 2);
                ocean[indexOf(x, y)] = (isSea && centreX + centreY < 70) ? 1.0f : 0.0f;
            }
        }

        const auto shoreCells = [&]() -> int32_t
        {
            int32_t count = 0;

            for (int32_t y = 0; y < k_Size; ++y)
            {
                for (int32_t x = 0; x < k_Size; ++x)
                {
                    count += (x + y < 70 && ocean[indexOf(x, y)] < 0.5f) ? 1 : 0;
                }
            }

            return count;
        };

        EXPECT_GT(shoreCells(), 100);
        GrowOceanToShore(k_Size, k_Size, start, k_Reach, ocean);
        EXPECT_EQ(shoreCells(), 0);
        EXPECT_EQ(ocean[indexOf(75, 45)], 0.0f);

        for (size_t i = 0u; i < start.size(); ++i)
        {
            EXPECT_FALSE(ocean[i] > 0.5f && start[i] > 0.0f);
        }
    }

    TEST(PlanetPatchTests, ARimKeepsTheSeaOutOfAClosedBasin)
    {
        constexpr int32_t k_Size = 120;
        constexpr float k_RimM = 195.0f;
        std::vector<float> start(static_cast<size_t>(k_Size * k_Size), 900.0f);
        std::vector<uint8_t> ocean(start.size(), 0u);
        std::vector<uint8_t> basin(start.size(), 0u);
        std::vector<float> rim(start.size(), k_RimM);

        // a channel below the sea from left to right: the ocean, a gap of one planet cell (20 px), the basin
        for (int32_t y = 40; y < 80; ++y)
        {
            for (int32_t x = 0; x < k_Size; ++x)
            {
                const size_t i = static_cast<size_t>((y * k_Size) + x);
                start[i] = -300.0f;
                ocean[i] = (x < 40) ? 1u : 0u;
                basin[i] = (x >= 60) ? 1u : 0u;
            }
        }

        const auto seaReachesTheBasin = [&]() -> bool
        {
            std::vector<float> flooded(start.size(), 0.0f);
            std::ranges::transform(ocean, flooded.begin(), [](uint8_t cell) { return static_cast<float>(cell); });
            GrowOceanToShore(k_Size, k_Size, start, k_Size, flooded);
            return flooded[static_cast<size_t>((60 * k_Size) + 90)] > 0.5f;
        };

        EXPECT_TRUE(seaReachesTheBasin());
        EXPECT_GT(RestoreBasinRims(k_Size, k_Size, 20.0, ocean, basin, rim, start), 0);
        EXPECT_FALSE(seaReachesTheBasin());
        EXPECT_NEAR(start[static_cast<size_t>((60 * k_Size) + 50)], k_RimM, 1.0f);
        EXPECT_EQ(start[static_cast<size_t>((60 * k_Size) + 90)], -300.0f);
        EXPECT_EQ(start[static_cast<size_t>((20 * k_Size) + 50)], 900.0f);
    }

    TEST(PlanetPatchTests, WeldRemovesSpecksAndKeepsACornerStrip)
    {
        WeldPlanet planet{};
        planet.Paint(DiagonalWalk(0, 24, k_WeldOrder), 7.0f);
        planet.Paint({ 5000 }, 8.0f);
        planet.Paint(DiagonalWalk(7168, 3, k_WeldOrder), 9.0f);

        const TerraneWeldStats stats = planet.Weld();

        EXPECT_EQ(planet.Count(7.0f), 24);
        EXPECT_EQ(planet.Count(8.0f), 0);
        EXPECT_EQ(planet.Count(9.0f), 0);
        EXPECT_EQ(stats.ChangedCells, 4);
        EXPECT_EQ(stats.PiecesAfter, 2);
    }

    TEST(PlanetPatchTests, WeldKeepsAStripWithOneCellGaps)
    {
        WeldPlanet planet{};
        const std::vector<int32_t> walk = DiagonalWalk(0, 30, k_WeldOrder);
        int64_t painted = 0;

        for (size_t i = 0u; i < walk.size(); ++i)
        {
            // pieces of 5 cells, each too small alone
            if (i % 6u != 5u)
            {
                planet.Paint({ walk[i] }, 7.0f);
                ++painted;
            }
        }

        EXPECT_EQ(planet.Weld().ChangedCells, 0);
        EXPECT_EQ(planet.Count(7.0f), painted);
    }

    TEST(PlanetPatchTests, WeldPicksTheLongestBorderAndLeavesIslands)
    {
        WeldPlanet planet{};
        const std::array<int64_t, 8> around = geo::HealpixNeighbors8(100u, k_WeldOrder);

        // terrane 2 is much smaller than terrane 1, but it holds three of the four edges of the speck at cell 100
        for (size_t k = 0u; k < 5u; ++k)
        {
            for (const int64_t cell : geo::HealpixNeighbors8(static_cast<uint64_t>(around[k]), k_WeldOrder))
            {
                const bool isOtherSide = std::ranges::find(around.begin() + 5, around.end(), cell) != around.end();

                if (!isOtherSide)
                {
                    planet.Paint({ static_cast<int32_t>(cell) }, 2.0f);
                }
            }
        }

        planet.Paint({ 100 }, 8.0f);
        const int64_t terraneTwo = planet.Count(2.0f);
        ASSERT_GE(terraneTwo, k_WeldMinCells);

        // an island: thick crust with thin crust on every side
        const std::array<int64_t, 8> shore = geo::HealpixNeighbors8(9000u, k_WeldOrder);

        for (const int64_t cell : shore)
        {
            planet.Thickness[static_cast<size_t>(cell)] = 7.0f;
        }

        planet.Paint({ 9000 }, 6.0f);
        (void)planet.Weld();

        EXPECT_EQ(planet.Terrane[100u], 2.0f);
        EXPECT_EQ(planet.Count(2.0f), terraneTwo + 1);
        EXPECT_EQ(planet.Terrane[9000u], 6.0f);
        EXPECT_EQ(planet.Weld().ChangedCells, 0);
    }

    TEST(PlanetPatchTests, ArchiveShowsFinishedFramesDuringTheRun)
    {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "dd_pcon_live_test.pcon";
        constexpr uint32_t k_Cells = 12u;
        const std::array<PconChannelSpec, 1> specs{ PconChannelSpec{ "T", 1u, PconElementType::Float32 } };
        {
            std::expected<ContinuumArchiveWriter, PconError> writer =
                ContinuumArchiveWriter::Create(path, 0u, k_Cells, 3u, specs, StorageIntent::Compressed);
            ASSERT_TRUE(writer.has_value());
            std::expected<ContinuumArchiveReader, PconError> reader = ContinuumArchiveReader::Open(path);
            ASSERT_TRUE(reader.has_value()) << ToString(reader.error());
            EXPECT_EQ(reader->Header().FrameCount, 0u);

            const std::vector<float> values(k_Cells, 7.0f);
            ASSERT_EQ(writer->WriteFloatFrame("T", 0, values), PconError::Success);
            EXPECT_TRUE(reader->ReadFloatFrameView("T", 0).empty());
            ASSERT_EQ(writer->PublishFrames(1u), PconError::Success);
            EXPECT_EQ(reader->RefreshFrameCount(), 1u);
            ASSERT_EQ(reader->ReadFloatFrameView("T", 0).size(), k_Cells);
            EXPECT_FLOAT_EQ(reader->ReadFloatFrameView("T", 0)[11], 7.0f);
            EXPECT_TRUE(reader->ReadFloatFrameView("T", 1).empty());
            EXPECT_EQ(writer->PublishFrames(0u), PconError::OutOfBounds);
            EXPECT_EQ(writer->PublishFrames(4u), PconError::OutOfBounds);
        }

        std::filesystem::remove(path);
    }

    TEST(PlanetPatchTests, OneFrameOfAnArchiveOpensAlone)
    {
        using foundation::io::MappedFile;
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "dd_pcon_range_test.pcon";
        constexpr uint32_t k_Cells = 12288u;
        constexpr int32_t k_Frame = 2;
        const std::array<PconChannelSpec, 2> specs
        {
            PconChannelSpec{ "T", 1u, PconElementType::Float32 },
            PconChannelSpec{ "elevation", 1u, PconElementType::Float32 },
        };
        {
            std::expected<ContinuumArchiveWriter, PconError> writer =
                ContinuumArchiveWriter::Create(path, 5u, k_Cells, 4u, specs, StorageIntent::Plain);
            ASSERT_TRUE(writer.has_value());

            for (int32_t frame = 0; frame < 4; ++frame)
            {
                const std::vector<float> values(k_Cells, 10.0f + static_cast<float>(frame));
                ASSERT_EQ(writer->WriteFloatFrame("elevation", frame, values), PconError::Success);
            }

            ASSERT_EQ(writer->Finalize(4u), PconError::Success);
        }
        std::optional<PconChannelEntry> entry;
        {
            const std::expected<ContinuumArchiveReader, PconError> reader = ContinuumArchiveReader::Open(path);
            ASSERT_TRUE(reader.has_value());
            entry = reader->FindChannel("elevation");
            ASSERT_TRUE(entry.has_value());
        }
        {
            const MappedFile::OpenOptions options
            {
                .Qualifier = MappedFile::AccessQualifier::CopyOnWrite,
                .Sharing = MappedFile::ShareIntent::Exclusive,
                .Offset = entry->ByteOffset + (static_cast<uint64_t>(k_Frame) * entry->FrameStrideBytes),
                .Size = entry->FrameStrideBytes,
            };
            std::expected<MappedFile, foundation::io::MappedFileResult> frame = MappedFile::Open(path, options);
            ASSERT_TRUE(frame.has_value()) << foundation::io::ToString(frame.error());
            const std::span<std::byte> bytes = frame->WriteBytes();
            ASSERT_EQ(bytes.size(), k_Cells * sizeof(float));
            const std::span<float> values{ reinterpret_cast<float*>(bytes.data()), k_Cells };
            EXPECT_FLOAT_EQ(values.front(), 12.0f);
            EXPECT_FLOAT_EQ(values.back(), 12.0f);
            values.front() = -1.0f;
        }
        {
            const std::expected<ContinuumArchiveReader, PconError> reader = ContinuumArchiveReader::Open(path);
            ASSERT_TRUE(reader.has_value());
            EXPECT_FLOAT_EQ(reader->ReadFloatFrameView("elevation", k_Frame).front(), 12.0f);
        }

        std::filesystem::remove(path);
    }

    TEST(PlanetPatchTests, ContinuumArchiveRoundTripAndLoadContinuumFrame)
    {
        const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "dd_pcon_roundtrip_test";
        std::error_code ec{};
        std::filesystem::remove_all(tmpDir, ec);
        std::filesystem::create_directories(tmpDir, ec);

        constexpr uint32_t k_Order = 0u;
        constexpr uint32_t k_Cells = 12u;
        constexpr uint32_t k_Frames = 3u;
        const std::array<PconChannelSpec, 5> specs
        {
            PconChannelSpec{ "T", 1u, PconElementType::Float32 },
            PconChannelSpec{ "elevation", 1u, PconElementType::Float32 },
            PconChannelSpec{ "damage", 1u, PconElementType::Float32 },
            PconChannelSpec{ "edot", 1u, PconElementType::Float32 },
            PconChannelSpec{ "volc", 1u, PconElementType::Float32 },
        };

        const std::filesystem::path archivePath = tmpDir / "continuum.pcon";

        {
            std::expected<ContinuumArchiveWriter, PconError> writer = ContinuumArchiveWriter::Create(
                archivePath,
                k_Order,
                k_Cells,
                k_Frames,
                specs,
                StorageIntent::Plain);
            ASSERT_TRUE(writer.has_value()) << ToString(writer.error());

            for (int32_t f = 0; f < static_cast<int32_t>(k_Frames); ++f)
            {
                std::vector<float> tVals(k_Cells);
                std::vector<float> elevVals(k_Cells);
                std::vector<float> dmgVals(k_Cells, 0.0f);
                std::vector<float> edotVals(k_Cells, 0.1f * static_cast<float>(f));
                std::vector<float> volcVals(k_Cells, 0.5f * static_cast<float>(f));

                for (uint32_t c = 0u; c < k_Cells; ++c)
                {
                    tVals[c] = 30.0f + static_cast<float>(f * 2u) + static_cast<float>(c) * 0.25f;
                    elevVals[c] = 1.0f + static_cast<float>(f) * 0.5f + static_cast<float>(c) * 0.1f;
                }

                ASSERT_EQ(writer->WriteFloatFrame("T", f, tVals), PconError::Success);
                ASSERT_EQ(writer->WriteFloatFrame("elevation", f, elevVals), PconError::Success);
                ASSERT_EQ(writer->WriteFloatFrame("damage", f, dmgVals), PconError::Success);
                ASSERT_EQ(writer->WriteFloatFrame("edot", f, edotVals), PconError::Success);
                ASSERT_EQ(writer->WriteFloatFrame("volc", f, volcVals), PconError::Success);
            }

            ASSERT_EQ(writer->Finalize(k_Frames), PconError::Success);
        }

        {
            std::expected<ContinuumArchiveReader, PconError> reader = ContinuumArchiveReader::Open(archivePath);
            ASSERT_TRUE(reader.has_value()) << ToString(reader.error());
            EXPECT_EQ(reader->Header().Order, k_Order);
            EXPECT_EQ(reader->Header().CellCount, k_Cells);
            EXPECT_EQ(reader->Header().FrameCount, k_Frames);
            EXPECT_EQ(reader->Header().MaxFrames, k_Frames);
            EXPECT_EQ(reader->Header().ChannelCount, static_cast<uint32_t>(specs.size()));

            const std::optional<PconChannelEntry> tEntry = reader->FindChannel("T");
            ASSERT_TRUE(tEntry.has_value());
            EXPECT_EQ(tEntry->ByteOffset % k_PconAlignmentBytes, 0u);

            const std::span<const float> tFrame2 = reader->ReadFloatFrameView("T", 2);
            ASSERT_EQ(tFrame2.size(), k_Cells);
            EXPECT_FLOAT_EQ(tFrame2[0], 34.0f);
            EXPECT_FLOAT_EQ(tFrame2[4], 35.0f);
            EXPECT_TRUE(reader->ReadFloatFrameView("missing", 0).empty());
            EXPECT_TRUE(reader->ReadFloatFrameView("T", 3).empty());
        }

        {
            std::ofstream metaFile{ tmpDir / "raw_frames.json" };
            metaFile << "{\n"
                     << "  \"order\": 0,\n"
                     << "  \"cells\": 12,\n"
                     << "  \"archive_file\": \"continuum.pcon\",\n"
                     << "  \"frames\": [\n"
                     << "    { \"t_my\": 0.0, \"sea_level_km\": 0.0 },\n"
                     << "    { \"t_my\": 5.0, \"sea_level_km\": 0.0 },\n"
                     << "    { \"t_my\": 10.0, \"sea_level_km\": 0.0 }\n"
                     << "  ]\n"
                     << "}\n";
        }

        PatchResult<ContinuumFrameData> loaded = LoadContinuumFrame(tmpDir, 2, 0.0);
        ASSERT_TRUE(loaded.has_value());
        EXPECT_EQ(loaded->FrameIndex, 2);
        EXPECT_EQ(loaded->CellCount, static_cast<int32_t>(k_Cells));
        ASSERT_EQ(loaded->ThicknessKm.size(), k_Cells);
        EXPECT_FLOAT_EQ(loaded->ThicknessKm[0], 34.0f);
        ASSERT_EQ(loaded->ElevationAboveSeaKm.size(), k_Cells);
        EXPECT_FLOAT_EQ(loaded->ElevationAboveSeaKm[0], 2.0f);
        ASSERT_EQ(loaded->VolcGrowthKmMy.size(), k_Cells);
        EXPECT_NEAR(loaded->VolcGrowthKmMy[0], 0.1f, 1e-5f);
        // the climate can read a run without the wear markers, a patch needs them
        const PatchResult<PatchGrid2D> refused = ExtractPatchPipeline(tmpDir, 2, 0.0, PatchGridSpec{});
        ASSERT_FALSE(refused.has_value());
        EXPECT_EQ(refused.error(), PatchError::NoWearMarkers);
        EXPECT_FALSE(loaded->Planet.has_value());
        EXPECT_EQ(loaded->PlanetRadiusKm, 6371.0);

        planet::PlanetDescriptor world{};
        world.Body.Radius = planet::Length{ 3000.0, planet::LengthUnit::Kilometer };

        {
            std::ofstream metaFile{ tmpDir / "raw_frames.json" };
            metaFile << R"({ "order": 0, "cells": 12, "archive_file": "continuum.pcon", "planet": )"
                     << planet::WritePlanetDescriptor(world)
                     << R"(, "frames": [ { "t_my": 0.0 }, { "t_my": 5.0 }, { "t_my": 10.0 } ] })";
        }

        loaded = LoadContinuumFrame(tmpDir, 2, 0.0);
        ASSERT_TRUE(loaded.has_value());
        ASSERT_TRUE(loaded->Planet.has_value());
        EXPECT_TRUE(*loaded->Planet == world);
        EXPECT_EQ(loaded->PlanetRadiusKm, 3000.0);

        std::filesystem::remove_all(tmpDir, ec);
    }
}
