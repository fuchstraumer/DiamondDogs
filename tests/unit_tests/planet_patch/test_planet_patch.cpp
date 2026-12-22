#include <gtest/gtest.h>

#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "PatchIo.hpp"
#include "PatchKinds.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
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
}
