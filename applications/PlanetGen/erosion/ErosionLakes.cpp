#include "ErosionLakes.hpp"
#include "ErosionFlood.hpp"
#include "ErosionTimers.hpp"
#include "ErosionVolcanoes.hpp"
#include "geo/Strata.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

//NOLINTBEGIN(readability-identifier-length)
// Fill-spill-merge after Barnes, Callaghan and Wickert (2021), with the depression hierarchy of Barnes et al. (2020)
// built as pools that merge only when both are full at their shared saddle (erosion README, "Ocean, Lakes
// (S2), and Inherited Lakes", and HISTORY.md, E-LAKE-06). tests/unit_tests/planet_erosion has the same rules
// as plain loops, and both must agree bit for bit.
namespace
{
    using math::DoubleVector;
    using math::FloatVector8;
    using math::IntVector4;
    using math::IntVector8;
    using math::VectorMask8;
    using planet::erosion::LakeInputs;
    using planet::erosion::LakeParams;

    constexpr float k_Infinity = std::numeric_limits<float>::infinity();
    constexpr int32_t k_WideLanes = 8;
    constexpr int32_t k_IntLanes = 4;
    constexpr std::array<int32_t, 8> k_LaneIndex{ 0, 1, 2, 3, 4, 5, 6, 7 };
    // The direction k + 4 is the opposite of k.
    constexpr std::array<int32_t, 8> k_Dx{ 1, 1, 0, -1, -1, -1, 0, 1 };
    constexpr std::array<int32_t, 8> k_Dy{ 0, 1, 1, 1, 0, -1, -1, -1 };
    constexpr double k_Sqrt2 = 1.4142135623730951;
    constexpr float k_InvSqrt2 = 0.70710678f;

    // Values of the drain direction past the 8 neighbours.
    constexpr uint8_t k_NoDrain = 8u;
    constexpr uint8_t k_Seed = 9u;

    constexpr int32_t k_OceanPool = 0;
    // LakeOutputs.Receiver of a cell inside a lake or closed basin (Drainage.slang has the same value).
    constexpr int32_t k_LakeInterior = -2;

    // Floor seepage per rock family (m/yr of water over the lake area), in geo::RockFamily order. Karst and
    // fractured basalt drain lakes; shale, granite and permafrost hold them.
    constexpr std::array<double, 10> k_FamilySeepMYr
    {
        1.0,   // MaficVolcanic
        0.3,   // FelsicVolcanic
        0.02,  // Granitic
        0.5,   // Sandstone
        0.005, // ShaleSlate
        2.0,   // Limestone
        0.02,  // Metamorphic
        0.3,   // ImpactBreccia
        0.5,   // Regolith
        0.0,   // IceRich
    };
    // Lake mud seals the floor: 5 m of sediment brings the rate down to this.
    constexpr double k_MudSeepMYr = 0.01;
    constexpr double k_NoStrataSeepMYr = 0.1;
    constexpr double k_MudSealM = 5.0;
    constexpr float k_IceNoLakeM = 1.0f;
    // Seepage sums are whole numbers of this many m/yr, so that they do not depend on the order of the cells.
    constexpr double k_SeepUnitMYr = 1.0 / 4294967296.0;
    // Inflow sums are whole numbers of this many m3/yr, for the same reason.
    constexpr float k_SourceUnitM3Yr = 1.0f / 256.0f;

    // Outlet tie-break (erosion README, "Ocean, Lakes (S2), and Inherited Lakes"): saddles in one height bin
    // of this size count as equal.
    constexpr double k_SaddleTolM = 1.0e-3;
    constexpr double k_SaddleBinsPerM = 1000.0;
    // The spillway past an outlet routes D8 for this many cells, so the eps flat past the rim does not split it again.
    constexpr int32_t k_SpillwayCells = 8;
    // The cost to cross a lake cell is 1 to k_LakeRouteCosts, from a smooth pattern with a period of k_LakeRouteCells.
    constexpr int32_t k_LakeRouteCells = 6;
    constexpr int32_t k_LakeRouteCosts = 4;
    // The squares and the time in which the mud of a lake floor levels out. Together they spread it like a diffusion of about
    // 700 m2/yr; rivers and slides carry mud 10 to 50 km into real lakes.
    constexpr double k_MudBlockM = 20000.0;
    constexpr double k_MudLevelYr = 50000.0;
    constexpr double k_MudSharePerPass = 0.08;
    constexpr double k_MudMaxPasses = 8.0;
    // More than the largest step cost, 3 times k_LakeRouteCosts. A power of two.
    constexpr int32_t k_RouteBuckets = 16;

    struct Saddle
    {
        int32_t Bin;
        float H;
        // ground drop from CellThere to its lowest neighbour: the steepest exit wins a near tie
        float Drop;
        uint32_t Tie;
        int32_t CellHere;
        int32_t CellThere;
        // CellHere was an outlet at the last update (hysteresis)
        bool Kept;
    };

    // The border between two pools.
    struct PoolBorder
    {
        // No saddle above this height is the best one.
        float RejectAboveM;
        // The lowest saddle, which can be a little below the best one.
        float LowestH;
        // The best saddle out of each of the two pools.
        std::array<Saddle, 2> Best;
    };

    // One side of a border, in the list of its pool. Link 2 b and link 2 b + 1 are the sides of border b.
    struct PoolLink
    {
        int32_t Other;
        int32_t Next;
    };

    // One pit and the cells that drain to it. A pool that merged has its links and pits in the list of another pool.
    struct Pool
    {
        double SourceQ;
        // Inflow from other pools, and what this pool passed on so far.
        double Received;
        double Passed;
        double Need;
        Saddle Outlet;
        // The ice-free cells below CountedBelowM and their seepage. The Rim list has the next cells up: those at or above
        // that height that drain to a counted cell.
        int64_t CountedCells;
        int64_t CountedSeepUnits;
        float CountedBelowM;
        int32_t FirstRim;
        int32_t LastRim;
        int32_t CellCount;
        int32_t Pit;
        int32_t FirstLink;
        int32_t LastLink;
        // Pools of the merged group, this one first.
        int32_t NextPart;
        int32_t LastPart;
        int32_t MergedInto;
        int32_t Target;
        bool Full;
        // Need, Outlet and Target fit the current links.
        bool Solved;
        bool Sea;
    };

    // A lake or closed basin on the routing surface. Its cells are a range of LakeSolver::State::LakeCells.
    struct LakeBody
    {
        int32_t FirstCell;
        int32_t EndCell;
        int32_t OutletCell;
        int32_t SpillsInto;
        float LevelM;
        float LossM3Yr;
        bool Filled;
    };

    // How a lake can get its water before the flood. The water of the cell it spills into is known when that cell is a seed or
    // a cell of another lake, or when it runs down over ground to one, with every step steep enough that the flood cannot
    // raise a cell on the way.
    struct SpillPath
    {
        // The lake to fill first, k_NoLake for the ocean, k_NeedsFlood when the rule above does not hold.
        int32_t Lake;
        // The other lakes that wait for the same lake, as a list, and the first lake that waits for this one.
        int32_t NextWaiting;
        int32_t FirstWaiting;
        // The last ground cell on the way and the cell of the lake or ocean past it. LastGround is -1 when the lake spills
        // straight into that cell.
        int32_t LastGround;
        int32_t End;
    };

    constexpr int32_t k_NoLake = -1;
    constexpr int32_t k_NeedsFlood = -2;

    [[nodiscard]] uint32_t HashCell(uint32_t c);
    // Two saddles this close to each other count as equal height.
    [[nodiscard]] double SaddleTolM(double h);
    [[nodiscard]] int32_t SaddleBin(float h);
    constexpr Saddle k_NoSaddle
    {
        .Bin = std::numeric_limits<int32_t>::max(),
        .H = k_Infinity,
        .Drop = 0.0f,
        .Tie = 0u,
        .CellHere = -1,
        .CellThere = -1,
        .Kept = false,
    };

    // Two bins above h is surely a higher bin, whatever the rounding.
    [[nodiscard]] float RejectAbove(float h);
    // True when a is the better outlet: in a lower height bin, else the last outlet, else the steeper exit, else the cell
    // hash. A total order over the saddles, so the best one does not depend on the order of the search.
    [[nodiscard]] bool SaddleBetter(const Saddle& a, const Saddle& b);
    // The step that keeps heights apart in float from level_m up to 1 m above it.
    [[nodiscard]] float SurfaceStep(float level_m);
    [[nodiscard]] double SeepRate(const LakeInputs& in, const LakeParams& params, size_t i);
    [[nodiscard]] double EvapAt(const LakeParams& params, double level_m);
    [[nodiscard]] bool UnderIce(const LakeInputs& in, size_t i);
    // The cost to cross each cell of a lake: 1 to k_LakeRouteCosts.
    [[nodiscard]] std::vector<uint8_t> LakeRouteCostGrid(int32_t width, int32_t height);
}

namespace planet::erosion
{
    struct LakeSolver::State
    {
        int32_t Width;
        int32_t Height;
        float FillEpsDiagonalM{ 0.0f };
        std::array<int32_t, 8> Offset{};
        std::vector<uint8_t> RouteCost;
        EpsFlood Flood;

        // Per cell. The last four keep their rest value between calls: a solve resets the cells that it touched.
        std::vector<uint8_t> Drain;
        std::vector<int32_t> Label;
        std::vector<int32_t> LakeOf;
        std::vector<int32_t> RouteDist;
        std::vector<int32_t> FirstLakeInto;
        // The next cell of a pool's Rim list. Set for the cells of a list only.
        std::vector<int32_t> NextRim;

