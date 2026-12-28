#include "ReferenceLakes.hpp"
#include "geo/Strata.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <queue>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

// The first version of the erosion lake solver, kept as the reference for LakeSolver.
// Fill-spill-merge after Barnes, Callaghan and Wickert (2021), with the depression hierarchy of Barnes et al. (2020)
// built as pools that merge only when both are full at their shared saddle. All host math is in double: float spacing
// near 8 km is 1e-3 m, the size of the fill epsilon (erosion README, "Ocean, Lakes (S2), and Inherited
// Lakes").
namespace
{
    using planet::erosion::LakeInputs;
    using planet::erosion::LakeParams;

    constexpr int32_t k_Dx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
    constexpr int32_t k_Dy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };
    constexpr double k_Dist[8]{ 1.0, 1.4142135623730951, 1.0, 1.4142135623730951, 1.0, 1.4142135623730951, 1.0, 1.4142135623730951 };
    constexpr int32_t k_OceanPool = 0;
    // LakeOutputs.Receiver of a cell inside a lake or closed basin (Drainage.slang has the same value).
    constexpr int32_t k_LakeInterior = -2;

    // Floor seepage per rock family (m/yr of water over the lake area), in geo::RockFamily order. Karst and
    // fractured basalt drain lakes; shale, granite and permafrost hold them.
    constexpr std::array<double, 10> k_FamilySeepMYr{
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
    constexpr double k_SeepUnitMYr = 1.0 / 4294967296.0;

    // Outlet tie-break (erosion README, "Ocean, Lakes (S2), and Inherited Lakes"): saddles within this of
    // each other count as equal height.
    constexpr double k_SaddleTolM = 1.0e-3;
    // The spillway past an outlet routes D8 for this many cells, so the eps flat past the rim does not split it again.
    constexpr int32_t k_SpillwayCells = 8;
    // The cost to cross a lake cell is 1 to k_LakeRouteCosts, from a smooth pattern with a period of k_LakeRouteCells.
    constexpr int32_t k_LakeRouteCells = 6;
    constexpr int32_t k_LakeRouteCosts = 4;

    struct Saddle
    {
        double H;
        int32_t CellHere;
        int32_t CellThere;
        // ground drop from CellThere to its lowest neighbour: the steepest exit wins a near tie
        float Drop;
        uint32_t Tie;
        // CellHere was an outlet at the last update (hysteresis)
        bool Kept;
    };

    uint32_t HashCell(uint32_t c)
    {
        c ^= c >> 16u;
        c *= 0x7feb352du;
        c ^= c >> 15u;
        c *= 0x846ca68bu;
        c ^= c >> 16u;
        return c;
    }

    // Two saddles this close to each other count as equal height.
    double SaddleTolM(double h)
    {
        const float lowF = static_cast<float>(h);
        const double ulp = static_cast<double>(std::nextafter(lowF, std::numeric_limits<float>::infinity()) - lowF);
        return std::max(ulp, k_SaddleTolM);
    }

    bool SaddleBetter(const Saddle& a, const Saddle& b)
    {
        const double binA = std::floor(a.H * 1000.0);
        const double binB = std::floor(b.H * 1000.0);

        if (binA != binB)
        {
            return binA < binB;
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

    // The saddles between two pools.
    struct Border
    {
        Saddle Best;
        double LowestH;

        void Add(const Border& other)
        {
            LowestH = std::min(LowestH, other.LowestH);
            Best = SaddleBetter(other.Best, Best) ? other.Best : Best;
        }
    };

    // A lake or closed basin on the routing surface.
    struct LakeBody
    {
        int32_t PoolIndex;
        int32_t OutletCell;
        int32_t SpillsInto;
        float LevelM;
        float LossM3Yr;
        bool Filled;
    };

    // A way into a lake that the flood found beside its outlet.
    struct Detour
    {
        float LevelM;
        float WaterM;
        int32_t SpillsInto;
        int32_t OutletCell;
        int32_t Lake;

        auto operator<=>(const Detour&) const = default;
    };

    // The step that keeps heights apart in float from level_m up to 1 m above it.
    [[nodiscard]] float SurfaceStep(float level_m);
    [[nodiscard]] int32_t LakeRouteCost(int32_t x, int32_t y);

    struct Pool
    {
        std::vector<int32_t> Cells;
        double SourceQ;
        std::unordered_map<int32_t, Border> Nbrs;
        bool Live;
    };

    double SeepRate(const LakeInputs& in, const LakeParams& params, size_t i)
    {
        double rate = k_NoStrataSeepMYr;

        if (!in.Strata.empty())
        {
            const geo::StrataGpuModel& model = in.Strata[in.StrataIndex[i]];
            const uint32_t layer = std::min(in.RockLayer[i], geo::k_StrataMaxLayers);
            const uint32_t family = std::min(model.Layers[layer].Info[0], static_cast<uint32_t>(k_FamilySeepMYr.size() - 1u));
            rate = k_FamilySeepMYr[family];
        }

        const double t = std::clamp(static_cast<double>(in.SedimentH[i]) / k_MudSealM, 0.0, 1.0);
        const double seal = t * t * (3.0 - (2.0 * t));
        return params.SeepScale * (rate + ((k_MudSeepMYr - rate) * seal));
    }

    double EvapAt(const LakeParams& params, double level_m)
    {
        const double tempC = params.SeaLevelTempC - (0.0065 * std::max(level_m - params.SeaLevelM, 0.0));
        return params.EvapM0 * std::max(tempC, 0.0) / 20.0;
    }
}

namespace reference
{
    using planet::erosion::LakeOutputs;
    using planet::erosion::LakeStats;

    LakeStats SolveLakes(const LakeInputs& in,
                         const LakeParams& params,
                         const LakeOutputs& out)
    {
        const std::span<float> out_water = out.Water;
        const std::span<float> out_state = out.State;
        const int32_t w = in.Width;
        const int32_t h = in.Height;
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        LakeStats stats{};
        std::vector<double> g(n, 0.0);
        bool anySeed = false;

        for (size_t i = 0u; i < n; ++i)
        {
            g[i] = static_cast<double>(in.GroundH[i]);
            anySeed = anySeed || (in.IsSeed[i] != 0u);
        }

        std::fill(out_state.begin(), out_state.end(), 0.0f);
        std::fill(out.Outlet.begin(), out.Outlet.end(), uint8_t{ 0u });
        std::fill(out.Receiver.begin(), out.Receiver.end(), -1);
        std::fill(out.Loss.begin(), out.Loss.end(), 0.0f);

        if (!anySeed)
        {
            std::cerr << "PlanetErosionPatch: lakes: the patch has no ocean or border cell to drain to\n";
            std::copy(in.GroundH.begin(), in.GroundH.end(), out_water.begin());
            return stats;
        }

        // 1. Receivers: the steepest strictly lower neighbour. Flats are resolved below.
        std::vector<int32_t> rcv(n, -1);

        for (int32_t y = 0; y < h; ++y)
        {
            for (int32_t x = 0; x < w; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w)) + static_cast<size_t>(x);

                if (in.IsSeed[i] != 0u)
                {
                    continue;
                }

                float best = 0.0f;
                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = x + k_Dx[k];
                    const int32_t ny = y + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                    {
                        continue;
                    }

                    const size_t ni = (static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx);
                    const float drop = in.GroundH[i] - in.GroundH[ni];
                    const float slope = ((k & 1) != 0) ? (drop * 0.70710678f) : drop;

                    if (slope > best)
                    {
                        best = slope;
                        rcv[i] = static_cast<int32_t>(ni);
                    }
                }

            }
        }

        // Flats: a flat cell drains to an equal neighbour that already drains, breadth first from the flat's lower
        // edge. A flat with no lower edge is one pit: all its cells drain to its first cell.
        {
            std::vector<int32_t> fq;
            for (size_t i = 0u; i < n; ++i)
            {
                if (rcv[i] >= 0 || in.IsSeed[i] != 0u)
                {
                    fq.push_back(static_cast<int32_t>(i));
                }
            }

            const auto spreadFlat = [&](std::vector<int32_t>& q, size_t head)
            {
                for (; head < q.size(); ++head)
                {
                    const int32_t c = q[head];
                    const int32_t cx = c % w;
                    const int32_t cy = c / w;
                    for (int32_t k = 0; k < 8; ++k)
                    {
                        const int32_t nx = cx + k_Dx[k];
                        const int32_t ny = cy + k_Dy[k];
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                        {
                            continue;
                        }
                        const size_t ni = (static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx);
                        if (rcv[ni] < 0 && in.IsSeed[ni] == 0u && g[ni] == g[static_cast<size_t>(c)] && ni != static_cast<size_t>(q[0]))
                        {
                            rcv[ni] = c;
                            q.push_back(static_cast<int32_t>(ni));
                        }
                    }
                }
            };

            spreadFlat(fq, 0u);
            std::vector<int32_t> pitQ;
            for (size_t i = 0u; i < n; ++i)
            {
                if (rcv[i] < 0 && in.IsSeed[i] == 0u)
                {
                    pitQ.assign(1u, static_cast<int32_t>(i));
                    spreadFlat(pitQ, 0u);
                }
            }
        }

        // 2. Pool labels: every cell takes the label of the pit (or the ocean) that its receiver chain ends in.
        std::vector<int32_t> label(n, -1);
        std::vector<int32_t> chain;
        int32_t poolCount = 1;

        for (size_t i = 0u; i < n; ++i)
        {
            if (in.IsSeed[i] != 0u)
            {
                label[i] = k_OceanPool;
            }
        }

        for (size_t i = 0u; i < n; ++i)
        {
            if (rcv[i] < 0 && in.IsSeed[i] == 0u)
            {
                label[i] = poolCount++;
            }
        }

        for (size_t start = 0u; start < n; ++start)
        {
            chain.clear();
            int32_t c = static_cast<int32_t>(start);

            while (label[static_cast<size_t>(c)] < 0 && rcv[static_cast<size_t>(c)] >= 0)
            {
                chain.push_back(c);
                c = rcv[static_cast<size_t>(c)];
            }

            for (const int32_t q : chain)
            {
                label[static_cast<size_t>(q)] = label[static_cast<size_t>(c)];
            }
        }

        std::vector<Pool> pools(static_cast<size_t>(poolCount));
        std::vector<double> seep(n, 0.0);

        for (size_t i = 0u; i < n; ++i)
        {
            Pool& p = pools[static_cast<size_t>(label[i])];
            p.Cells.push_back(static_cast<int32_t>(i));
            p.SourceQ += std::trunc(static_cast<double>(in.WaterSource[i]) * 256.0) / 256.0;
            seep[i] = SeepRate(in, params, i);
        }

        // 3. Saddles: the lowest max(g_i, g_j) over each pair of touching pools.
        const auto makeSaddle = [&](size_t here, size_t there) -> Saddle
        {
            const int32_t tx = static_cast<int32_t>(there % static_cast<size_t>(w));
            const int32_t ty = static_cast<int32_t>(there / static_cast<size_t>(w));
            double lowest = g[there];
            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = tx + k_Dx[k];
                const int32_t ny = ty + k_Dy[k];
                if (nx >= 0 && ny >= 0 && nx < w && ny < h)
                {
                    lowest = std::min(lowest, g[(static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx)]);
                }
            }
            return Saddle{ .H = std::max(g[here], g[there]),
                           .CellHere = static_cast<int32_t>(here),
                           .CellThere = static_cast<int32_t>(there),
                           .Drop = static_cast<float>(g[there]) - static_cast<float>(lowest),
                           .Tie = HashCell(static_cast<uint32_t>(there)),
                           .Kept = in.PrevOutlet[here] != 0u };
        };

        for (int32_t y = 0; y < h; ++y)
        {
            for (int32_t x = 0; x < w; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w)) + static_cast<size_t>(x);

                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = x + k_Dx[k];
                    const int32_t ny = y + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                    {
                        continue;
                    }

                    const size_t ni = (static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx);
                    const int32_t a = label[i];
                    const int32_t b = label[ni];

                    if (a == b || a == k_OceanPool)
                    {
                        continue;
                    }

                    const Saddle s = makeSaddle(i, ni);
                    const Border border{ .Best = s, .LowestH = s.H };
                    auto [it, inserted] = pools[static_cast<size_t>(a)].Nbrs.try_emplace(b, border);

                    if (!inserted)
                    {
                        it->second.Add(border);
                    }
                }
            }
        }

        for (int32_t p = 1; p < poolCount; ++p)
        {
            pools[static_cast<size_t>(p)].Live = true;
        }

        const auto lowestSaddle = [&](int32_t p) -> std::pair<int32_t, Saddle>
        {
            std::pair<int32_t, Saddle> best{ -1, Saddle{ std::numeric_limits<double>::infinity(), -1, -1, 0.0f, 0u, false } };
            for (const auto& [other, s] : pools[static_cast<size_t>(p)].Nbrs)
            {
                if (best.first < 0 || SaddleBetter(s.Best, best.second))
                {
                    best = { other, s.Best };
                }
            }
            return best;
        };

        const auto lossBelow = [&](int32_t p, double level) -> double
        {
            const double evap = EvapAt(params, level);
            int64_t units = 0;
            int64_t cells = 0;
            for (const int32_t c : pools[static_cast<size_t>(p)].Cells)
            {
                if (g[static_cast<size_t>(c)] < level && in.IceH[static_cast<size_t>(c)] <= k_IceNoLakeM)
                {
                    units += std::llround(seep[static_cast<size_t>(c)] / k_SeepUnitMYr);
                    ++cells;
                }
            }
            return (cells > 0) ? (((evap * static_cast<double>(cells)) + (static_cast<double>(units) * k_SeepUnitMYr)) * params.CellAreaM2) : 0.0;
        };

        const auto mergeInto = [&](int32_t keep, int32_t gone)
        {
            Pool& a = pools[static_cast<size_t>(keep)];
            Pool& b = pools[static_cast<size_t>(gone)];
            for (const int32_t c : b.Cells)
            {
                label[static_cast<size_t>(c)] = keep;
            }

            a.Cells.insert(a.Cells.end(), b.Cells.begin(), b.Cells.end());
            a.SourceQ += b.SourceQ;
            a.Nbrs.erase(gone);

            for (const auto& [other, s] : b.Nbrs)
            {
                if (other == keep)
                {
                    continue;
                }

                auto [it, inserted] = a.Nbrs.try_emplace(other, s);
                if (!inserted)
                {
                    it->second.Add(s);
                }

                if (other != k_OceanPool)
                {
                    Pool& o = pools[static_cast<size_t>(other)];
                    const auto old = o.Nbrs.find(gone);
                    if (old != o.Nbrs.end())
                    {
                        const Border back = old->second;
                        o.Nbrs.erase(old);
                        auto [it2, inserted2] = o.Nbrs.try_emplace(keep, back);
                        if (!inserted2)
                        {
                            it2->second.Add(back);
                        }
                    }
                }
            }

            b.Cells.clear();
            b.Nbrs.clear();
            b.Live = false;
        };

        // 4. Fill and spill. A full pool passes its inflow minus its losses to the pool past its lowest saddle; a closed
        // one passes nothing. The surplus moves along a work list, so the order of the pools does not matter. Full pools
        // that spill in a ring are one lake: the ring merges as soon as it closes, and only the merged pool is solved
        // again. There is no limit on the number of merges. A limit left pits beside a big lake unmerged: closed sinks
        // that the lake still drained into, which kept a whole river's sediment in one cell.
        std::vector<double> recv(static_cast<size_t>(poolCount), 0.0);
        std::vector<uint8_t> full(static_cast<size_t>(poolCount), 0u);
        std::vector<int32_t> target(static_cast<size_t>(poolCount), -1);
        std::vector<double> need(static_cast<size_t>(poolCount), 0.0);
        // what each pool has passed to its target so far
        std::vector<double> passed(static_cast<size_t>(poolCount), 0.0);
        // the pool that each merged pool went into
        std::vector<int32_t> mergedInto(static_cast<size_t>(poolCount), -1);
        std::vector<int32_t> work;
        std::vector<int32_t> ring;

        const auto livePool = [&](int32_t p) -> int32_t
        {
            while (p > k_OceanPool && mergedInto[static_cast<size_t>(p)] >= 0)
            {
                p = mergedInto[static_cast<size_t>(p)];
            }
            return p;
        };

        const auto solvePool = [&](int32_t p)
        {
            const auto low = lowestSaddle(p);
            target[static_cast<size_t>(p)] = low.first;
            need[static_cast<size_t>(p)] = lossBelow(p, low.second.H);
            work.push_back(p);
        };

        // Fills ring with p and the full pools that its overflow passes, when that path comes back to p.
        const auto findRing = [&](int32_t p) -> bool
        {
            ring.clear();
            ring.push_back(p);
            int32_t c = livePool(target[static_cast<size_t>(p)]);
            while (c != p)
            {
                if (c <= k_OceanPool || full[static_cast<size_t>(c)] == 0u || ring.size() >= static_cast<size_t>(poolCount))
                {
                    return false;
                }
                ring.push_back(c);
                c = livePool(target[static_cast<size_t>(c)]);
            }
            return true;
        };

        // Two full pools at one level, the first spilling into the second, are one lake too: a route between them would
        // have to go up. They are known only when the water has settled, so merge them then and solve again. Each round
        // merges at least one pair, so this ends.
        bool settled = false;

        while (!settled)
        {
            work.clear();
            std::fill(recv.begin(), recv.end(), 0.0);
            std::fill(passed.begin(), passed.end(), 0.0);
            std::fill(full.begin(), full.end(), uint8_t{ 0u });

            for (int32_t p = 1; p < poolCount; ++p)
            {
                if (pools[static_cast<size_t>(p)].Live)
                {
                    solvePool(p);
                }
            }

            for (size_t head = 0u; head < work.size(); ++head)
            {
                const int32_t p = livePool(work[head]);
                const size_t pu = static_cast<size_t>(p);
                const double surplus = pools[pu].SourceQ + recv[pu] - need[pu];
                const double more = surplus - passed[pu];

                if (surplus <= 0.0 || more <= 0.0)
                {
                    continue;
                }

                full[pu] = 1u;
                const int32_t t = livePool(target[pu]);

                if (t <= k_OceanPool)
                {
                    passed[pu] = surplus;
                    continue;
                }

                if (!findRing(p))
                {
                    passed[pu] = surplus;
                    recv[static_cast<size_t>(t)] += more;
                    work.push_back(t);
                    continue;
                }

                // Everything the ring's pools passed on went to the next pool of the ring, so what is left of their inflow
                // came from outside. The largest pool stays, so few cells change their label.
                const auto byCellCount = [&](int32_t l, int32_t r)
                {
                    return pools[static_cast<size_t>(l)].Cells.size() < pools[static_cast<size_t>(r)].Cells.size();
                };
                const int32_t keep = *std::max_element(ring.begin(), ring.end(), byCellCount);
                double outside = 0.0;

                for (const int32_t c : ring)
                {
                    outside += recv[static_cast<size_t>(c)] - passed[static_cast<size_t>(c)];
                }

                for (const int32_t c : ring)
                {
                    if (c != keep)
                    {
                        mergeInto(keep, c);
                        mergedInto[static_cast<size_t>(c)] = keep;
                    }
                }

                recv[static_cast<size_t>(keep)] = std::max(outside, 0.0);
                passed[static_cast<size_t>(keep)] = 0.0;
                full[static_cast<size_t>(keep)] = 0u;
                solvePool(keep);
            }

            settled = true;

            for (int32_t p = 1; p < poolCount; ++p)
            {
                if (!pools[static_cast<size_t>(p)].Live || full[static_cast<size_t>(p)] == 0u)
                {
                    continue;
                }

                const int32_t t = livePool(target[static_cast<size_t>(p)]);

                if (t <= k_OceanPool || t == p || full[static_cast<size_t>(t)] == 0u)
                {
                    continue;
                }

                const double levelP = lowestSaddle(p).second.H;
                const double levelT = lowestSaddle(t).second.H;

                if (levelT >= levelP - SaddleTolM(levelP))
                {
                    mergeInto(t, p);
                    mergedInto[static_cast<size_t>(p)] = t;
                    settled = false;
                }
            }
        }

        // A pool that saddles below sea level join to the ocean stands full: the sea supplies its losses. As a closed
        // basin it never flooded (ErosionOceanUpdateCS skips those), and a coast cell subsided alone to -300 m. A rim
        // above the sea stays closed (a Dead Sea).
        std::vector<uint8_t> seaPool(static_cast<size_t>(poolCount), 0u);
        std::vector<int32_t> seaQueue;

        for (int32_t p = 1; p < poolCount; ++p)
        {
            const Pool& pool = pools[static_cast<size_t>(p)];
            const auto toOcean = pool.Nbrs.find(k_OceanPool);

            if (pool.Live && (toOcean != pool.Nbrs.end()) && (toOcean->second.LowestH < params.SeaLevelM))
            {
                seaPool[static_cast<size_t>(p)] = 1u;
                seaQueue.push_back(p);
            }
        }

        for (size_t head = 0u; head < seaQueue.size(); ++head)
        {
            for (const auto& [other, s] : pools[static_cast<size_t>(seaQueue[head])].Nbrs)
            {
                if ((other != k_OceanPool) && (seaPool[static_cast<size_t>(other)] == 0u) && (s.LowestH < params.SeaLevelM))
                {
                    seaPool[static_cast<size_t>(other)] = 1u;
                    seaQueue.push_back(other);
                }
            }
        }

        // 5. Lake levels and cell states.
        std::vector<LakeBody> lakes;
        // lake index per cell, -1 outside. The flood of step 6 enters these cells only when their lake fills.
        std::vector<int32_t> lakeOf(n, -1);

        const auto byGround = [&](int32_t a, int32_t b)
        {
            return std::pair{ g[static_cast<size_t>(a)], a } < std::pair{ g[static_cast<size_t>(b)], b };
        };

        for (int32_t p = 1; p < poolCount; ++p)
        {
            Pool& pool = pools[static_cast<size_t>(p)];

            if (!pool.Live)
            {
                continue;
            }

            ++stats.Depressions;
            const Saddle outSaddle = lowestSaddle(p).second;
            const double q = pool.SourceQ + recv[static_cast<size_t>(p)];
            std::sort(pool.Cells.begin(), pool.Cells.end(), byGround);
            const bool open = (full[static_cast<size_t>(p)] != 0u) || (seaPool[static_cast<size_t>(p)] != 0u);

            if (outSaddle.CellHere < 0)
            {
                continue;
            }

            // The cells below the rim. An open lake covers them all. A closed one covers the lowest cells whose losses
            // match its inflow, and the rest is dry floor (state 3).
            const double level = outSaddle.H;
            size_t rimCount = 0u;

            while (rimCount < pool.Cells.size() && g[static_cast<size_t>(pool.Cells[rimCount])] < level)
            {
                ++rimCount;
            }

            size_t lakeCount = rimCount;

            if (!open)
            {
                const double evap = EvapAt(params, level);
                double loss = 0.0;
                lakeCount = 0u;

                while (lakeCount < rimCount)
                {
                    const size_t ci = static_cast<size_t>(pool.Cells[lakeCount]);
                    loss += (in.IceH[ci] <= k_IceNoLakeM) ? ((evap + seep[ci]) * params.CellAreaM2) : 0.0;

                    if (loss >= q)
                    {
                        break;
                    }

                    ++lakeCount;
                }
            }

            size_t iceFree = 0u;
            int64_t wetCells = 0;

            for (size_t k = 0u; k < rimCount; ++k)
            {
                const size_t ci = static_cast<size_t>(pool.Cells[k]);

                if (in.IceH[ci] <= k_IceNoLakeM)
                {
                    const bool wet = k < lakeCount;
                    out_state[ci] = open ? 1.0f : (wet ? 2.0f : 3.0f);
                    wetCells += wet ? 1 : 0;
                    ++iceFree;
                }
            }

            if (iceFree == 0u)
            {
                continue;
            }

            if (open)
            {
                ++stats.OpenLakes;
                stats.OpenCells += wetCells;
            }
            else if (wetCells > 0)
            {
                const double surface = (lakeCount < rimCount) ? g[static_cast<size_t>(pool.Cells[lakeCount])] : level;
                ++stats.ClosedLakes;
                stats.ClosedCells += wetCells;
                stats.MaxClosedDepthM = std::max(stats.MaxClosedDepthM, surface - g[static_cast<size_t>(pool.Cells[0])]);
            }
            else
            {
                ++stats.DryBasins;
            }

            // Pools that merged over a saddle as high as the outlet (within the tolerance) meet in a cell that is not
            // below the level. The route to the outlet has to cross it: without it the far side of the lake had no route
            // and drained into any dry pit beside it. The outlet cell itself is such a cell too.
            const double levelTop = level + SaddleTolM(level);
            const int32_t lake = static_cast<int32_t>(lakes.size());

            for (const int32_t c : pool.Cells)
            {
                const size_t ci = static_cast<size_t>(c);

                if ((out_state[ci] >= 1.0f) || (g[ci] <= levelTop))
                {
                    lakeOf[ci] = lake;
                }
            }

            // Lake cells with no way to the outlet inside the lake are land.
            std::vector<int32_t> joined{ outSaddle.CellHere };
            lakeOf[static_cast<size_t>(outSaddle.CellHere)] = -2;

            for (size_t head = 0u; head < joined.size(); ++head)
            {
                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t next = joined[head] + (k_Dy[k] * w) + k_Dx[k];

                    if (lakeOf[static_cast<size_t>(next)] == lake)
                    {
                        lakeOf[static_cast<size_t>(next)] = -2;
                        joined.push_back(next);
                    }
                }
            }

            for (const int32_t c : pool.Cells)
            {
                int32_t& cellLake = lakeOf[static_cast<size_t>(c)];
                cellLake = (cellLake == -2) ? lake : -1;
            }

            out.Outlet[static_cast<size_t>(outSaddle.CellHere)] = 1u;
            lakes.push_back(LakeBody
            {
                .PoolIndex = p,
                .OutletCell = outSaddle.CellHere,
                .SpillsInto = outSaddle.CellThere,
                .LevelM = std::nextafter(static_cast<float>(levelTop), std::numeric_limits<float>::infinity()),
                .LossM3Yr = open ? 0.0f : static_cast<float>(need[static_cast<size_t>(p)]),
                .Filled = false,
            });
        }

        // 6. The routing surface: an eps flood from the ocean and the border, the surface the GPU fill keeps. It goes up
        // from the lowest cell, and a lake fills when the flood reaches the cell it spills into, at its own level or just
        // above that cell. So every cell has a lower neighbour, and no river can end on land. Before, each lake got its
        // level alone, and a river stopped where the next lake stood one float step above the spillway.
        // The flood runs in float with the GPU fill's arithmetic, so the GPU passes start at or above their own fill.
        using FloodNode = std::pair<float, int32_t>;
        std::priority_queue<FloodNode, std::vector<FloodNode>, std::greater<>> flood;
        std::priority_queue<Detour, std::vector<Detour>, std::greater<>> detours;
        std::vector<uint8_t> done(n, 0u);
        std::vector<int32_t> dist(n, -1);
        // the lakes that spill into each cell, as a list
        std::vector<int32_t> firstLakeInto(n, -1);
        std::vector<int32_t> nextLakeInto(lakes.size(), -1);
        const float eps = params.FillEpsM;
        const float epsDiag = eps * 1.41421356237310f;

        const auto setWater = [&](int32_t cell, float water_m)
        {
            out_water[static_cast<size_t>(cell)] = water_m;
            done[static_cast<size_t>(cell)] = 1u;
            flood.emplace(water_m, cell);
        };

        const auto forEachNeighbour = [&](int32_t cell, const auto& visit)
        {
            const int32_t cx = cell % w;
            const int32_t cy = cell / w;

            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = cx + k_Dx[k];
                const int32_t ny = cy + k_Dy[k];

                if (nx >= 0 && ny >= 0 && nx < w && ny < h)
                {
                    visit((ny * w) + nx, k);
                }
            }
        };

        // Lake cells step up from the outlet by the cost of the way to it: 2 per straight step and 3 per diagonal one
        // (close to round), times the route cost of the cell. With an equal cost everywhere rivers built straight deltas at 45
        // degrees. A step costs at least 2, so half the cost still rises by one float step or more on every route.
        const auto fillLake = [&](int32_t lake, int32_t outlet_cell, int32_t spills_into)
        {
            using RouteNode = std::pair<int32_t, int32_t>;
            LakeBody& body = lakes[static_cast<size_t>(lake)];
            const float below = out_water[static_cast<size_t>(spills_into)];
            const float base = std::max(body.LevelM, below + SurfaceStep(below));
            const float step = SurfaceStep(base);
            body.Filled = true;
            body.OutletCell = outlet_cell;
            body.SpillsInto = spills_into;
            out.Loss[static_cast<size_t>(outlet_cell)] = body.LossM3Yr;

            std::priority_queue<RouteNode, std::vector<RouteNode>, std::greater<>> route;
            dist[static_cast<size_t>(outlet_cell)] = 0;
            route.emplace(0, outlet_cell);

            while (!route.empty())
            {
                const auto [cost, cell] = route.top();
                route.pop();

                if (cost > dist[static_cast<size_t>(cell)])
                {
                    continue;
                }

                setWater(cell, base + (static_cast<float>(cost / 2) * step));
                out.Receiver[static_cast<size_t>(cell)] = k_LakeInterior;

                const auto extend = [&](int32_t next, int32_t k)
                {
                    const size_t ni = static_cast<size_t>(next);
                    const int32_t nextCost = cost + ((((k & 1) != 0) ? 3 : 2) * LakeRouteCost(next % w, next / w));

                    if ((lakeOf[ni] == lake) && (dist[ni] < 0 || nextCost < dist[ni]))
                    {
                        dist[ni] = nextCost;
                        route.emplace(nextCost, next);
                    }
                };
                forEachNeighbour(cell, extend);
            }

            out.Receiver[static_cast<size_t>(outlet_cell)] = spills_into;
        };

        for (size_t l = 0u; l < lakes.size(); ++l)
        {
            const size_t into = static_cast<size_t>(lakes[l].SpillsInto);
            nextLakeInto[l] = firstLakeInto[into];
            firstLakeInto[into] = static_cast<int32_t>(l);
        }

        for (size_t i = 0u; i < n; ++i)
        {
            out_water[i] = in.GroundH[i];

            if (in.IsSeed[i] != 0u)
            {
                setWater(static_cast<int32_t>(i), in.GroundH[i]);
            }
        }

        while (!flood.empty() || !detours.empty())
        {
            // Closed basins can spill into each other. Then the flood never reaches their outlets, and the one with the
            // lowest other rim opens there.
            if (flood.empty())
            {
                const Detour detour = detours.top();
                detours.pop();

                if (!lakes[static_cast<size_t>(detour.Lake)].Filled)
                {
                    fillLake(detour.Lake, detour.OutletCell, detour.SpillsInto);
                }

                continue;
            }

            const auto [curH, cur] = flood.top();
            flood.pop();

            for (int32_t l = firstLakeInto[static_cast<size_t>(cur)]; l >= 0; l = nextLakeInto[static_cast<size_t>(l)])
            {
                if (!lakes[static_cast<size_t>(l)].Filled)
                {
                    fillLake(l, lakes[static_cast<size_t>(l)].OutletCell, cur);
                }
            }

            const auto spread = [&](int32_t next, int32_t k)
            {
                const size_t ni = static_cast<size_t>(next);

                if (done[ni] != 0u)
                {
                    return;
                }

                const int32_t lake = lakeOf[ni];

                if (lake >= 0)
                {
                    detours.push(Detour{ std::max(lakes[static_cast<size_t>(lake)].LevelM, curH), curH, cur, next, lake });
                    return;
                }

                setWater(next, std::max(in.GroundH[ni], curH + (((k & 1) != 0) ? epsDiag : eps)));
            };
            forEachNeighbour(cur, spread);
        }

        // 7. Spillways: past each outlet, a few cells of single flow, down the steepest ground among the neighbours that are
        // lower on the routing surface. It stops at a seed (ocean, border), a lake, or a cell that already has a receiver.
        for (const LakeBody& body : lakes)
        {
            int32_t c = body.SpillsInto;

            for (int32_t step = 0; body.Filled && (step < k_SpillwayCells); ++step)
            {
                const size_t cu = static_cast<size_t>(c);

                if (in.IsSeed[cu] != 0u || lakeOf[cu] >= 0 || out.Receiver[cu] >= 0)
                {
                    break;
                }

                int32_t best = -1;
                double bestSlope = -std::numeric_limits<double>::infinity();
                const auto takeSteepest = [&](int32_t next, int32_t k)
                {
                    const size_t ni = static_cast<size_t>(next);
                    const double slope = (g[cu] - g[ni]) / k_Dist[k];

                    if ((out_water[ni] < out_water[cu]) && (slope > bestSlope))
                    {
                        bestSlope = slope;
                        best = next;
                    }
                };
                forEachNeighbour(c, takeSteepest);

                if (best < 0)
                {
                    break;
                }

                out.Receiver[cu] = best;
                c = best;
            }
        }

        return stats;
    }

    void PriorityFlood(int32_t width,
                       int32_t height,
                       std::span<const float> ground,
                       std::span<const float> seed_h,
                       std::span<const uint8_t> is_seed,
                       float eps,
                       std::span<float> out_filled)
    {
        using Node = std::pair<float, int32_t>;
        const float epsDiag = eps * 1.41421356237310f;
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        std::vector<uint8_t> done(count, 0u);
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

        for (size_t i = 0u; i < count; ++i)
        {
            done[i] = is_seed[i];
            out_filled[i] = (is_seed[i] != 0u) ? seed_h[i] : ground[i];

            if (is_seed[i] != 0u)
            {
                open.emplace(seed_h[i], static_cast<int32_t>(i));
            }
        }

        while (!open.empty())
        {
            const auto [curH, cur] = open.top();
            open.pop();

            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = (cur % width) + k_Dx[k];
                const int32_t ny = (cur / width) + k_Dy[k];

                if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                {
                    continue;
                }

                const size_t n = (static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx);

                if (done[n] == 0u)
                {
                    done[n] = 1u;
                    out_filled[n] = std::max(ground[n], curH + (((k & 1) != 0) ? epsDiag : eps));
                    open.emplace(out_filled[n], static_cast<int32_t>(n));
                }
            }
        }
    }

    double FillLevel(std::span<const float> ground, double volume)
    {
        std::vector<float> sorted(ground.begin(), ground.end());
        std::ranges::sort(sorted);
        double level = static_cast<double>(sorted.front());
        double left = volume;

        for (size_t count = 1u; count < sorted.size(); ++count)
        {
            const double next = static_cast<double>(sorted[count]);
            const double need = (next - level) * static_cast<double>(count);

            if (need >= left)
            {
                return level + (left / static_cast<double>(count));
            }

            left -= need;
            level = next;
        }

        return level + (left / static_cast<double>(sorted.size()));
    }
}

