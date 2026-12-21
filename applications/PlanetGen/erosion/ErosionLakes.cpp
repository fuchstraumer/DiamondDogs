#include "ErosionLakes.hpp"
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
    constexpr int32_t k_MaxIterations = 256;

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

    struct Saddle
    {
        double H;
        int32_t CellHere;
        int32_t CellThere;
    };

    struct Pool
    {
        std::vector<int32_t> Cells;
        double SourceQ;
        std::unordered_map<int32_t, Saddle> Nbrs;
        bool Live;
    };

    struct FloodResult
    {
        std::vector<double> Filled;
        std::vector<int32_t> Parent;
    };

    void PriorityFlood(int32_t w,
                       int32_t h,
                       std::span<const double> ground,
                       std::span<const uint8_t> is_seed,
                       std::span<const double> seed_h,
                       double eps,
                       FloodResult& out)
    {
        using Node = std::pair<double, int32_t>;
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        out.Filled.assign(ground.begin(), ground.end());
        out.Parent.assign(n, -1);
        std::vector<uint8_t> done(n, 0u);
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

        for (size_t i = 0u; i < n; ++i)
        {
            if (is_seed[i] != 0u)
            {
                done[i] = 1u;
                out.Filled[i] = seed_h[i];
                open.emplace(seed_h[i], static_cast<int32_t>(i));
            }
        }

        while (!open.empty())
        {
            const auto [ch, c] = open.top();
            open.pop();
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

                if (done[ni] != 0u)
                {
                    continue;
                }

                done[ni] = 1u;
                out.Filled[ni] = std::max(ground[ni], ch + (eps * k_Dist[k]));
                out.Parent[ni] = c;
                open.emplace(out.Filled[ni], static_cast<int32_t>(ni));
            }
        }
    }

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
                         std::span<float> out_water,
                         std::span<float> out_state)
    {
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

                    const double s = std::max(g[i], g[ni]);
                    auto [it, inserted] = pools[static_cast<size_t>(a)].Nbrs.try_emplace(b, Saddle{ s, static_cast<int32_t>(i), static_cast<int32_t>(ni) });

                    if (!inserted && s < it->second.H)
                    {
                        it->second = Saddle{ s, static_cast<int32_t>(i), static_cast<int32_t>(ni) };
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
            std::pair<int32_t, Saddle> best{ -1, Saddle{ std::numeric_limits<double>::infinity(), -1, -1 } };
            for (const auto& [other, s] : pools[static_cast<size_t>(p)].Nbrs)
            {
                if (s.H < best.second.H || (s.H == best.second.H && other < best.first))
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
                if (!inserted && s.H < it->second.H)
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
                        if (!inserted2 && back.H < it2->second.H)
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

        // 4. Fill and spill. A pool overflows at its lowest saddle, and the overflow always goes to a pool whose
        // lowest saddle is no higher, so upstream pools come first in descending saddle order. A closed pool passes
        // nothing on; a full one passes its inflow minus its losses. Two full pools that overflow into each other
        // are one lake: merge them and solve again.
        std::vector<double> recv(static_cast<size_t>(poolCount), 0.0);
        std::vector<uint8_t> full(static_cast<size_t>(poolCount), 0u);
        std::vector<int32_t> target(static_cast<size_t>(poolCount), -1);
        std::vector<double> spill(static_cast<size_t>(poolCount), 0.0);
        std::vector<int32_t> order;

        for (int32_t iter = 0; iter < k_MaxIterations; ++iter)
        {
            order.clear();
            for (int32_t p = 1; p < poolCount; ++p)
            {
                if (pools[static_cast<size_t>(p)].Live)
                {
                    order.push_back(p);
                    const auto low = lowestSaddle(p);
                    target[static_cast<size_t>(p)] = low.first;
                    spill[static_cast<size_t>(p)] = low.second.H;
                }
            }

            const auto bySpillDesc = [&](int32_t a, int32_t b)
            {
                return spill[static_cast<size_t>(a)] > spill[static_cast<size_t>(b)];
            };
            std::sort(order.begin(), order.end(), bySpillDesc);
            std::fill(recv.begin(), recv.end(), 0.0);
            std::fill(full.begin(), full.end(), 0u);

            for (const int32_t p : order)
            {
                const double q = pools[static_cast<size_t>(p)].SourceQ + recv[static_cast<size_t>(p)];
                const double need = lossBelow(p, spill[static_cast<size_t>(p)]);

                if (q > need)
                {
                    full[static_cast<size_t>(p)] = 1u;
                    const int32_t t = target[static_cast<size_t>(p)];
                    if (t > k_OceanPool)
                    {
                        recv[static_cast<size_t>(t)] += q - need;
                    }
                }
            }

            bool merged = false;
            for (const int32_t p : order)
            {
                const int32_t t = target[static_cast<size_t>(p)];
                if (pools[static_cast<size_t>(p)].Live && t > k_OceanPool && pools[static_cast<size_t>(t)].Live &&
                    full[static_cast<size_t>(p)] != 0u && full[static_cast<size_t>(t)] != 0u && target[static_cast<size_t>(t)] == p)
                {
                    mergeInto(p, t);
                    merged = true;
                }
            }

            if (!merged)
            {
                break;
            }
        }

        // 5. Levels and the water surface. Lake cells step up one float ulp per cell from the sink (closed) or from
        // the outlet (open): the smallest slope the GPU float surface holds, so they drain with no visible tilt.
        std::vector<double> water(g);
        std::vector<uint8_t> waterSeed(in.IsSeed.begin(), in.IsSeed.end());
        std::vector<int32_t> dist(n, -1);
        std::vector<int32_t> queue;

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
            double level = outSaddle.H;
            size_t lakeCount = 0u;

            if (open)
            {
                while (lakeCount < pool.Cells.size() && g[static_cast<size_t>(pool.Cells[lakeCount])] < level)
                {
                    ++lakeCount;
                }
            }
            else
            {
                const double evap = EvapAt(params, outSaddle.H);
                double loss = 0.0;
                while (lakeCount + 1u < pool.Cells.size())
                {
                    const size_t ci = static_cast<size_t>(pool.Cells[lakeCount]);
                    loss += (in.IceH[ci] <= k_IceNoLakeM) ? ((evap + seep[ci]) * params.CellAreaM2) : 0.0;
                    if (loss >= q)
                    {
                        break;
                    }
                    ++lakeCount;
                }
                level = g[static_cast<size_t>(pool.Cells[lakeCount])];
            }

            if (lakeCount == 0u)
            {
                if (!open)
                {
                    ++stats.DryBasins;
                    waterSeed[static_cast<size_t>(pool.Cells[0])] = 1u;
                    out_state[static_cast<size_t>(pool.Cells[0])] = 3.0f;
                }
                continue;
            }

            const float state = open ? 1.0f : 2.0f;
            size_t iceFree = 0u;
            int32_t sink = -1;
            for (size_t k = 0u; k < lakeCount; ++k)
            {
                const size_t ci = static_cast<size_t>(pool.Cells[k]);
                if (in.IceH[ci] <= k_IceNoLakeM)
                {
                    out_state[ci] = state;
                    sink = (sink < 0) ? pool.Cells[k] : sink;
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
                stats.OpenCells += static_cast<int64_t>(iceFree);
            }
            else
            {
                ++stats.ClosedLakes;
                stats.ClosedCells += static_cast<int64_t>(iceFree);
                stats.MaxClosedDepthM = std::max(stats.MaxClosedDepthM, level - g[static_cast<size_t>(sink)]);
            }

            // The start of the gradient: the lake cells at the outlet (open), else the sink.
            queue.clear();
            if (open)
            {
                const int32_t oc = outSaddle.CellHere;
                const int32_t ox = oc % w;
                const int32_t oy = oc / w;
                for (int32_t k = -1; k < 8; ++k)
                {
                    const int32_t nx = (k < 0) ? ox : (ox + k_Dx[k]);
                    const int32_t ny = (k < 0) ? oy : (oy + k_Dy[k]);
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                    {
                        continue;
                    }
                    const size_t ni = (static_cast<size_t>(ny) * static_cast<size_t>(w)) + static_cast<size_t>(nx);
                    if (label[ni] == p && out_state[ni] == state && dist[ni] < 0)
                    {
                        dist[ni] = 0;
                        queue.push_back(static_cast<int32_t>(ni));
                    }
                }
            }

            if (queue.empty())
            {
                dist[static_cast<size_t>(sink)] = 0;
                queue.push_back(sink);
            }

            if (!open)
            {
                out_state[static_cast<size_t>(sink)] = 3.0f;
            }

            const float levelF = static_cast<float>(level);
            const float ulp = std::nextafter(levelF, std::numeric_limits<float>::infinity()) - levelF;

            for (size_t head = 0u; head < queue.size(); ++head)
            {
                const int32_t c = queue[head];
                const size_t ci = static_cast<size_t>(c);
                water[ci] = static_cast<double>(levelF + (static_cast<float>(dist[ci]) * ulp));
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
                    if (dist[ni] < 0 && label[ni] == p && out_state[ni] >= 1.0f)
                    {
                        dist[ni] = dist[ci] + 1;
                        queue.push_back(static_cast<int32_t>(ni));
                    }
                }
            }
        }

        // 6. Routing surface for the dry land: an eps flood from the ocean, the border, the lakes and the dry sinks,
        // the surface the GPU fill keeps. Only lake cells (state >= 1) hold standing water.
        FloodResult route{};
        PriorityFlood(w, h, g, waterSeed, water, static_cast<double>(params.FillEpsM), route);

        for (size_t i = 0u; i < n; ++i)
        {
            out_water[i] = static_cast<float>(route.Filled[i]);
        }

        return stats;
    }
}
