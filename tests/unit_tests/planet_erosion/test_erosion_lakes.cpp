#include "ErosionInheritedLakes.hpp"
#include "ErosionLakes.hpp"
#include "ErosionTimers.hpp"
#include "ReferenceLakes.hpp"
#include "TestTerrain.hpp"
#include "geo/Strata.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace
{
    using namespace planet::erosion;
    using test_terrain::Terrain;

    struct Result
    {
        std::vector<float> Water;
        std::vector<float> State;
        std::vector<uint8_t> Outlet;
        std::vector<int32_t> Receiver;
        std::vector<float> Loss;
        LakeStats Stats;

        explicit Result(size_t count) :
            Water(count, 0.0f),
            State(count, 0.0f),
            Outlet(count, 0u),
            Receiver(count, 0),
            Loss(count, 0.0f),
            Stats{}
        {
        }

        [[nodiscard]] LakeOutputs Outputs()
        {
            return LakeOutputs{ .Water = Water, .State = State, .Outlet = Outlet, .Receiver = Receiver, .Loss = Loss };
        }
    };

    [[nodiscard]] LakeInputs InputsOf(const Terrain& terrain, std::span<const geo::StrataGpuModel> strata)
    {
        return LakeInputs
        {
            .Width = terrain.Width,
            .Height = terrain.Height,
            .GroundH = terrain.GroundH,
            .SedimentH = terrain.SedimentH,
            .IceH = terrain.IceH,
            .IsSeed = terrain.IsSeed,
            .WaterSource = terrain.WaterSource,
            .RockLayer = terrain.RockLayer,
            .Strata = strata,
            .StrataIndex = terrain.StrataIndex,
            .FillIndex = terrain.FillIndex,
            .PrevOutlet = terrain.PrevOutlet,
        };
    }

    void ExpectSame(const Result& fast, const Result& plain)
    {
        for (size_t i = 0u; i < fast.Water.size(); ++i)
        {
            ASSERT_EQ(fast.State[i], plain.State[i]) << "state of cell " << i;
            ASSERT_EQ(std::bit_cast<uint32_t>(fast.Water[i]), std::bit_cast<uint32_t>(plain.Water[i]))
                << "water of cell " << i << ": " << fast.Water[i] << " against " << plain.Water[i];
            ASSERT_EQ(fast.Receiver[i], plain.Receiver[i]) << "receiver of cell " << i;
            ASSERT_EQ(fast.Outlet[i], plain.Outlet[i]) << "outlet flag of cell " << i;
            ASSERT_EQ(fast.Loss[i], plain.Loss[i]) << "loss of cell " << i;
        }

        EXPECT_EQ(fast.Stats.Depressions, plain.Stats.Depressions);
        EXPECT_EQ(fast.Stats.OpenLakes, plain.Stats.OpenLakes);
        EXPECT_EQ(fast.Stats.ClosedLakes, plain.Stats.ClosedLakes);
        EXPECT_EQ(fast.Stats.DryBasins, plain.Stats.DryBasins);
        EXPECT_EQ(fast.Stats.OpenCells, plain.Stats.OpenCells);
        EXPECT_EQ(fast.Stats.ClosedCells, plain.Stats.ClosedCells);
        EXPECT_EQ(fast.Stats.MaxClosedDepthM, plain.Stats.MaxClosedDepthM);
    }

    TEST(ErosionLakes, MatchesTheReference)
    {
        constexpr LakeParams k_Params
        {
            .EvapM0 = 1.2,
            .SeepScale = 1.0,
            .SeaLevelTempC = 22.0,
            .LapseKPerM = 0.0065,
            .SeaLevelM = 0.0,
            .CellAreaM2 = 1.0e6,
            .FillEpsM = 1.0e-3f,
        };
        int64_t openLakes = 0;
        int64_t closedLakes = 0;
        int64_t dryBasins = 0;

        for (uint32_t seed = 0u; seed < 1500u; ++seed)
        {
            SCOPED_TRACE(seed);
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            const LakeInputs in = InputsOf(terrain, {});
            Result fast{ terrain.GroundH.size() };
            Result plain{ terrain.GroundH.size() };
            StageTimes times{};
            LakeSolver solver{ terrain.Width, terrain.Height };
            fast.Stats = solver.Solve(in, k_Params, fast.Outputs(), times);
            plain.Stats = reference::SolveLakes(in, k_Params, plain.Outputs());
            ExpectSame(fast, plain);

            if (HasFatalFailure())
            {
                return;
            }

            // The work arrays of the first solve must not show in the second one.
            Result again{ terrain.GroundH.size() };
            again.Stats = solver.Solve(in, k_Params, again.Outputs(), times);
            ExpectSame(again, plain);
            openLakes += plain.Stats.OpenLakes;
            closedLakes += plain.Stats.ClosedLakes;
            dryBasins += plain.Stats.DryBasins;
        }

        // The terrains must reach every kind of lake.
        EXPECT_GT(openLakes, 1000);
        EXPECT_GT(closedLakes, 1000);
        EXPECT_GT(dryBasins, 100);
    }

    // Water on every land cell stands above that of a neighbour, so no river can end on land.
    TEST(ErosionLakes, EveryLandCellHasALowerNeighbour)
    {
        for (uint32_t seed = 0u; seed < 300u; ++seed)
        {
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            const LakeParams params{ .EvapM0 = 1.2, .SeepScale = 1.0, .SeaLevelTempC = 22.0, .LapseKPerM = 0.0065, .SeaLevelM = 0.0, .CellAreaM2 = 1.0e6, .FillEpsM = 1.0e-3f };
            Result result{ terrain.GroundH.size() };
            StageTimes times{};
            LakeSolver solver{ terrain.Width, terrain.Height };
            result.Stats = solver.Solve(InputsOf(terrain, {}), params, result.Outputs(), times);

            for (int32_t y = 1; y + 1 < terrain.Height; ++y)
            {
                for (int32_t x = 1; x + 1 < terrain.Width; ++x)
                {
                    const int32_t cell = (y * terrain.Width) + x;
                    float lowest = result.Water[static_cast<size_t>(cell)];

                    for (const int32_t offset : { 1, -1, terrain.Width, -terrain.Width, terrain.Width + 1, terrain.Width - 1, 1 - terrain.Width, -1 - terrain.Width })
                    {
                        lowest = std::min(lowest, result.Water[static_cast<size_t>(cell + offset)]);
                    }

                    ASSERT_TRUE((terrain.IsSeed[static_cast<size_t>(cell)] != 0u) || (lowest < result.Water[static_cast<size_t>(cell)]))
                        << "seed " << seed << " cell " << cell;
                }
            }
        }
    }

    // The wide loop against the rule for one cell.
    TEST(ErosionLakes, NextGroundMatchesTheScalarRule)
    {
        for (uint32_t seed = 0u; seed < 100u; ++seed)
        {
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            const Terrain other = test_terrain::MakeTerrain(seed + 1000u);
            const size_t count = terrain.GroundH.size();
            const auto field = [&](float scale, float offset)
            {
                std::vector<float> values(count, 0.0f);

                for (size_t i = 0u; i < count; ++i)
                {
                    values[i] = (other.WaterSource[i % other.WaterSource.size()] * scale) + offset;
                }

                return values;
            };
            const std::vector<float> uplift = field(1.0e-10f, -2.0e-4f);
            const std::vector<float> anchor = field(-3.0e-10f, 1.0e-4f);
            const std::vector<float> supply = field(2.0e-10f, 0.0f);
            const std::vector<float> precip = field(1.0e-6f, 0.1f);
            const std::vector<float> fill = field(3.0e-6f, 0.0f);
            std::vector<float> edge(count, 0.0f);

            for (size_t i = 0u; i < count; i += 5u)
            {
                edge[i] = (i % 2u == 0u) ? -1.0f : 3.0e9f;
            }

            // Lake levels on every third cell. Only the border may read them.
            std::vector<float> edgeLake(count, planet::erosion::k_NoLakeM);

            for (size_t i = 0u; i < count; i += 3u)
            {
                edgeLake[i] = terrain.GroundH[i] + ((i % 2u == 0u) ? 20.0f : -20.0f);
            }

            const NextGroundInputs in
            {
                .Width = terrain.Width,
                .Height = terrain.Height,
                .BedrockH = terrain.GroundH,
                .SedimentH = terrain.SedimentH,
                .IceH = (seed % 2u == 0u) ? std::span<const float>{} : std::span<const float>{ terrain.IceH },
                .UpliftRate = uplift,
                .AnchorU = anchor,
                .SedSupply = supply,
                .BasinFill = fill,
                .Precip = precip,
                .OceanBase = terrain.GroundH,
                .EdgeWaterM2 = edge,
                .EdgeLakeM = edgeLake,
                .SeaLevelM = 5.0f,
                .UpliftScale = 0.9f,
                .DtYr = 15000.0f,
                .CellAreaM2 = 1562500.0f,
                .BorderWallM = 1.0e5f,
            };
            std::vector<float> ground(count, 0.0f);
            std::vector<uint8_t> isSeed(count, 0u);
            std::vector<float> source(count, 0.0f);
            BuildLakeGround(in, ground, isSeed, source);

            for (size_t i = 0u; i < count; ++i)
            {
                const int32_t x = static_cast<int32_t>(i % static_cast<size_t>(in.Width));
                const int32_t y = static_cast<int32_t>(i / static_cast<size_t>(in.Width));
                const bool border = (x == 0) || (y == 0) || (x + 1 == in.Width) || (y + 1 == in.Height);
                const bool ocean = in.OceanBase[i] < in.SeaLevelM;
                const float rate = ocean ? 0.0f : (border ? anchor[i] : (uplift[i] + anchor[i]));
                const float sedRate = (ocean || border) ? 0.0f : supply[i];
                const float nextBed = std::fma(rate * in.UpliftScale, in.DtYr, in.BedrockH[i]);
                const float basin = (ocean || border) ? 0.0f : fill[i];
                const float nextSed = std::fma(sedRate * in.UpliftScale, in.DtYr, in.SedimentH[i]) + basin;
                const float ice = in.IceH.empty() ? 0.0f : in.IceH[i];
                const float dryGround = nextBed + nextSed + ice;
                const float shore = (border && !ocean) ? std::max(dryGround, edgeLake[i]) : dryGround;
                const float wanted = (!ocean && (edge[i] < 0.0f)) ? in.BorderWallM : shore;
                ASSERT_EQ(ground[i], wanted) << "seed " << seed << " cell " << i;
                ASSERT_EQ(isSeed[i], (border || ocean) ? 1u : 0u) << "seed " << seed << " cell " << i;
                ASSERT_EQ(source[i], (in.CellAreaM2 * precip[i]) + std::max(edge[i], 0.0f)) << "cell " << i;
            }
        }
    }

    // Two bowls: mud on one side of each. It must level out under water, keep its volume in each lake, never go below zero, and
    // leave dry land alone.
    TEST(ErosionLakes, MudLevelsOutUnderEachLake)
    {
        constexpr int32_t k_Size = 48;
        const size_t count = static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size);
        std::vector<float> bed(count, 100.0f);
        std::vector<float> mud(count, 0.0f);
        std::vector<float> ground(count, 0.0f);
        std::vector<uint8_t> isSeed(count, 0u);
        std::vector<uint8_t> noOutlet(count, 0u);
        const std::vector<float> source(count, 1.0e9f);

        for (int32_t y = 0; y < k_Size; ++y)
        {
            for (int32_t x = 0; x < k_Size; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * k_Size) + static_cast<size_t>(x);
                const bool inLake = (y > 9) && (y < 39) && (((x > 4) && (x < 20)) || ((x > 27) && (x < 43)));
                isSeed[i] = ((x == 0) || (y == 0) || (x + 1 == k_Size) || (y + 1 == k_Size)) ? 1u : 0u;
                bed[i] = inLake ? 40.0f : (100.0f - (0.01f * static_cast<float>(x + y)));
                mud[i] = (inLake && (y < 20)) ? 50.0f : 0.0f;
                ground[i] = bed[i] + mud[i];
            }
        }

        LakeSolver solver{ k_Size, k_Size };
        std::vector<float> water(count);
        std::vector<float> state(count);
        std::vector<float> loss(count);
        std::vector<uint8_t> outlet(count);
        std::vector<int32_t> receiver(count);
        const std::vector<uint32_t> rock(count, 0u);
        const LakeInputs in
        {
            .Width = k_Size,
            .Height = k_Size,
            .GroundH = ground,
            .SedimentH = mud,
            .IceH = {},
            .IsSeed = isSeed,
            .WaterSource = source,
            .RockLayer = rock,
            .Strata = {},
            .StrataIndex = {},
            .FillIndex = {},
            .PrevOutlet = noOutlet,
        };
        const LakeParams params
        {
            .EvapM0 = 0.0,
            .SeepScale = 0.0,
            .SeaLevelTempC = 15.0,
            .LapseKPerM = 0.0065,
            .SeaLevelM = 0.0,
            .CellAreaM2 = 1.0e6,
            .FillEpsM = 1.0e-3f,
        };
        const LakeOutputs out{ .Water = water, .State = state, .Outlet = outlet, .Receiver = receiver, .Loss = loss };
        StageTimes times{};
        ASSERT_EQ(solver.Solve(in, params, out, times).OpenLakes, 2);
        const auto volume = [&mud](int32_t x0, int32_t x1) -> double
        {
            double sum = 0.0;

            for (size_t i = 0u; i < mud.size(); ++i)
            {
                const int32_t x = static_cast<int32_t>(i) % k_Size;
                sum += ((x >= x0) && (x < x1)) ? static_cast<double>(mud[i]) : 0.0;
            }

            return sum;
        };
        const double left = volume(0, 24);
        const double right = volume(24, k_Size);

        for (int32_t step = 0; step < 400; ++step)
        {
            std::vector<float> change(count, 0.0f);
            const BasinSedimentInputs basin{ .KeptM = {}, .BedrockH = bed, .SedimentH = mud, .IceH = {} };
            solver.SpreadLakeMud(basin, MakeMudSpread(1.0, 2000.0, 15000.0, step), change);

            for (size_t i = 0u; i < count; ++i)
            {
                ASSERT_TRUE((change[i] == 0.0f) || (bed[i] == 40.0f)) << "dry cell " << i;
                mud[i] += change[i];
                ASSERT_GE(mud[i], -1.0e-4f) << "cell " << i;
            }
        }

        EXPECT_NEAR(volume(0, 24), left, left * 1.0e-5);
        EXPECT_NEAR(volume(24, k_Size), right, right * 1.0e-5);
        const double flat = left / (15.0 * 29.0);
        EXPECT_NEAR(mud[(12u * k_Size) + 10u], flat, 1.0);
        EXPECT_NEAR(mud[(36u * k_Size) + 10u], flat, 1.0);
    }

    TEST(ErosionLakes, FillLevelMatchesTheSortedFill)
    {
        for (uint32_t seed = 0u; seed < 400u; ++seed)
        {
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            const std::span<const float> ground = std::span{ terrain.GroundH }.first(1u + ((seed * 7u) % terrain.GroundH.size()));

            for (const double volume : { 1.0e-3, 0.7, 40.0, 3.0e3, 1.0e6 })
            {
                const double level = FillLevel(ground, volume);
                ASSERT_NEAR(level, reference::FillLevel(ground, volume), 1.0e-6) << "seed " << seed << " volume " << volume;
            }
        }
    }

    // Each closed basin gets back all that its outlet cell kept, on its own cells.
    TEST(ErosionLakes, BasinSedimentStaysInItsBasin)
    {
        const LakeParams params{ .EvapM0 = 1.2, .SeepScale = 1.0, .SeaLevelTempC = 22.0, .LapseKPerM = 0.0065, .SeaLevelM = 0.0, .CellAreaM2 = 1.0e6, .FillEpsM = 1.0e-3f };
        int32_t basins = 0;

        for (uint32_t seed = 0u; seed < 400u; ++seed)
        {
            SCOPED_TRACE(seed);
            const Terrain terrain = test_terrain::MakeTerrain(seed);
            const size_t count = terrain.GroundH.size();
            Result result{ count };
            StageTimes times{};
            LakeSolver solver{ terrain.Width, terrain.Height };
            result.Stats = solver.Solve(InputsOf(terrain, {}), params, result.Outputs(), times);
            const std::vector<float> none(count, 0.0f);
            std::vector<float> kept(count, 0.0f);
            double given = 0.0;

            for (size_t i = 0u; i < count; ++i)
            {
                // An outlet with no loss belongs to an open lake, which passes its sediment on: nothing comes back.
                kept[i] = (result.Outlet[i] != 0u) ? (5.0f + static_cast<float>(i % 300u)) : 0.0f;

                if (result.Loss[i] > 0.0f)
                {
                    given += static_cast<double>(kept[i]);
                    ++basins;
                }
            }

            std::vector<float> fill(count, 0.0f);
            solver.SpreadBasinSediment(BasinSedimentInputs{ .KeptM = kept, .BedrockH = terrain.GroundH, .SedimentH = none, .IceH = {} }, fill);
            double placed = 0.0;

            for (size_t i = 0u; i < count; ++i)
            {
                placed += static_cast<double>(fill[i]);
                ASSERT_TRUE((fill[i] == 0.0f) || (result.State[i] != 1.0f)) << "cell " << i << " is in an open lake";
            }

            ASSERT_NEAR(placed, given, 1.0e-4 * (1.0 + given));
        }

        EXPECT_GT(basins, 300);
    }
}