        std::vector<int32_t> NoDrainCells;
        std::vector<int32_t> Queue;
        std::vector<Pool> Pools;
        std::vector<PoolLink> Links;
        std::vector<PoolBorder> Borders;
        std::vector<int32_t> Work;
        std::vector<int32_t> Ring;
        std::vector<LakeBody> Lakes;
        std::vector<int32_t> LakeCells;
        // The cells with an entry in FirstLakeInto. A closed basin can open at another cell than its SpillsInto of that time.
        std::vector<int32_t> SpillCells;
        std::vector<int32_t> NextLakeInto;
        std::vector<std::pair<float, int32_t>> SortedFloor;
        std::vector<float> BasinGround;
        // The cells of each square of a lake floor as lists, and the squares with a cell.
        std::vector<int32_t> FirstInBlock;
        std::vector<int32_t> NextInBlock;
        std::vector<int32_t> MudBlocks;
        std::vector<int32_t> BlockCells;
        std::vector<SpillPath> SpillPaths;
        std::array<std::vector<int32_t>, k_RouteBuckets> RouteBucket;

        State(int32_t width, int32_t height);

        // True when the neighbour k of a cell is on the grid. Only the border cells, which are seeds, need the test.
        [[nodiscard]] bool IsInside(int32_t cell, size_t k) const;
        void FindDrains(const LakeInputs& in);
        void SpreadFlats(const LakeInputs& in);
        void SpreadFlat(const LakeInputs& in, size_t head);
        void LabelPools(const LakeInputs& in);
        void SumSources(const LakeInputs& in);
        void FindSaddles(const LakeInputs& in);
        // Returns the link from a pool to another pool. Adds the border when there is none.
        [[nodiscard]] int32_t FindLink(int32_t p, int32_t other);
        void ConsiderSaddle(const LakeInputs& in, int32_t here, int32_t there);
        [[nodiscard]] Saddle MakeSaddle(const LakeInputs& in, int32_t bin, int32_t here, int32_t there) const;
        [[nodiscard]] const Saddle& BestOf(int32_t link) const;
        void SettleWater(const LakeInputs& in, const LakeParams& params);
        void CountPoolBelow(const LakeInputs& in, const LakeParams& params, Pool& io_pool, float below_m);
        void SolvePool(const LakeInputs& in, const LakeParams& params, int32_t p);
        void MergeInto(int32_t keep, int32_t gone);
        void MergeRing();
        [[nodiscard]] int32_t LivePool(int32_t p);
        [[nodiscard]] bool FindRing(int32_t p);
        void OpenSeaPools(const LakeParams& params);
        void SetLakeLevels(const LakeInputs& in, const LakeParams& params, const LakeOutputs& out, LakeStats& io_stats);
        void FloodLand(const LakeInputs& in, const LakeParams& params, const LakeOutputs& out);
        // Sets RouteDist of each cell of a lake to the cost of its way to the outlet, inside the lake.
        void MeasureRoutes(int32_t lake, int32_t outlet_cell);
        [[nodiscard]] SpillPath FindSpillPath(const LakeInputs& in, const LakeBody& body) const;
        void FillLakesInOrder(const LakeInputs& in, const LakeOutputs& out);
        // Fills a lake from the water of the cell it spills into. The caller tells the flood.
        void FillLake(LakeBody& io_body, float water_below_m, const LakeOutputs& out);
        void FillWorkList(const LakeInputs& in, const LakeOutputs& out);
        [[nodiscard]] size_t FillWaitingLakes(const LakeInputs& in, const LakeOutputs& out, int32_t filled_lake);
        // Returns the lake.
        [[nodiscard]] int32_t FillNextClosedLake(const LakeOutputs& out);
        void TellFlood(const LakeBody& body, const LakeOutputs& out);
        void RouteSpillways(const LakeInputs& in, const LakeOutputs& out);
        void ResetCells();

        // Calls visit(cell) for each cell of pool p at or below top_m. Water runs down from such a cell to the pit through
        // such cells only, so the search starts at the pits and goes up.
        template <typename Visit>
        void ForEachCellBelow(const LakeInputs& in, int32_t p, float top_m, const Visit& visit)
        {
            Queue.clear();

            for (int32_t part = p; part >= 0; part = Pools[static_cast<size_t>(part)].NextPart)
            {
                const int32_t pit = Pools[static_cast<size_t>(part)].Pit;

                if (in.GroundH[static_cast<size_t>(pit)] <= top_m)
                {
                    Queue.push_back(pit);
                }
            }

            while (!Queue.empty())
            {
                const int32_t cell = Queue.back();
                Queue.pop_back();
                visit(cell);

                for (size_t k = 0u; k < 8u; ++k)
                {
                    const size_t next = static_cast<size_t>(cell + Offset[k]);

                    if ((Drain[next] == ((k + 4u) & 7u)) && (in.GroundH[next] <= top_m))
                    {
                        Queue.push_back(static_cast<int32_t>(next));
                    }
                }
            }
        }
    };

    void BuildLakeGround(const NextGroundInputs& in,
                         std::span<float> out_ground,
                         std::span<uint8_t> out_is_seed,
                         std::span<float> out_source)
    {
        const size_t count = static_cast<size_t>(in.Width) * static_cast<size_t>(in.Height);
        const FloatVector8 sea = FloatVector8::Replicate(in.SeaLevelM);
        const FloatVector8 scale = FloatVector8::Replicate(in.UpliftScale);
        const FloatVector8 dt = FloatVector8::Replicate(in.DtYr);
        const FloatVector8 area = FloatVector8::Replicate(in.CellAreaM2);
        const FloatVector8 wall = FloatVector8::Replicate(in.BorderWallM);
        const FloatVector8 zero = FloatVector8::Zero();
        const IntVector8 seedByte = IntVector8::Replicate(1);

        for (size_t group = 0u; group < count; group += static_cast<size_t>(k_WideLanes))
        {
            const size_t i = std::min(group, count - static_cast<size_t>(k_WideLanes));
            const VectorMask8 ocean = FloatVector8::Load(in.OceanBase.data() + i).CompareLess(sea);
            const FloatVector8 edgeWater = FloatVector8::Load(in.EdgeWaterM2.data() + i);
            const FloatVector8 bed = FloatVector8::Load(in.BedrockH.data() + i);
            const FloatVector8 sed = FloatVector8::Load(in.SedimentH.data() + i);
            const FloatVector8 uplift = FloatVector8::Load(in.UpliftRate.data() + i) + FloatVector8::Load(in.AnchorU.data() + i);
            const FloatVector8 supply = FloatVector8::Load(in.SedSupply.data() + i);
            const FloatVector8 fill = FloatVector8::Load(in.BasinFill.data() + i);
            const FloatVector8 nextBed = math::Select(ocean, (uplift * scale).MultiplyAdd(dt, bed), bed);
            const FloatVector8 nextSed = math::Select(ocean, (supply * scale).MultiplyAdd(dt, sed) + fill, sed);
            const FloatVector8 ice = in.IceH.empty() ? zero : FloatVector8::Load(in.IceH.data() + i);
            const VectorMask8 closed = ~ocean & edgeWater.CompareLess(zero);
            const FloatVector8 rain = (area * FloatVector8::Load(in.Precip.data() + i)) + edgeWater.Max(zero);
            math::Select(closed, nextBed + nextSed + ice, wall).Store(out_ground.data() + i);
            math::Select(ocean, IntVector8::Zero(), seedByte).StoreBytes(out_is_seed.data() + i);
            rain.Store(out_source.data() + i);
        }

        // The border moves with the coarse level only: AnchorU, no uplift and no sediment supply.
        const auto setBorderCell = [&](int32_t cell)
        {
            const size_t i = static_cast<size_t>(cell);
            out_is_seed[i] = 1u;

            if (!(in.OceanBase[i] < in.SeaLevelM) && !(in.EdgeWaterM2[i] < 0.0f))
            {
                const float nextBed = std::fma(in.AnchorU[i] * in.UpliftScale, in.DtYr, in.BedrockH[i]);
                const float nextGround = nextBed + in.SedimentH[i] + (in.IceH.empty() ? 0.0f : in.IceH[i]);
                out_ground[i] = std::max(nextGround, in.EdgeLakeM[i]);
            }
        };

        for (int32_t x = 0; x < in.Width; ++x)
        {
            setBorderCell(x);
            setBorderCell(((in.Height - 1) * in.Width) + x);
        }

        for (int32_t y = 1; y + 1 < in.Height; ++y)
        {
            setBorderCell(y * in.Width);
            setBorderCell((y * in.Width) + in.Width - 1);
        }
    }

    LakeSolver::LakeSolver(int32_t width, int32_t height) :
        state{ std::make_unique<State>(width, height) }
    {
    }

    LakeSolver::~LakeSolver() = default;
    LakeSolver::LakeSolver(LakeSolver&& other) noexcept = default;
    LakeSolver& LakeSolver::operator=(LakeSolver&& other) noexcept = default;

    LakeStats LakeSolver::Solve(const LakeInputs& in, const LakeParams& params, const LakeOutputs& out, StageTimes& io_times)
    {
        StageTimer timer{ io_times, HostStage::LakeReceivers };
        LakeStats stats{};
        std::ranges::fill(out.State, 0.0f);
        std::ranges::fill(out.Outlet, uint8_t{ 0u });
        std::ranges::fill(out.Receiver, -1);
        std::ranges::fill(out.Loss, 0.0f);
        state->FindDrains(in);

        timer.Begin(HostStage::LakeFlats);
        state->SpreadFlats(in);

        timer.Begin(HostStage::LakePools);
        state->LabelPools(in);

        timer.Begin(HostStage::LakeSaddles);
        state->FindSaddles(in);

        timer.Begin(HostStage::LakeSettle);
        state->SettleWater(in, params);
        state->OpenSeaPools(params);

        timer.Begin(HostStage::LakeLevels);
        state->SetLakeLevels(in, params, out, stats);

        timer.Begin(HostStage::LakeFlood);
        state->FloodLand(in, params, out);

        timer.Begin(HostStage::LakeSpillways);
        state->RouteSpillways(in, out);
        state->ResetCells();
        return stats;
    }