namespace
{
    float SurfaceStep(float level_m)
    {
        const float low = std::abs(level_m);
        const float high = std::abs(level_m + 1.0f);
        const float largest = std::max(low, high);
        return std::nextafter(largest, std::numeric_limits<float>::infinity()) - largest;
    }

    int32_t LakeRouteCost(int32_t x, int32_t y)
    {
        const auto cornerValue = [](int32_t cx, int32_t cy) -> double
        {
            const uint32_t key = (static_cast<uint32_t>(cy) * 73856093u) ^ (static_cast<uint32_t>(cx) * 19349663u);
            return static_cast<double>(HashCell(key)) / static_cast<double>(std::numeric_limits<uint32_t>::max());
        };

        const int32_t cx = x / k_LakeRouteCells;
        const int32_t cy = y / k_LakeRouteCells;
        const double tx = static_cast<double>(x % k_LakeRouteCells) / static_cast<double>(k_LakeRouteCells);
        const double ty = static_cast<double>(y % k_LakeRouteCells) / static_cast<double>(k_LakeRouteCells);
        const double top = std::lerp(cornerValue(cx, cy), cornerValue(cx + 1, cy), tx);
        const double bottom = std::lerp(cornerValue(cx, cy + 1), cornerValue(cx + 1, cy + 1), tx);
        const double pattern = std::lerp(top, bottom, ty) * static_cast<double>(k_LakeRouteCosts);
        return 1 + std::min(static_cast<int32_t>(pattern), k_LakeRouteCosts - 1);
    }
}
