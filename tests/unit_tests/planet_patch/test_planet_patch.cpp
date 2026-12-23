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
#include "PatchIo.hpp"
#include "PatchKinds.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include "RecipeTable.hpp"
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
        spec.UseL0ConnectedOcean = false;
        spec.KeepEnclosedOcean = false;
        spec.EmitStrata = true;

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

    TEST(PlanetPatchTests, DeriveStrataNormalizesCoverGeometricMeanToOne)
    {
        PatchGrid2D patch{};
        patch.Width = 16;
        patch.Height = 16;
        patch.StartM.assign(256u, 1500.0f);
        patch.Ocean.assign(256u, 0.0f);
        patch.FoldShortening.assign(256u, 0.85f);
        patch.FoldCoherence.assign(256u, 0.6f);
        patch.FoldStrikeEast.assign(256u, 0.6f);
        patch.FoldStrikeNorth.assign(256u, 0.8f);

        PatchGridSpec spec{};
        spec.EmitStrata = true;

        EXPECT_EQ(DerivePatchFieldsAndStrata(spec, patch), PatchError::Success);
        ASSERT_TRUE(patch.Strata.Valid);

        double totalThick = 0.0;
        double logK = 0.0;
        double logD = 0.0;

        for (uint32_t i = 0u; i < patch.Strata.Stack.LayerCount; ++i)
        {
            const geo::StrataLayer& lyr = patch.Strata.Stack.Layers[i];
            totalThick += lyr.Thickness_m;
        }

        for (uint32_t i = 0u; i < patch.Strata.Stack.LayerCount; ++i)
        {
            const geo::StrataLayer& lyr = patch.Strata.Stack.Layers[i];
            const double w = lyr.Thickness_m / totalThick;
            logK += w * std::log(lyr.Erodibility);
            logD += w * std::log(lyr.Diffusivity);
        }

        EXPECT_NEAR(std::exp(logK), 1.0, 1e-4);
        EXPECT_NEAR(std::exp(logD), 1.0, 1e-4);
        EXPECT_GE(patch.Strata.Stack.BasementDepth_m, 5000.0);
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
            .Params = cc::ParamsBox::Make(ConnectedOceanPatchParams{ .SeaLevelM = 0.0f, .KeepEnclosed = false }),
        });

        graph.Edges.push_back(cc::AuthoredEdge{
            .FromNode = 0u,
            .FromOutput = std::string{ cc::field::k_FieldOutput },
            .ToNode = 1u,
            .ToSlot = "Height",
        });

        const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
            cc::Ingest(graph, cc::Quality::Final, registry, recipes);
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

    TEST(PlanetPatchTests, OnlyUpliftThatGoesOnIsKept)
    {
        // a range that arrives and stops, one that leaves, steady growth, slowing growth, a sinking basin, calm ground
        std::vector<float> uplift{ 1.5f, 1.2f, 0.3f, 0.4f, -0.5f, 0.0f };
        const std::vector<float> next{ 0.1f, -1.0f, 0.3f, 0.2f, -0.8f, 0.7f };
        KeepLastingUplift(next, uplift);
        EXPECT_EQ(uplift, (std::vector<float>{ 0.1f, 0.0f, 0.3f, 0.2f, -0.5f, 0.0f }));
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
                specs);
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

        std::filesystem::remove_all(tmpDir, ec);
    }
}