    void LakeSolver::SpreadBasinSediment(const BasinSedimentInputs& in, std::span<float> out_fill_m)
    {
        std::ranges::fill(out_fill_m, 0.0f);

        for (const LakeBody& body : state->Lakes)
        {
            const float kept = in.KeptM[static_cast<size_t>(body.OutletCell)];

            if ((body.LossM3Yr <= 0.0f) || (kept <= 0.0f))
            {
                continue;
            }

            const std::span<const int32_t> cells = std::span{ state->LakeCells }.subspan(
                static_cast<size_t>(body.FirstCell), static_cast<size_t>(body.EndCell - body.FirstCell));
            std::vector<float>& ground = state->BasinGround;
            ground.clear();

            for (const int32_t cell : cells)
            {
                const size_t i = static_cast<size_t>(cell);
                ground.push_back(in.BedrockH[i] + in.SedimentH[i] + (in.IceH.empty() ? 0.0f : in.IceH[i]));
            }

            const double level = FillLevel(ground, static_cast<double>(kept));
            const DoubleVector levelWide = DoubleVector::Replicate(level);
            size_t c = 0u;

            for (; c + 4u <= cells.size(); c += 4u)
            {
                const DoubleVector depth = levelWide - DoubleVector::LoadFloat(ground.data() + c);
                const IntVector4 index = IntVector4::Load(cells.data() + c);
                DoubleVector::Zero().Max(depth).ScatterFloat(out_fill_m.data(), index);
            }

            for (; c < cells.size(); ++c)
            {
                out_fill_m[static_cast<size_t>(cells[c])] = static_cast<float>(std::max(level - static_cast<double>(ground[c]), 0.0));
            }
        }
    }

    int32_t MudPasses(double strength, double dt_yr)
    {
        return static_cast<int32_t>(std::clamp(std::ceil(strength * dt_yr / (k_MudLevelYr * k_MudSharePerPass)), 1.0, k_MudMaxPasses));
    }

    MudSpread MakeMudSpread(double strength, double dx_m, double dt_yr, int32_t pass)
    {
        const int32_t block = std::max(static_cast<int32_t>(std::lround(k_MudBlockM / dx_m)), 2);
        const uint32_t hash = HashCell(static_cast<uint32_t>(pass));
        return MudSpread
        {
            .BlockCells = block,
            .OffsetX = static_cast<int32_t>((hash & 0xFFFFu) % static_cast<uint32_t>(block)),
            .OffsetY = static_cast<int32_t>((hash >> 16u) % static_cast<uint32_t>(block)),
            .Share = 1.0 - std::exp(-strength * dt_yr / k_MudLevelYr),
        };
    }

    void LakeSolver::SpreadLakeMud(const BasinSedimentInputs& in, const MudSpread& spread, std::span<float> io_fill_m)
    {
        State& work = *state;
        const int32_t blocksX = (work.Width / spread.BlockCells) + 2;
        const int32_t blocksY = (work.Height / spread.BlockCells) + 2;
        work.FirstInBlock.assign(static_cast<size_t>(blocksX) * static_cast<size_t>(blocksY), -1);
        work.NextInBlock.resize(io_fill_m.size());
        // a double holds every int32_t, so the truncated quotients are those of the integer division
        const DoubleVector width = DoubleVector::Replicate(static_cast<double>(work.Width));
        const DoubleVector blockCells = DoubleVector::Replicate(static_cast<double>(spread.BlockCells));
        const auto blockOf = [&](IntVector4 cell) -> IntVector4
        {
            const IntVector4 y = (DoubleVector::FromInt(cell) / width).ToInt();
            const IntVector4 x = cell - (y * IntVector4::Replicate(work.Width));
            const IntVector4 blockX = (DoubleVector::FromInt(x + IntVector4::Replicate(spread.OffsetX)) / blockCells).ToInt();
            const IntVector4 blockY = (DoubleVector::FromInt(y + IntVector4::Replicate(spread.OffsetY)) / blockCells).ToInt();
            return (blockY * IntVector4::Replicate(blocksX)) + blockX;
        };

        for (const LakeBody& body : work.Lakes)
        {
            // Most of the floor of a closed basin is dry, and SpreadBasinSediment fills it.
            if (body.LossM3Yr > 0.0f)
            {
                continue;
            }

            work.MudBlocks.clear();

            for (int32_t c = body.FirstCell; c < body.EndCell; c += k_IntLanes)
            {
                const int32_t lanes = std::min(k_IntLanes, body.EndCell - c);
                const int32_t* const cells = work.LakeCells.data() + c;
                IntVector4 group = IntVector4::Zero();

                if (lanes == k_IntLanes)
                {
                    group = IntVector4::Load(cells);
                }
                else
                {
                    math::Int4 last{};
                    std::copy_n(cells, lanes, &last[0]);
                    group = IntVector4::Load(last);
                }

                math::Int4 blocks{};
                blockOf(group).Store(blocks);

                for (size_t lane = 0u; lane < static_cast<size_t>(lanes); ++lane)
                {
                    const int32_t cell = cells[lane];
                    int32_t& first = work.FirstInBlock[static_cast<size_t>(blocks[lane])];

                    if (first < 0)
                    {
                        work.MudBlocks.push_back(blocks[lane]);
                    }

                    work.NextInBlock[static_cast<size_t>(cell)] = first;
                    first = cell;
                }
            }

            for (const int32_t block : work.MudBlocks)
            {
                work.BasinGround.clear();
                work.BlockCells.clear();
                double mud = 0.0;

                for (int32_t cell = std::exchange(work.FirstInBlock[static_cast<size_t>(block)], -1); cell >= 0; cell = work.NextInBlock[static_cast<size_t>(cell)])
                {
                    const size_t i = static_cast<size_t>(cell);
                    work.BlockCells.push_back(cell);
                    work.BasinGround.push_back(in.BedrockH[i] + (in.IceH.empty() ? 0.0f : in.IceH[i]));
                    mud += static_cast<double>(in.SedimentH[i]) + static_cast<double>(io_fill_m[i]);
                }

                if ((work.BlockCells.size() < 2u) || !(mud > 0.0))
                {
                    continue;
                }

                // The lowest rock fills first. The floor stays under water, because the mud was.
                const double level = FillLevel(work.BasinGround, mud);

                for (size_t c = 0u; c < work.BlockCells.size(); ++c)
                {
                    const size_t i = static_cast<size_t>(work.BlockCells[c]);
                    const double flat = std::max(level - static_cast<double>(work.BasinGround[c]), 0.0);
                    const double now = static_cast<double>(in.SedimentH[i]) + static_cast<double>(io_fill_m[i]);
                    io_fill_m[i] += static_cast<float>(spread.Share * (flat - now));
                }
            }
        }
    }

    // Newton's method on the volume below a level. That volume is a convex line of straight pieces, so from a level that is too
    // high each step goes down and stops on the right piece. The level is exact when no cell leaves the set below it.
    double FillLevel(std::span<const float> ground, double volume)
    {
        constexpr size_t k_Lanes = 4u;
        const size_t wide = ground.size() - (ground.size() % k_Lanes);
        // Heights above the lowest cell, so that the sums keep their last digits.
        const double lowest = static_cast<double>(*std::ranges::min_element(ground));
        const DoubleVector base = DoubleVector::Replicate(lowest);
        const DoubleVector one = DoubleVector::Replicate(1.0);
        double level = volume;

        while (true)
        {
            const DoubleVector top = DoubleVector::Replicate(level);
            DoubleVector sums = DoubleVector::Zero();
            DoubleVector counts = DoubleVector::Zero();

            for (size_t i = 0u; i < wide; i += k_Lanes)
            {
                const DoubleVector height = DoubleVector::LoadFloat(ground.data() + i) - base;
                const math::VectorMaskD below = height.CompareLess(top);
                sums += math::Select(below, DoubleVector::Zero(), height);
                counts += math::Select(below, DoubleVector::Zero(), one);
            }

            double sum = sums.x() + sums.y() + sums.z() + sums.w();
            double count = counts.x() + counts.y() + counts.z() + counts.w();

            for (size_t i = wide; i < ground.size(); ++i)
            {
                const double height = static_cast<double>(ground[i]) - lowest;
                sum += (height < level) ? height : 0.0;
                count += (height < level) ? 1.0 : 0.0;
            }

            const double next = (volume + sum) / count;

            if (!(next < level))
            {
                return lowest + level;
            }

            level = next;
        }
    }

