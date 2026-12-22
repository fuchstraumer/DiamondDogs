#include "ErosionLakes.hpp"
#include "ErosionFlood.hpp"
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

// Fill-spill-merge after Barnes, Callaghan and Wickert (2021), with the depression hierarchy of Barnes et al. (2020)
// built as pools that merge only when both are full at their shared saddle. All host math is in double: float spacing
// near 8 km is 1e-3 m, the size of the fill epsilon (erosion README, "Lakes S2").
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

    // Outlet tie-break (erosion README, "Lake outlets"): saddles within this of each other count as equal height.
    constexpr double k_SaddleTolM = 1.0e-3;
    // The spillway past an outlet routes D8 for this many cells, so the eps flat past the rim does not split it again.
    constexpr int32_t k_SpillwayCells = 8;

    struct Saddle
    {
        double H;
        int32_t CellHere;
        int32_t CellThere;
        // ground drop from CellThere to its lowest neighbour: the steepest exit wins a near tie
        double Drop;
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

    // True when a is the better outlet: lower by more than the tolerance, else the last outlet, else the steeper
    // exit, else the cell hash. Never the pool index.
    bool SaddleBetter(const Saddle& a, const Saddle& b)
    {
        if (std::abs(a.H - b.H) > SaddleTolM(std::min(a.H, b.H)))
        {
            return a.H < b.H;
        }

        if (a.Kept != b.Kept)
        {
            return a.Kept;
        }

        if (a.Drop != b.Drop)
        {
            return a.Drop > b.Drop;
        }

        return a.Tie > b.Tie;
    }

    struct Pool
    {
        std::vector<int32_t> Cells;
        double SourceQ;
        std::unordered_map<int32_t, Saddle> Nbrs;
        bool Live;
    };

    double SeepRate(const LakeInputs& in, const LakeParams& params, size_t i)
    {
        double rate = k_NoStrataSeepMYr;

        if (in.Strata != nullptr)
        {
            // Layers past the layer count are unused; the basement record sits at the layer count.
            const uint32_t layer = std::min(in.RockLayer[i], in.Strata->Counts[1]);
            const uint32_t family = std::min(in.Strata->Layers[layer].Info[0], static_cast<uint32_t>(k_FamilySeepMYr.size() - 1u));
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

namespace planet::erosion
{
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

                double best = 0.0;
                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = x + k_Dx[k];
                    const int32_t ny = y + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                    {
                        continue;
                    }

                    const size_t ni = (static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx);
                    const double slope = (g[i] - g[ni]) / k_Dist[k];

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

        for (size_t start = 0u; start < n; ++start)
        {
            chain.clear();
            int32_t c = static_cast<int32_t>(start);

            while (label[static_cast<size_t>(c)] < 0 && rcv[static_cast<size_t>(c)] >= 0)
            {
                chain.push_back(c);
                c = rcv[static_cast<size_t>(c)];
            }

            if (label[static_cast<size_t>(c)] < 0)
            {
                label[static_cast<size_t>(c)] = poolCount++;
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
            p.SourceQ += static_cast<double>(in.WaterSource[i]);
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
                           .Drop = g[there] - lowest,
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
                    auto [it, inserted] = pools[static_cast<size_t>(a)].Nbrs.try_emplace(b, s);

                    if (!inserted && SaddleBetter(s, it->second))
                    {
                        it->second = s;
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
            std::pair<int32_t, Saddle> best{ -1, Saddle{ std::numeric_limits<double>::infinity(), -1, -1, 0.0, 0u, false } };
            for (const auto& [other, s] : pools[static_cast<size_t>(p)].Nbrs)
            {
                if (best.first < 0 || SaddleBetter(s, best.second))
                {
                    best = { other, s };
                }
            }
            return best;
        };

        const auto lossBelow = [&](int32_t p, double level) -> double
        {
            const double evap = EvapAt(params, level);
            double loss = 0.0;
            for (const int32_t c : pools[static_cast<size_t>(p)].Cells)
            {
                if (g[static_cast<size_t>(c)] < level && in.IceH[static_cast<size_t>(c)] <= k_IceNoLakeM)
                {
                    loss += (evap + seep[static_cast<size_t>(c)]) * params.CellAreaM2;
                }
            }
            return loss;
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
                if (!inserted && SaddleBetter(s, it->second))
                {
                    it->second = s;
                }

                if (other != k_OceanPool)
                {
                    Pool& o = pools[static_cast<size_t>(other)];
                    const auto old = o.Nbrs.find(gone);
                    if (old != o.Nbrs.end())
                    {
                        const Saddle back = old->second;
                        o.Nbrs.erase(old);
                        auto [it2, inserted2] = o.Nbrs.try_emplace(keep, back);
                        if (!inserted2 && SaddleBetter(back, it2->second))
                        {
                            it2->second = back;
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

        // 5. Levels and the water surface. Lake cells step up two or three float ulp per cell from the outlet,
        // in a closed basin too, whose routing surface stands at its rim: the smallest slope the GPU float surface holds, so they drain with no visible tilt.
        std::vector<double> water(g);
        std::vector<uint8_t> waterSeed(in.IsSeed.begin(), in.IsSeed.end());
        std::vector<int32_t> dist(n, -1);
        std::vector<int32_t> queue;
        std::priority_queue<std::pair<int32_t, int32_t>, std::vector<std::pair<int32_t, int32_t>>, std::greater<>> frontier;
        // (CellThere, pool) of each open lake: the spillway starts there after the routing fill
        std::vector<std::pair<int32_t, int32_t>> spillways;
        // (seed, CellHere) of each spillway, to undo the outlet edges when the spillway cannot leave the rim
        std::vector<std::pair<int32_t, int32_t>> outletFrom;

        const auto byGround = [&](int32_t a, int32_t b)
        {
            return g[static_cast<size_t>(a)] < g[static_cast<size_t>(b)];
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
            const bool open = full[static_cast<size_t>(p)] != 0u;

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
            // below the level, so it is not a lake cell. The route to the outlet has to cross it: without it the far
            // side of the lake had no route and drained into any dry pit beside it.
            const double levelTop = level + SaddleTolM(level);
            const auto isWet = [&](size_t i) -> bool
            {
                return label[i] == p && (out_state[i] >= 1.0f || g[i] <= levelTop);
            };

            // The start of the gradient: one cell at the outlet, for a closed basin too. Its sediment fills it to the
            // rim and the rest goes over; Loss takes its water off at the seed. One seed, so the whole outflow leaves
            // through one cell: CellHere when it is a lake cell, else its lowest lake neighbour, which then routes to
            // CellHere.
            queue.clear();
            const int32_t oc = outSaddle.CellHere;
            const int32_t ox = oc % w;
            const int32_t oy = oc / w;
            int32_t seed = -1;
            for (int32_t k = -1; k < 8; ++k)
            {
                const int32_t nx = (k < 0) ? ox : (ox + k_Dx[k]);
                const int32_t ny = (k < 0) ? oy : (oy + k_Dy[k]);
                if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                {
                    continue;
                }
                const int32_t ni = (ny * w) + nx;
                const size_t nu = static_cast<size_t>(ni);
                if (isWet(nu) && dist[nu] < 0 &&
                    (seed < 0 || ni == oc || (seed != oc && g[nu] < g[static_cast<size_t>(seed)])))
                {
                    seed = ni;
                }
            }

            if (seed >= 0)
            {
                out.Loss[static_cast<size_t>(seed)] = open ? 0.0f : static_cast<float>(need[static_cast<size_t>(p)]);
                dist[static_cast<size_t>(seed)] = 0;
                queue.push_back(seed);
                out.Outlet[static_cast<size_t>(oc)] = 1u;
                if (seed != oc)
                {
                    // The outlet cell routes out of the lake, so the walk below must not enter it.
                    dist[static_cast<size_t>(oc)] = 0;
                    out.Receiver[static_cast<size_t>(seed)] = oc;
                }
                out.Receiver[static_cast<size_t>(oc)] = outSaddle.CellThere;
                spillways.emplace_back(outSaddle.CellThere, p);
                outletFrom.emplace_back(seed, oc);
            }

            // The water stands k_SpillwayCells + 3 ulp over its spill level, so the outlet and the spillway can step
            // down one ulp per cell (step 6) and the outlet edge goes down on the GPU surface too (a few mm).
            float levelF = static_cast<float>(levelTop);
            for (int32_t k = 0; k < k_SpillwayCells + 3; ++k)
            {
                levelF = std::nextafter(levelF, std::numeric_limits<float>::infinity());
            }
            const float ulp = std::nextafter(levelF, std::numeric_limits<float>::infinity()) - levelF;

            // Distance to the outlet, 2 ulp per straight step and 3 per diagonal one (close to round), so deltas grow
            // round too. With one ulp for every step their fronts stood at 45 degrees.
            frontier = {};
            for (const int32_t c : queue)
            {
                frontier.emplace(0, c);
            }

            while (!frontier.empty())
            {
                const auto [d, c] = frontier.top();
                frontier.pop();
                const size_t ci = static_cast<size_t>(c);

                if (d > dist[ci])
                {
                    continue;
                }

                water[ci] = static_cast<double>(levelF + (static_cast<float>(d) * ulp));
                waterSeed[ci] = 1u;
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
                    const int32_t nd = d + (((k & 1) != 0) ? 3 : 2);
                    if ((dist[ni] < 0 || nd < dist[ni]) && isWet(ni))
                    {
                        out.Receiver[ni] = k_LakeInterior;
                        dist[ni] = nd;
                        frontier.emplace(nd, static_cast<int32_t>(ni));
                    }
                }
            }
        }

        // 6. Spillways: past each outlet, steepest descent on the ground for a few cells, with the water surface one ulp
        // lower per cell from the lake (the fill keeps it: it only lowers, by eps steps larger than an ulp). The chain stops
        // at a seed (ocean, border), a lake, its own pool, or a cell that already has a receiver. A step never goes
        // back into its own pool or chain: the fill raises the first cell past the rim above the lake, so the lake is
        // often its only lower neighbour, and an edge back into it is a routing cycle. Where no cell is lower, the
        // chain takes the lowest other neighbour (the eps flat past the rim). A spillway that cannot leave its first
        // cell undoes the outlet edges, and the GPU routes that outlet MFD as before.
        std::vector<int32_t> spillChain;
        for (size_t s = 0u; s < spillways.size(); ++s)
        {
            const auto [start, pool] = spillways[s];
            spillChain.clear();
            int32_t c = start;
            float v = static_cast<float>(water[static_cast<size_t>(outletFrom[s].first)]);
            if (outletFrom[s].first != outletFrom[s].second)
            {
                v = std::nextafter(v, -std::numeric_limits<float>::infinity());
                water[static_cast<size_t>(outletFrom[s].second)] = static_cast<double>(std::max(v, in.GroundH[static_cast<size_t>(outletFrom[s].second)]));
                waterSeed[static_cast<size_t>(outletFrom[s].second)] = 1u;
            }
            for (int32_t step = 0; step < k_SpillwayCells; ++step)
            {
                const size_t cu = static_cast<size_t>(c);
                if (in.IsSeed[cu] != 0u || out_state[cu] >= 1.0f || label[cu] == pool || out.Receiver[cu] >= 0)
                {
                    break;
                }
                v = std::nextafter(v, -std::numeric_limits<float>::infinity());
                if (in.GroundH[cu] > v)
                {
                    break;
                }
                spillChain.push_back(c);
                water[cu] = static_cast<double>(v);
                waterSeed[cu] = 1u;

                const int32_t cx = c % w;
                const int32_t cy = c / w;
                int32_t best = -1;
                float bestSlope = -std::numeric_limits<float>::infinity();
                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = cx + k_Dx[k];
                    const int32_t ny = cy + k_Dy[k];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                    {
                        continue;
                    }
                    const int32_t ni = (ny * w) + nx;
                    const size_t nu = static_cast<size_t>(ni);
                    const bool inChain = std::find(spillChain.begin(), spillChain.end(), ni) != spillChain.end();
                    if (label[nu] == pool || inChain || (ni == outletFrom[s].second))
                    {
                        continue;
                    }
                    const float invDist = ((k & 1) != 0) ? 0.70710678f : 1.0f;
                    const float slope = static_cast<float>(g[cu] - g[nu]) * invDist;
                    if (slope > bestSlope)
                    {
                        bestSlope = slope;
                        best = ni;
                    }
                }

                if (best < 0)
                {
                    if (step == 0)
                    {
                        out.Receiver[static_cast<size_t>(outletFrom[s].first)] = -1;
                        out.Receiver[static_cast<size_t>(outletFrom[s].second)] = -1;
                    }
                    break;
                }

                out.Receiver[cu] = best;
                c = best;
            }
        }

        // 7. Routing surface for the dry land: an eps flood from the ocean, the border, the lakes and the closed basins,
        // the surface the GPU fill keeps. Only lake cells (state >= 1) hold standing water.
        // The flood runs in float with the GPU fill's arithmetic, so the GPU passes start at or above their own fill.
        // A seed never sits below its float ground: a level rounded to float can fall half an ulp under the spill cell.
        std::vector<float> seedF(n, 0.0f);

        for (size_t i = 0u; i < n; ++i)
        {
            seedF[i] = std::max(static_cast<float>(water[i]), in.GroundH[i]);
        }

        PriorityFlood<float>(w, h, in.GroundH, seedF, waterSeed, params.FillEpsM, out_water);

        return stats;
    }
}