    LakeSolver::State::State(int32_t width, int32_t height) :
        Width{ width },
        Height{ height },
        RouteCost{ LakeRouteCostGrid(width, height) }
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);

        for (size_t k = 0u; k < 8u; ++k)
        {
            Offset[k] = (k_Dy[k] * width) + k_Dx[k];
        }

        Drain.assign(count, k_Seed);
        // The last row of pairs in FindSaddles reads one cell past the end.
        Label.assign(count + static_cast<size_t>(k_WideLanes), k_OceanPool);
        LakeOf.assign(count, -1);
        RouteDist.assign(count, -1);
        FirstLakeInto.assign(count, -1);
        NextRim.assign(count, -1);
    }

    bool LakeSolver::State::IsInside(int32_t cell, size_t k) const
    {
        const int32_t x = (cell % Width) + k_Dx[k];
        const int32_t y = (cell / Width) + k_Dy[k];
        return (x >= 0) && (y >= 0) && (x < Width) && (y < Height);
    }

    // Each cell drains to its steepest strictly lower neighbour; the first one wins a tie.
    void LakeSolver::State::FindDrains(const LakeInputs& in)
    {
        NoDrainCells.clear();
        const float* const ground = in.GroundH.data();
        const FloatVector8 invDiagonal = FloatVector8::Replicate(k_InvSqrt2);
        const IntVector8 noDrain = IntVector8::Replicate(k_NoDrain);
        const IntVector8 seed = IntVector8::Replicate(k_Seed);

        for (int32_t y = 1; y + 1 < Height; ++y)
        {
            for (int32_t x = 1; x + 1 < Width; x += k_WideLanes)
            {
                // The last group overlaps the one before it, so that it stays inside the row.
                const int32_t start = std::min(x, Width - 1 - k_WideLanes);
                const ptrdiff_t i = (static_cast<ptrdiff_t>(y) * Width) + start;
                const FloatVector8 here = FloatVector8::Load(ground + i);
                FloatVector8 best = FloatVector8::Zero();
                IntVector8 drain = noDrain;

                for (int32_t k = 0; k < 8; ++k)
                {
                    const FloatVector8 drop = here - FloatVector8::Load(ground + i + Offset[static_cast<size_t>(k)]);
                    const FloatVector8 slope = ((k & 1) != 0) ? (drop * invDiagonal) : drop;
                    const VectorMask8 steeper = slope.CompareGreater(best);
                    best = math::Select(steeper, best, slope);
                    drain = math::Select(steeper, drain, IntVector8::Replicate(k));
                }

                drain = math::Select(VectorMask8::LoadBytes(in.IsSeed.data() + i), drain, seed);
                drain.StoreBytes(Drain.data() + i);
                uint32_t stuck = drain.CompareEqual(noDrain).LaneBits() >> static_cast<uint32_t>(x - start);

                for (; stuck != 0u; stuck &= stuck - 1u)
                {
                    NoDrainCells.push_back((y * Width) + x + std::countr_zero(stuck));
                }
            }
        }
    }

    // A flat cell drains to an equal neighbour that already drains, breadth first from the flat's lower edge. A flat with no
    // lower edge is one pit: all its cells drain to its first cell.
    void LakeSolver::State::SpreadFlats(const LakeInputs& in)
    {
        Queue.clear();

        for (const int32_t cell : NoDrainCells)
        {
            for (const int32_t offset : Offset)
            {
                const size_t next = static_cast<size_t>(cell + offset);

                if ((Drain[next] != k_NoDrain) && (in.GroundH[next] == in.GroundH[static_cast<size_t>(cell)]))
                {
                    Queue.push_back(static_cast<int32_t>(next));
                }
            }
        }

        // By cell index: the order in which the flat's edge cells claim their neighbours.
        std::ranges::sort(Queue);
        const auto repeated = std::ranges::unique(Queue);
        Queue.erase(repeated.begin(), repeated.end());
        SpreadFlat(in, 0u);

        for (const int32_t cell : NoDrainCells)
        {
            if (Drain[static_cast<size_t>(cell)] == k_NoDrain)
            {
                // Marked as drained, so that its own flat does not claim it.
                Drain[static_cast<size_t>(cell)] = k_Seed;
                Queue.assign(1u, cell);
                SpreadFlat(in, 0u);
                Drain[static_cast<size_t>(cell)] = k_NoDrain;
            }
        }
    }

    void LakeSolver::State::SpreadFlat(const LakeInputs& in, size_t head)
    {
        for (; head < Queue.size(); ++head)
        {
            const int32_t cell = Queue[head];
            const bool seed = Drain[static_cast<size_t>(cell)] == k_Seed;

            for (size_t k = 0u; k < 8u; ++k)
            {
                if (seed && !IsInside(cell, k))
                {
                    continue;
                }

                const size_t next = static_cast<size_t>(cell + Offset[k]);

                if ((Drain[next] == k_NoDrain) && (in.GroundH[next] == in.GroundH[static_cast<size_t>(cell)]))
                {
                    Drain[next] = static_cast<uint8_t>((k + 4u) & 7u);
                    Queue.push_back(static_cast<int32_t>(next));
                }
            }
        }
    }

    // Every cell takes the label of the pit (or the ocean) that its water ends in.
    void LakeSolver::State::LabelPools(const LakeInputs& in)
    {
        const int32_t count = Width * Height;
        Pools.clear();
        Pools.push_back(Pool{ .FirstRim = -1, .LastRim = -1, .Pit = -1, .FirstLink = -1, .LastLink = -1, .NextPart = -1, .LastPart = 0, .MergedInto = -1, .Target = -1 });

        // A negative label is a pointer: -1 minus the index of a cell further down the same water path.
        const IntVector8 offsets = IntVector8::Load(Offset.data());
        const IntVector8 minusOne = IntVector8::Replicate(-1);
        const IntVector8 laneIndex = IntVector8::Load(k_LaneIndex.data());

        for (int32_t i = 0; i < count; i += k_WideLanes)
        {
            const int32_t start = std::min(i, count - k_WideLanes);
            const IntVector8 drain = IntVector8::LoadBytes(Drain.data() + start);
            const IntVector8 below = IntVector8::Replicate(start) + laneIndex + offsets.Lookup(drain);
            math::Select(drain.CompareEqual(IntVector8::Replicate(k_Seed)), minusOne - below, IntVector8::Zero()).Store(Label.data() + start);
        }

        for (const int32_t cell : NoDrainCells)
        {
            if (Drain[static_cast<size_t>(cell)] == k_NoDrain)
            {
                const int32_t label = static_cast<int32_t>(Pools.size());
                Label[static_cast<size_t>(cell)] = label;
                NextRim[static_cast<size_t>(cell)] = -1;
                Pools.push_back(Pool
                {
                    .CountedBelowM = -k_Infinity,
                    .FirstRim = cell,
                    .LastRim = cell,
                    .Pit = cell,
                    .FirstLink = -1,
                    .LastLink = -1,
                    .NextPart = -1,
                    .LastPart = label,
                    .MergedInto = -1,
                    .Target = -1,
                });
            }
        }

        // Each pass replaces a pointer by what it points at, a label or a pointer further down. So the paths get shorter by half
        // or more in each pass, and the passes go down and up in turn, so that a change moves on within the pass.
        for (bool open = true, down = true; open; down = !down)
        {
            open = false;

            for (int32_t group = 0; group < count; group += k_WideLanes)
            {
                const int32_t start = std::min(down ? group : (count - k_WideLanes - group), count - k_WideLanes);
                const int32_t i = std::max(start, 0);
                const IntVector8 label = IntVector8::Load(Label.data() + i);
                const VectorMask8 pointer = IntVector8::Zero().CompareGreater(label);

                if (pointer.LaneBits() != 0u)
                {
                    const IntVector8 target = math::Select(pointer, IntVector8::Zero(), minusOne - label);
                    math::Select(pointer, label, IntVector8::Gather(Label.data(), target)).Store(Label.data() + i);
                    open = true;
                }
            }
        }

        SumSources(in);
    }

    // Sums the water source and the cells of each pool. The sources are whole multiples of k_SourceUnitM3Yr, so the double sums
    // are exact and do not depend on the order of the cells.
    void LakeSolver::State::SumSources(const LakeInputs& in)
    {
        const int32_t count = Width * Height;
        const FloatVector8 unitsPerM3 = FloatVector8::Replicate(1.0f / k_SourceUnitM3Yr);
        const FloatVector8 unit = FloatVector8::Replicate(k_SourceUnitM3Yr);
        int32_t runLabel = k_OceanPool;
        int32_t runStart = 0;
        DoubleVector runWide = DoubleVector::Zero();
        double runSum = 0.0;

        // Neighbours in a row mostly share a pool, so the sums stay in registers until the label changes.
        const auto endRun = [&](int32_t end, int32_t next_label)
        {
            Pool& pool = Pools[static_cast<size_t>(runLabel)];
            pool.SourceQ += runSum + runWide.x() + runWide.y() + runWide.z() + runWide.w();
            pool.CellCount += end - runStart;
            runLabel = next_label;
            runStart = end;
            runWide = DoubleVector::Zero();
            runSum = 0.0;
        };

        for (int32_t i = 0; i < count; i += k_WideLanes)
        {
            std::array<float, k_WideLanes> source{};
            const int32_t lanes = std::min(k_WideLanes, count - i);
            std::copy_n(in.WaterSource.data() + i, static_cast<size_t>(lanes), source.data());
            ((FloatVector8::Load(source.data()) * unitsPerM3).Truncate() * unit).Store(source.data());
            const bool whole = lanes == k_WideLanes;

            if (whole && (IntVector8::Load(Label.data() + i).CompareNotEqual(IntVector8::Replicate(runLabel)).LaneBits() == 0u))
            {
                runWide += DoubleVector::LoadFloat(source.data()) + DoubleVector::LoadFloat(source.data() + 4);
                continue;
            }

            for (int32_t lane = 0; lane < lanes; ++lane)
            {
                const int32_t label = Label[static_cast<size_t>(i + lane)];

                if (label != runLabel)
                {
                    endRun(i + lane, label);
                }

                runSum += static_cast<double>(source[static_cast<size_t>(lane)]);
            }
        }

        endRun(count, k_OceanPool);
    }

    // The best saddles over each pair of touching pools. The height of a saddle is the higher one of its two cells.
    void LakeSolver::State::FindSaddles(const LakeInputs& in)
    {
        Links.clear();
        Borders.clear();
        const int32_t* const labels = Label.data();
        // The directions that go on in the order of the cells, so each pair of cells comes up once.
        constexpr std::array<size_t, 4> k_Forward{ 0u, 1u, 2u, 3u };
        const int32_t lastStart = (Width * (Height - 1)) - k_WideLanes;

        // The border cells are all ocean, so a pair that wraps around the end of a row is ocean on both sides.
        for (int32_t i = 0; i < Width * (Height - 1); i += k_WideLanes)
        {
            const int32_t start = std::min(i, lastStart);
            const IntVector8 here = IntVector8::Load(labels + start);
            std::array<uint32_t, 4> differs{};
            uint32_t any = 0u;

            for (const size_t k : k_Forward)
            {
                const IntVector8 there = IntVector8::Load(labels + start + Offset[k]);
                differs[k] = here.CompareNotEqual(there).LaneBits() >> static_cast<uint32_t>(i - start);
                any |= differs[k];
            }

            if (any == 0u)
            {
                continue;
            }

            for (const size_t k : k_Forward)
            {
                for (uint32_t bits = differs[k]; bits != 0u; bits &= bits - 1u)
                {
                    const int32_t cell = i + std::countr_zero(bits);
                    ConsiderSaddle(in, cell, cell + Offset[k]);
                }
            }
        }
    }

    int32_t LakeSolver::State::FindLink(int32_t p, int32_t other)
    {
        Pool& pool = Pools[static_cast<size_t>(p)];
        int32_t before = -1;
        int32_t link = pool.FirstLink;

        while ((link >= 0) && (Links[static_cast<size_t>(link)].Other != other))
        {
            before = link;
            link = Links[static_cast<size_t>(link)].Next;
        }

        if (link < 0)
        {
            link = static_cast<int32_t>(Links.size());
            Links.push_back(PoolLink{ .Other = other, .Next = -1 });
            Links.push_back(PoolLink{ .Other = p, .Next = -1 });
            Borders.push_back(PoolBorder{ .RejectAboveM = k_Infinity, .LowestH = k_Infinity, .Best = { k_NoSaddle, k_NoSaddle } });

            for (const int32_t side : { link, link + 1 })
            {
                const int32_t twin = side ^ 1;
                Pool& owner = Pools[static_cast<size_t>(Links[static_cast<size_t>(twin)].Other)];
                Links[static_cast<size_t>(side)].Next = std::exchange(owner.FirstLink, side);
                owner.LastLink = (owner.LastLink < 0) ? side : owner.LastLink;
            }
        }
        else if (before >= 0)
        {
            // To the front: the next cells of this border look for the same pool.
            Links[static_cast<size_t>(before)].Next = Links[static_cast<size_t>(link)].Next;
            Links[static_cast<size_t>(link)].Next = std::exchange(pool.FirstLink, link);
            pool.LastLink = (pool.LastLink == link) ? before : pool.LastLink;
        }

        return link;
    }

    void LakeSolver::State::ConsiderSaddle(const LakeInputs& in, int32_t here, int32_t there)
    {
        const int32_t labelHere = Label[static_cast<size_t>(here)];
        const int32_t labelThere = Label[static_cast<size_t>(there)];
        const float height = std::max(in.GroundH[static_cast<size_t>(here)], in.GroundH[static_cast<size_t>(there)]);
        // The ocean has a long list, so the search goes through the other pool's.
        const bool swapped = labelHere == k_OceanPool;
        const int32_t found = swapped ? FindLink(labelThere, labelHere) : FindLink(labelHere, labelThere);
        PoolBorder& border = Borders[static_cast<size_t>(found / 2)];

        if (height > border.RejectAboveM)
        {
            return;
        }

        // The two sides see the same heights, so their best saddles are in the same bin.
        const int32_t bin = SaddleBin(height);

        if (bin > border.Best[0].Bin)
        {
            return;
        }

        const size_t sideHere = static_cast<size_t>(swapped ? ((found & 1) ^ 1) : (found & 1));
        border.RejectAboveM = (bin < border.Best[0].Bin) ? RejectAbove(height) : border.RejectAboveM;
        border.LowestH = std::min(border.LowestH, height);
        const Saddle out = MakeSaddle(in, bin, here, there);
        const Saddle back = MakeSaddle(in, bin, there, here);
        border.Best[sideHere] = SaddleBetter(out, border.Best[sideHere]) ? out : border.Best[sideHere];
        border.Best[sideHere ^ 1u] = SaddleBetter(back, border.Best[sideHere ^ 1u]) ? back : border.Best[sideHere ^ 1u];
    }

    Saddle LakeSolver::State::MakeSaddle(const LakeInputs& in, int32_t bin, int32_t here, int32_t there) const
    {
        const size_t hu = static_cast<size_t>(here);
        const size_t tu = static_cast<size_t>(there);
        float lowest = in.GroundH[tu];

        for (size_t k = 0u; k < 8u; ++k)
        {
            if ((Drain[tu] != k_Seed) || IsInside(there, k))
            {
                lowest = std::min(lowest, in.GroundH[static_cast<size_t>(there + Offset[k])]);
            }
        }

        return Saddle
        {
            .Bin = bin,
            .H = std::max(in.GroundH[hu], in.GroundH[tu]),
            .Drop = in.GroundH[tu] - lowest,
            .Tie = HashCell(static_cast<uint32_t>(there)),
            .CellHere = here,
            .CellThere = there,
            .Kept = in.PrevOutlet[hu] != 0u,
        };
    }

    const Saddle& LakeSolver::State::BestOf(int32_t link) const
    {
        return Borders[static_cast<size_t>(link / 2)].Best[static_cast<size_t>(link & 1)];
    }

    int32_t LakeSolver::State::LivePool(int32_t p)
    {
        int32_t live = p;

        while ((live > k_OceanPool) && (Pools[static_cast<size_t>(live)].MergedInto >= 0))
        {
            live = Pools[static_cast<size_t>(live)].MergedInto;
        }

        // Shortens the path for the next search.
        while ((p > k_OceanPool) && (p != live))
        {
            p = std::exchange(Pools[static_cast<size_t>(p)].MergedInto, live);
        }

        return live;
    }

    // Counts the ice-free cells of a pool below below_m, and their seepage. A pool that merged goes up from what its parts
    // counted.
    void LakeSolver::State::CountPoolBelow(const LakeInputs& in, const LakeParams& params, Pool& io_pool, float below_m)
    {
        if (below_m < io_pool.CountedBelowM)
        {
            // Start again from the pits.
            io_pool.CountedCells = 0;
            io_pool.CountedSeepUnits = 0;
            io_pool.FirstRim = -1;
            io_pool.LastRim = -1;

            for (int32_t part = static_cast<int32_t>(&io_pool - Pools.data()); part >= 0; part = Pools[static_cast<size_t>(part)].NextPart)
            {
                const int32_t pit = Pools[static_cast<size_t>(part)].Pit;
                NextRim[static_cast<size_t>(pit)] = io_pool.FirstRim;
                io_pool.FirstRim = pit;
                io_pool.LastRim = (io_pool.LastRim < 0) ? pit : io_pool.LastRim;
            }
        }

        io_pool.CountedBelowM = below_m;
        int32_t rim = io_pool.FirstRim;
        io_pool.FirstRim = -1;
        io_pool.LastRim = -1;
        Queue.clear();
        const auto visit = [&](int32_t cell)
        {
            if (in.GroundH[static_cast<size_t>(cell)] < below_m)
            {
                Queue.push_back(cell);
                return;
            }

            NextRim[static_cast<size_t>(cell)] = io_pool.FirstRim;
            io_pool.FirstRim = cell;
            io_pool.LastRim = (io_pool.LastRim < 0) ? cell : io_pool.LastRim;
        };

        while (rim >= 0)
        {
            const int32_t next = NextRim[static_cast<size_t>(rim)];
            visit(rim);
            rim = next;
        }

        while (!Queue.empty())
        {
            const int32_t cell = Queue.back();
            const size_t i = static_cast<size_t>(cell);
            Queue.pop_back();

            if (!UnderIce(in, i))
            {
                io_pool.CountedSeepUnits += std::llround(SeepRate(in, params, i) / k_SeepUnitMYr);
                ++io_pool.CountedCells;
            }

            for (size_t k = 0u; k < 8u; ++k)
            {
                const int32_t next = cell + Offset[k];

                if (Drain[static_cast<size_t>(next)] == ((k + 4u) & 7u))
                {
                    visit(next);
                }
            }
        }
    }

    // Finds the outlet of a pool, and the water that it loses when it stands full to it. Drops the links inside the pool.
    void LakeSolver::State::SolvePool(const LakeInputs& in, const LakeParams& params, int32_t p)
    {
        Pool& pool = Pools[static_cast<size_t>(p)];
        pool.Target = -1;
        pool.Outlet = k_NoSaddle;
        int32_t before = -1;

        for (int32_t link = pool.FirstLink; link >= 0; link = Links[static_cast<size_t>(link)].Next)
        {
            PoolLink& entry = Links[static_cast<size_t>(link)];
            entry.Other = LivePool(entry.Other);

            if (entry.Other == p)
            {
                (before < 0 ? pool.FirstLink : Links[static_cast<size_t>(before)].Next) = entry.Next;
                pool.LastLink = (pool.LastLink == link) ? before : pool.LastLink;
                continue;
            }

            before = link;

            if ((pool.Target < 0) || SaddleBetter(BestOf(link), pool.Outlet))
            {
                pool.Target = entry.Other;
                pool.Outlet = BestOf(link);
            }
        }

        CountPoolBelow(in, params, pool, pool.Outlet.H);
        const double evap = EvapAt(params, static_cast<double>(pool.Outlet.H));
        const double lossMYr = (evap * static_cast<double>(pool.CountedCells)) + (static_cast<double>(pool.CountedSeepUnits) * k_SeepUnitMYr);
        pool.Need = (pool.CountedCells > 0) ? (lossMYr * params.CellAreaM2) : 0.0;
        pool.Solved = true;
    }

    void LakeSolver::State::MergeInto(int32_t keep, int32_t gone)
    {
        Pool& a = Pools[static_cast<size_t>(keep)];
        Pool& b = Pools[static_cast<size_t>(gone)];

        if (b.FirstLink >= 0)
        {
            (a.LastLink < 0 ? a.FirstLink : Links[static_cast<size_t>(a.LastLink)].Next) = b.FirstLink;
            a.LastLink = b.LastLink;
        }

        Pools[static_cast<size_t>(a.LastPart)].NextPart = gone;
        a.LastPart = b.LastPart;
        a.SourceQ += b.SourceQ;

        if (b.FirstRim >= 0)
        {
            (a.LastRim < 0 ? a.FirstRim : NextRim[static_cast<size_t>(a.LastRim)]) = b.FirstRim;
            a.LastRim = b.LastRim;
        }

        // The counts of a part can go past the level of the merged pool, by the tolerance of a tie.
        a.CountedBelowM = std::max(a.CountedBelowM, b.CountedBelowM);
        a.CountedCells += b.CountedCells;
        a.CountedSeepUnits += b.CountedSeepUnits;
        a.CellCount += b.CellCount;
        a.Solved = false;
        b.MergedInto = keep;
    }

    // Fills Ring with p and the full pools that its overflow passes, when that path comes back to p.
    bool LakeSolver::State::FindRing(int32_t p)
    {
        Ring.assign(1u, p);
        int32_t c = LivePool(Pools[static_cast<size_t>(p)].Target);

        while (c != p)
        {
            if ((c <= k_OceanPool) || !Pools[static_cast<size_t>(c)].Full || (Ring.size() >= Pools.size()))
            {
                return false;
            }

            Ring.push_back(c);
            c = LivePool(Pools[static_cast<size_t>(c)].Target);
        }

        return true;
    }

    // Everything the ring's pools passed on went to the next pool of the ring, so what is left of their inflow came from
    // outside. The largest pool stays.
    void LakeSolver::State::MergeRing()
    {
        const auto cellCount = [this](int32_t p)
        {
            return Pools[static_cast<size_t>(p)].CellCount;
        };
        const int32_t keep = *std::ranges::max_element(Ring, {}, cellCount);
        double outside = 0.0;

        for (const int32_t p : Ring)
        {
            outside += Pools[static_cast<size_t>(p)].Received - Pools[static_cast<size_t>(p)].Passed;
        }

        for (const int32_t p : Ring)
        {
            if (p != keep)
            {
                MergeInto(keep, p);
            }
        }

        Pool& merged = Pools[static_cast<size_t>(keep)];
        merged.Received = std::max(outside, 0.0);
        merged.Passed = 0.0;
        merged.Full = false;
        Work.push_back(keep);
    }

    // Fill and spill. A full pool passes its inflow minus its losses to the pool past its best saddle; a closed one passes
    // nothing. The surplus moves along a work list, so the order of the pools does not matter. Full pools that spill in a ring
    // are one lake: the ring merges as soon as it closes, and only the merged pool is solved again. There is no limit on the
    // number of merges. A limit left pits beside a big lake unmerged: closed sinks that the lake still drained into, which
    // kept a whole river's sediment in one cell.
    // Two full pools at one level, the first spilling into the second, are one lake too: a route between them would have to go
    // up. They are known only when the water has settled, so they merge then, and the fill starts again. Each round merges at
    // least one pair, so this ends.
    void LakeSolver::State::SettleWater(const LakeInputs& in, const LakeParams& params)
    {
        const int32_t poolCount = static_cast<int32_t>(Pools.size());
        bool settled = false;

        while (!settled)
        {
            Work.clear();

            for (int32_t p = 1; p < poolCount; ++p)
            {
                Pool& pool = Pools[static_cast<size_t>(p)];
                pool.Received = 0.0;
                pool.Passed = 0.0;
                pool.Full = false;

                if (pool.MergedInto < 0)
                {
                    Work.push_back(p);
                }
            }

            for (size_t head = 0u; head < Work.size(); ++head)
            {
                const int32_t p = LivePool(Work[head]);
                Pool& pool = Pools[static_cast<size_t>(p)];

                if (!pool.Solved)
                {
                    SolvePool(in, params, p);
                }

                const double surplus = pool.SourceQ + pool.Received - pool.Need;
                const double more = surplus - pool.Passed;

                if ((surplus <= 0.0) || (more <= 0.0))
                {
                    continue;
                }

                // The last pool of a ring to become full closes it. A pool that was full before cannot close one.
                const bool closesRing = !std::exchange(pool.Full, true);
                const int32_t target = LivePool(pool.Target);

                if (target <= k_OceanPool)
                {
                    pool.Passed = surplus;
                }
                else if (closesRing && FindRing(p))
                {
                    MergeRing();
                }
                else
                {
                    pool.Passed = surplus;
                    Pools[static_cast<size_t>(target)].Received += more;
                    Work.push_back(target);
                }
            }

            settled = true;

            for (int32_t p = 1; p < poolCount; ++p)
            {
                Pool& pool = Pools[static_cast<size_t>(p)];

                if ((pool.MergedInto >= 0) || !pool.Full)
                {
                    continue;
                }

                const int32_t target = LivePool(pool.Target);

                if ((target <= k_OceanPool) || (target == p) || !Pools[static_cast<size_t>(target)].Full)
                {
                    continue;
                }

                // An earlier merge of this loop can have changed either one.
                for (const int32_t changed : { p, target })
                {
                    if (!Pools[static_cast<size_t>(changed)].Solved)
                    {
                        SolvePool(in, params, changed);
                    }
                }

                const double level = static_cast<double>(pool.Outlet.H);
                const double targetLevel = static_cast<double>(Pools[static_cast<size_t>(target)].Outlet.H);

                if (targetLevel >= level - SaddleTolM(level))
                {
                    MergeInto(target, p);
                    settled = false;
                }
            }
        }
    }

    // A pool that saddles below sea level join to the ocean stands full: the sea supplies its losses. As a closed basin it
    // never flooded (ErosionOceanUpdateCS skips those), and a coast cell subsided alone to -300 m. A rim above the sea stays
    // closed (a Dead Sea).
    void LakeSolver::State::OpenSeaPools(const LakeParams& params)
    {
        Queue.clear();
        const auto openNextTo = [&](int32_t p, bool ocean_only)
        {
            for (int32_t link = Pools[static_cast<size_t>(p)].FirstLink; link >= 0; link = Links[static_cast<size_t>(link)].Next)
            {
                const PoolLink& entry = Links[static_cast<size_t>(link)];
                const int32_t other = LivePool(entry.Other);
                const int32_t opened = ocean_only ? p : other;

                if (((other == k_OceanPool) == ocean_only) && (opened != k_OceanPool) &&
                    !Pools[static_cast<size_t>(opened)].Sea && (static_cast<double>(Borders[static_cast<size_t>(link / 2)].LowestH) < params.SeaLevelM))
                {
                    Pools[static_cast<size_t>(opened)].Sea = true;
                    Queue.push_back(opened);
                }
            }
        };

        for (int32_t p = 1; p < static_cast<int32_t>(Pools.size()); ++p)
        {
            if (Pools[static_cast<size_t>(p)].MergedInto < 0)
            {
                openNextTo(p, true);
            }
        }

        for (size_t head = 0u; head < Queue.size(); ++head)
        {
            openNextTo(Queue[head], false);
        }
    }

    void LakeSolver::State::SetLakeLevels(const LakeInputs& in, const LakeParams& params, const LakeOutputs& out, LakeStats& io_stats)
    {
        Lakes.clear();
        LakeCells.clear();

        for (int32_t p = 1; p < static_cast<int32_t>(Pools.size()); ++p)
        {
            const Pool& pool = Pools[static_cast<size_t>(p)];

            if (pool.MergedInto >= 0)
            {
                continue;
            }

            ++io_stats.Depressions;

            if (pool.Outlet.CellHere < 0)
            {
                continue;
            }

            // Pools that merged over a saddle as high as the outlet (within the tolerance) meet in a cell that is not below
            // the level. The route to the outlet has to cross it: without it the far side of the lake had no route and
            // drained into any dry pit beside it. The outlet cell itself is such a cell too.
            const bool open = pool.Full || pool.Sea;
            const float rim = pool.Outlet.H;
            const double level = static_cast<double>(rim);
            const double levelTop = level + SaddleTolM(level);
            const float nearTop = static_cast<float>(levelTop);
            const float top = (static_cast<double>(nearTop) > levelTop) ? std::nextafter(nearTop, -k_Infinity) : nearTop;
            const size_t firstCell = LakeCells.size();
            const float openState = open ? 1.0f : 3.0f;
            int64_t iceFree = 0;
            float floorM = k_Infinity;
            const auto addCell = [&](int32_t cell)
            {
                const size_t i = static_cast<size_t>(cell);
                LakeCells.push_back(cell);

                if (in.GroundH[i] < rim)
                {
                    floorM = std::min(floorM, in.GroundH[i]);

                    if (!UnderIce(in, i))
                    {
                        out.State[i] = openState;
                        ++iceFree;
                    }
                }
            };
            ForEachCellBelow(in, p, top, addCell);

            if (iceFree == 0)
            {
                LakeCells.resize(firstCell);
                continue;
            }

            if (open)
            {
                ++io_stats.OpenLakes;
                io_stats.OpenCells += iceFree;
            }
            else
            {
                // A closed lake covers the lowest cells whose losses match its inflow. The rest is dry floor (state 3).
                SortedFloor.clear();

                for (size_t c = firstCell; c < LakeCells.size(); ++c)
                {
                    const float ground = in.GroundH[static_cast<size_t>(LakeCells[c])];

                    if (ground < rim)
                    {
                        SortedFloor.emplace_back(ground, LakeCells[c]);
                    }
                }

                std::ranges::sort(SortedFloor);
                const double inflow = pool.SourceQ + pool.Received;
                const double evap = EvapAt(params, level);
                double loss = 0.0;
                double surface = level;
                int64_t wetCells = 0;

                for (const auto& [ground, cell] : SortedFloor)
                {
                    const size_t i = static_cast<size_t>(cell);
                    const bool dryUnderIce = UnderIce(in, i);
                    loss += dryUnderIce ? 0.0 : ((evap + SeepRate(in, params, i)) * params.CellAreaM2);

                    if (loss >= inflow)
                    {
                        surface = static_cast<double>(ground);
                        break;
                    }

                    if (!dryUnderIce)
                    {
                        out.State[i] = 2.0f;
                        ++wetCells;
                    }
                }

                if (wetCells > 0)
                {
                    ++io_stats.ClosedLakes;
                    io_stats.ClosedCells += wetCells;
                    io_stats.MaxClosedDepthM = std::max(io_stats.MaxClosedDepthM, surface - static_cast<double>(floorM));
                }
                else
                {
                    ++io_stats.DryBasins;
                }
            }

            const int32_t lake = static_cast<int32_t>(Lakes.size());

            for (size_t c = firstCell; c < LakeCells.size(); ++c)
            {
                LakeOf[static_cast<size_t>(LakeCells[c])] = lake;
            }

            // Lake cells with no way to the outlet inside the lake drain over land, as dry cells do.
            MeasureRoutes(lake, pool.Outlet.CellHere);
            size_t kept = firstCell;

            for (size_t c = firstCell; c < LakeCells.size(); ++c)
            {
                const int32_t cell = LakeCells[c];

                if (RouteDist[static_cast<size_t>(cell)] >= 0)
                {
                    LakeCells[kept++] = cell;
                }
                else
                {
                    LakeOf[static_cast<size_t>(cell)] = -1;
                }
            }

            LakeCells.resize(kept);
            out.Outlet[static_cast<size_t>(pool.Outlet.CellHere)] = 1u;
            Lakes.push_back(LakeBody
            {
                .FirstCell = static_cast<int32_t>(firstCell),
                .EndCell = static_cast<int32_t>(LakeCells.size()),
                .OutletCell = pool.Outlet.CellHere,
                .SpillsInto = pool.Outlet.CellThere,
                .LevelM = std::nextafter(nearTop, k_Infinity),
                .LossM3Yr = open ? 0.0f : static_cast<float>(pool.Need),
                .Filled = false,
            });
        }
    }

    // The routing surface: an eps flood from the ocean and the border, the surface the GPU fill keeps. A lake fills to its own
    // level, or to just above the cell it spills into where that is higher. So every cell has a lower neighbour, and no river can
    // end on land. Before, each lake got its level alone, and a river stopped where the next lake stood one float step above
    // the spillway.
    // The flood runs in float with the GPU fill's arithmetic, so the GPU passes start at or above their own fill.
    void LakeSolver::State::FloodLand(const LakeInputs& in, const LakeParams& params, const LakeOutputs& out)
    {
        const int32_t count = Width * Height;
        const FloatVector8 dry = FloatVector8::Replicate(k_Infinity);
        FillEpsDiagonalM = params.FillEpsM * 1.41421356237310f;

        for (int32_t i = 0; i < count; i += k_WideLanes)
        {
            const int32_t start = std::min(i, count - k_WideLanes);
            const VectorMask8 seed = VectorMask8::LoadBytes(in.IsSeed.data() + start);
            math::Select(seed, dry, FloatVector8::Load(in.GroundH.data() + start)).Store(out.Water.data() + start);
        }

        FillLakesInOrder(in, out);
        Flood.Begin(Width, Height, params.FillEpsM, in.GroundH, out.Water);

        // The other lakes fill when the flood reaches the cell they spill into.
        NextLakeInto.assign(Lakes.size(), -1);
        SpillCells.clear();
        size_t dryLakes = 0u;

        for (size_t l = 0u; l < Lakes.size(); ++l)
        {
            const LakeBody& body = Lakes[l];

            if (body.Filled)
            {
                continue;
            }

            for (int32_t c = body.FirstCell; c < body.EndCell; ++c)
            {
                Flood.BlockCell(LakeCells[static_cast<size_t>(c)]);
            }

            const size_t into = static_cast<size_t>(body.SpillsInto);
            NextLakeInto[l] = FirstLakeInto[into];
            FirstLakeInto[into] = static_cast<int32_t>(l);
            SpillCells.push_back(body.SpillsInto);
            Flood.AlwaysPop(body.SpillsInto);
            ++dryLakes;
        }

        Flood.Start();
        FloodNode node{};

        while (true)
        {
            if (Flood.Pop(node))
            {
                for (int32_t l = FirstLakeInto[static_cast<size_t>(node.Cell)]; l >= 0; l = NextLakeInto[static_cast<size_t>(l)])
                {
                    LakeBody& body = Lakes[static_cast<size_t>(l)];

                    if (!body.Filled)
                    {
                        FillLake(body, node.WaterM, out);
                        dryLakes -= 1u + FillWaitingLakes(in, out, l);
                    }
                }

                Flood.Spread(node);
            }
            else if (dryLakes > 0u)
            {
                const int32_t lake = FillNextClosedLake(out);
                dryLakes -= 1u + FillWaitingLakes(in, out, lake);
            }
            else
            {
                break;
            }
        }
    }

    void LakeSolver::State::TellFlood(const LakeBody& body, const LakeOutputs& out)
    {
        for (int32_t c = body.FirstCell; c < body.EndCell; ++c)
        {
            const int32_t cell = LakeCells[static_cast<size_t>(c)];
            Flood.SetWater(cell, out.Water[static_cast<size_t>(cell)]);
        }
    }

    SpillPath LakeSolver::State::FindSpillPath(const LakeInputs& in, const LakeBody& body) const
    {
        int32_t last = -1;
        int32_t cell = body.SpillsInto;

        while (true)
        {
            const size_t i = static_cast<size_t>(cell);
            const bool seed = Drain[i] == k_Seed;

            if (seed || (LakeOf[i] >= 0))
            {
                return SpillPath{ .Lake = seed ? k_NoLake : LakeOf[i], .NextWaiting = -1, .FirstWaiting = -1, .LastGround = last, .End = cell };
            }

            if (Drain[i] == k_NoDrain)
            {
                return SpillPath{ .Lake = k_NeedsFlood, .NextWaiting = -1, .FirstWaiting = -1, .LastGround = -1, .End = -1 };
            }

            const int32_t next = cell + Offset[Drain[i]];

            if (in.GroundH[i] < in.GroundH[static_cast<size_t>(next)] + FillEpsDiagonalM)
            {
                return SpillPath{ .Lake = k_NeedsFlood, .NextWaiting = -1, .FirstWaiting = -1, .LastGround = -1, .End = -1 };
            }

            last = cell;
            cell = next;
        }
    }

    void LakeSolver::State::FillLakesInOrder(const LakeInputs& in, const LakeOutputs& out)
    {
        SpillPaths.clear();

        for (const LakeBody& body : Lakes)
        {
            SpillPaths.push_back(FindSpillPath(in, body));
        }

        for (size_t l = 0u; l < Lakes.size(); ++l)
        {
            if (SpillPaths[l].Lake >= 0)
            {
                SpillPaths[l].NextWaiting = std::exchange(SpillPaths[static_cast<size_t>(SpillPaths[l].Lake)].FirstWaiting, static_cast<int32_t>(l));
            }
        }

        Work.clear();

        for (size_t l = 0u; l < Lakes.size(); ++l)
        {
            if (SpillPaths[l].Lake == k_NoLake)
            {
                Work.push_back(static_cast<int32_t>(l));
            }
        }

        FillWorkList(in, out);
    }

    // Fills the lakes of Work, each after the lake it waits for, and then the lakes that wait for them. Work has every lake that
    // filled when this returns.
    void LakeSolver::State::FillWorkList(const LakeInputs& in, const LakeOutputs& out)
    {
        size_t kept = 0u;

        for (size_t head = 0u; head < Work.size(); ++head)
        {
            const int32_t lake = Work[head];
            LakeBody& body = Lakes[static_cast<size_t>(lake)];
            const SpillPath& path = SpillPaths[static_cast<size_t>(lake)];
            const float end = out.Water[static_cast<size_t>(path.End)];
            const bool straight = path.LastGround < 0;

            if (body.Filled || (!straight && (in.GroundH[static_cast<size_t>(path.LastGround)] < end + FillEpsDiagonalM)))
            {
                continue;
            }

            FillLake(body, straight ? end : in.GroundH[static_cast<size_t>(body.SpillsInto)], out);
            Work[kept++] = lake;

            for (int32_t waiting = path.FirstWaiting; waiting >= 0; waiting = SpillPaths[static_cast<size_t>(waiting)].NextWaiting)
            {
                Work.push_back(waiting);
            }
        }

        Work.resize(kept);
    }

    // After the flood filled a lake: fills the lakes that waited for it, and tells the flood. Returns the number of lakes.
    size_t LakeSolver::State::FillWaitingLakes(const LakeInputs& in, const LakeOutputs& out, int32_t filled_lake)
    {
        TellFlood(Lakes[static_cast<size_t>(filled_lake)], out);
        Work.clear();

        for (int32_t lake = SpillPaths[static_cast<size_t>(filled_lake)].FirstWaiting; lake >= 0; lake = SpillPaths[static_cast<size_t>(lake)].NextWaiting)
        {
            Work.push_back(lake);
        }

        FillWorkList(in, out);

        for (const int32_t lake : Work)
        {
            TellFlood(Lakes[static_cast<size_t>(lake)], out);
        }

        return Work.size();
    }

    // Closed basins can spill into each other. Then the flood never reaches their outlets, and the one with the lowest other
    // rim opens there.
    int32_t LakeSolver::State::FillNextClosedLake(const LakeOutputs& out)
    {
        struct Entry
        {
            float LevelM;
            float WaterM;
            int32_t Into;
            int32_t Cell;
            int32_t Lake;

            auto operator<=>(const Entry&) const = default;
        };

        Entry best{ k_Infinity, k_Infinity, 0, 0, 0 };

        for (size_t l = 0u; l < Lakes.size(); ++l)
        {
            const LakeBody& body = Lakes[l];

            for (int32_t c = body.FirstCell; !body.Filled && (c < body.EndCell); ++c)
            {
                const int32_t cell = LakeCells[static_cast<size_t>(c)];

                for (const int32_t offset : Offset)
                {
                    const float water = out.Water[static_cast<size_t>(cell + offset)];

                    if (water < k_Infinity)
                    {
                        best = std::min(best, Entry{ std::max(body.LevelM, water), water, cell + offset, cell, static_cast<int32_t>(l) });
                    }
                }
            }
        }

        LakeBody& body = Lakes[static_cast<size_t>(best.Lake)];
        body.OutletCell = best.Cell;
        body.SpillsInto = best.Into;

        for (int32_t c = body.FirstCell; c < body.EndCell; ++c)
        {
            RouteDist[static_cast<size_t>(LakeCells[static_cast<size_t>(c)])] = -1;
        }

        MeasureRoutes(best.Lake, best.Cell);
        FillLake(body, best.WaterM, out);
        return best.Lake;
    }

    // The cost is 2 per straight step and 3 per diagonal one (close to round), times the route cost of the cell. With an equal
    // cost everywhere rivers built straight deltas at 45 degrees.
    void LakeSolver::State::MeasureRoutes(int32_t lake, int32_t outlet_cell)
    {
        RouteDist[static_cast<size_t>(outlet_cell)] = 0;
        RouteBucket[0].push_back(outlet_cell);
        size_t waiting = 1u;

        for (int32_t cost = 0; waiting > 0u; ++cost)
        {
            std::vector<int32_t>& bucket = RouteBucket[static_cast<size_t>(cost % k_RouteBuckets)];

            for (const int32_t cell : bucket)
            {
                if (cost > RouteDist[static_cast<size_t>(cell)])
                {
                    continue;
                }

                for (size_t k = 0u; k < 8u; ++k)
                {
                    const size_t next = static_cast<size_t>(cell + Offset[k]);

                    if (LakeOf[next] != lake)
                    {
                        continue;
                    }

                    const int32_t nextCost = cost + (static_cast<int32_t>(2u + (k & 1u)) * static_cast<int32_t>(RouteCost[next]));

                    if ((RouteDist[next] < 0) || (nextCost < RouteDist[next]))
                    {
                        RouteDist[next] = nextCost;
                        RouteBucket[static_cast<size_t>(nextCost % k_RouteBuckets)].push_back(static_cast<int32_t>(next));
                        ++waiting;
                    }
                }
            }

            waiting -= bucket.size();
            bucket.clear();
        }
    }

    // Lake cells step up from the outlet by half the cost of the way to it, in float steps. A step costs at least 2, so the
    // surface rises on every route.
    void LakeSolver::State::FillLake(LakeBody& io_body, float water_below_m, const LakeOutputs& out)
    {
        const float base = std::max(io_body.LevelM, water_below_m + SurfaceStep(water_below_m));
        const float step = SurfaceStep(base);

        for (int32_t c = io_body.FirstCell; c < io_body.EndCell; ++c)
        {
            const size_t cell = static_cast<size_t>(LakeCells[static_cast<size_t>(c)]);
            out.Water[cell] = base + (static_cast<float>(RouteDist[cell] / 2) * step);
            out.Receiver[cell] = k_LakeInterior;
        }

        io_body.Filled = true;
        out.Loss[static_cast<size_t>(io_body.OutletCell)] = io_body.LossM3Yr;
        out.Receiver[static_cast<size_t>(io_body.OutletCell)] = io_body.SpillsInto;
    }

    // Past each outlet, a few cells of single flow, down the steepest ground among the neighbours that are lower on the routing
    // surface. It stops at a seed (ocean, border), a lake, or a cell that already has a receiver.
    void LakeSolver::State::RouteSpillways(const LakeInputs& in, const LakeOutputs& out)
    {
        for (const LakeBody& body : Lakes)
        {
            int32_t cell = body.SpillsInto;

            for (int32_t step = 0; step < k_SpillwayCells; ++step)
            {
                const size_t cu = static_cast<size_t>(cell);

                if ((Drain[cu] == k_Seed) || (LakeOf[cu] >= 0) || (out.Receiver[cu] >= 0))
                {
                    break;
                }

                int32_t best = -1;
                double bestSlope = -std::numeric_limits<double>::infinity();

                for (size_t k = 0u; k < 8u; ++k)
                {
                    const size_t next = static_cast<size_t>(cell + Offset[k]);
                    const double drop = static_cast<double>(in.GroundH[cu]) - static_cast<double>(in.GroundH[next]);
                    const double slope = ((k & 1u) != 0u) ? (drop / k_Sqrt2) : drop;

                    if ((out.Water[next] < out.Water[cu]) && (slope > bestSlope))
                    {
                        bestSlope = slope;
                        best = static_cast<int32_t>(next);
                    }
                }

                if (best < 0)
                {
                    break;
                }

                out.Receiver[cu] = best;
                cell = best;
            }
        }
    }

    void LakeSolver::State::ResetCells()
    {
        for (const int32_t cell : LakeCells)
        {
            LakeOf[static_cast<size_t>(cell)] = -1;
            RouteDist[static_cast<size_t>(cell)] = -1;
        }

        for (const int32_t cell : SpillCells)
        {
            FirstLakeInto[static_cast<size_t>(cell)] = -1;
        }
    }
}

namespace
{
    uint32_t HashCell(uint32_t c)
    {
        c ^= c >> 16u;
        c *= 0x7feb352du;
        c ^= c >> 15u;
        c *= 0x846ca68bu;
        c ^= c >> 16u;
        return c;
    }

    double SaddleTolM(double h)
    {
        const float lowF = static_cast<float>(h);
        const double ulp = static_cast<double>(std::nextafter(lowF, k_Infinity) - lowF);
        return std::max(ulp, k_SaddleTolM);
    }

    int32_t SaddleBin(float h)
    {
        return static_cast<int32_t>(std::floor(static_cast<double>(h) * k_SaddleBinsPerM));
    }

    float RejectAbove(float h)
    {
        return std::nextafter(static_cast<float>(static_cast<double>(h) + (2.0 * k_SaddleTolM)), k_Infinity);
    }

    bool SaddleBetter(const Saddle& a, const Saddle& b)
    {
        if (a.Bin != b.Bin)
        {
            return a.Bin < b.Bin;
        }

        if (a.Kept != b.Kept)
        {
            return a.Kept;
        }

        if (a.Drop != b.Drop)
        {
            return a.Drop > b.Drop;
        }

        if (a.Tie != b.Tie)
        {
            return a.Tie > b.Tie;
        }

        if (a.H != b.H)
        {
            return a.H < b.H;
        }

        return a.CellHere < b.CellHere;
    }

    float SurfaceStep(float level_m)
    {
        const float low = std::abs(level_m);
        const float high = std::abs(level_m + 1.0f);
        const float largest = std::max(low, high);
        return std::nextafter(largest, k_Infinity) - largest;
    }

    double SeepRate(const LakeInputs& in, const LakeParams& params, size_t i)
    {
        double rate = k_NoStrataSeepMYr;

        if (!in.Strata.empty())
        {
            const geo::StrataGpuModel& model = in.Strata[planet::erosion::SurfaceModel(in.StrataIndex[i], in.FillIndex[i], in.RockLayer[i])];
            const uint32_t family = std::min(planet::erosion::SurfaceFamily(model, in.RockLayer[i]), static_cast<uint32_t>(k_FamilySeepMYr.size() - 1u));
            rate = k_FamilySeepMYr[family];
        }

        const double t = std::clamp(static_cast<double>(in.SedimentH[i]) / k_MudSealM, 0.0, 1.0);
        const double seal = t * t * (3.0 - (2.0 * t));
        return params.SeepScale * (rate + ((k_MudSeepMYr - rate) * seal));
    }

    double EvapAt(const LakeParams& params, double level_m)
    {
        const double tempC = params.SeaLevelTempC - (params.LapseKPerM * std::max(level_m - params.SeaLevelM, 0.0));
        return params.EvapM0 * std::max(tempC, 0.0) / 20.0;
    }

    bool UnderIce(const LakeInputs& in, size_t i)
    {
        return !in.IceH.empty() && (in.IceH[i] > k_IceNoLakeM);
    }

    std::vector<uint8_t> LakeRouteCostGrid(int32_t width, int32_t height)
    {
        const auto cornerValue = [](int32_t cx, int32_t cy) -> double
        {
            const uint32_t key = (static_cast<uint32_t>(cy) * 73856093u) ^ (static_cast<uint32_t>(cx) * 19349663u);
            return static_cast<double>(HashCell(key)) / static_cast<double>(std::numeric_limits<uint32_t>::max());
        };

        std::vector<uint8_t> costs(static_cast<size_t>(width) * static_cast<size_t>(height), 1u);
        // The two horizontal lerps of each column. They are the same for all rows of a band of squares.
        std::vector<double> top(static_cast<size_t>(width));
        std::vector<double> bottom(static_cast<size_t>(width));
        const DoubleVector levels = DoubleVector::Replicate(static_cast<double>(k_LakeRouteCosts));
        const IntVector4 lastCost = IntVector4::Replicate(k_LakeRouteCosts - 1);
        const IntVector4 firstCost = IntVector4::Replicate(1);

        for (int32_t cy = 0; cy * k_LakeRouteCells < height; ++cy)
        {
            for (int32_t cx = 0; cx * k_LakeRouteCells < width; ++cx)
            {
                const double topLeft = cornerValue(cx, cy);
                const double topRight = cornerValue(cx + 1, cy);
                const double bottomLeft = cornerValue(cx, cy + 1);
                const double bottomRight = cornerValue(cx + 1, cy + 1);

                for (int32_t x = cx * k_LakeRouteCells; x < std::min((cx + 1) * k_LakeRouteCells, width); ++x)
                {
                    const double tx =
                        static_cast<double>(x % k_LakeRouteCells) / static_cast<double>(k_LakeRouteCells);
                    top[static_cast<size_t>(x)] = std::lerp(topLeft, topRight, tx);
                    bottom[static_cast<size_t>(x)] = std::lerp(bottomLeft, bottomRight, tx);
                }
            }

            for (int32_t y = cy * k_LakeRouteCells; y < std::min((cy + 1) * k_LakeRouteCells, height); ++y)
            {
                const double fraction =
                    static_cast<double>(y % k_LakeRouteCells) / static_cast<double>(k_LakeRouteCells);
                const DoubleVector ty = DoubleVector::Replicate(fraction);
                uint8_t* const row = costs.data() + (static_cast<size_t>(y) * static_cast<size_t>(width));

                for (int32_t x = 0; x < width; x += 4)
                {
                    const size_t first = static_cast<size_t>(std::min(x, width - 4));
                    const DoubleVector a = DoubleVector::Load(top.data() + first);
                    const DoubleVector b = DoubleVector::Load(bottom.data() + first);
                    const DoubleVector pattern = math::Lerp(a, b, ty) * levels;
                    (pattern.ToInt().Min(lastCost) + firstCost).StoreBytes(row + first);
                }
            }
        }

        return costs;
    }
}
//NOLINTEND(readability-identifier-length)
