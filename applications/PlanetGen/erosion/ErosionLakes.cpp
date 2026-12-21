#include "ErosionLakes.hpp"
#include "geo/Strata.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <queue>
#include <span>
#include <vector>

namespace
{
    constexpr int32_t k_Dx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
    constexpr int32_t k_Dy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };
    constexpr float k_MinDepthM = 0.01f;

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

    struct FloodResult
    {
        std::vector<float> Filled;
        std::vector<int32_t> Parent;
        std::vector<int32_t> Order;
    };

    // Barnes (2014) Priority-Flood with flow directions: each cell drains to the cell that flooded it.
    void PriorityFlood(int32_t w,
                       int32_t h,
                       std::span<const float> ground,
                       std::span<const uint8_t> is_seed,
                       std::span<const float> seed_h,
                       float eps,
                       FloodResult& out)
    {
        struct Node
        {
            float H;
            int32_t Idx;

            bool operator>(const Node& other) const noexcept
            {
                return H > other.H;
            }
        };

        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        out.Filled.assign(ground.begin(), ground.end());
        out.Parent.assign(n, -1);
        out.Order.clear();
        out.Order.reserve(n);
        std::vector<uint8_t> done(n, 0u);
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

        for (size_t i = 0u; i < n; ++i)
        {
            if (is_seed[i] != 0u)
            {
                done[i] = 1u;
                out.Filled[i] = seed_h[i];
                open.push(Node{ .H = seed_h[i], .Idx = static_cast<int32_t>(i) });
            }
        }

        while (!open.empty())
        {
            const Node c = open.top();
            open.pop();
            out.Order.push_back(c.Idx);
            const int32_t cx = c.Idx % w;
            const int32_t cy = c.Idx / w;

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
                out.Filled[ni] = std::max(ground[ni], c.H + eps);
                out.Parent[ni] = c.Idx;
                open.push(Node{ .H = out.Filled[ni], .Idx = static_cast<int32_t>(ni) });
            }
        }
    }

    double SeepRate(const planet::erosion::LakeInputs& in, const planet::erosion::LakeParams& params, size_t i)
    {
        double rate = k_NoStrataSeepMYr;

        if (in.Strata != nullptr)
        {
            const uint32_t layer = std::min(in.RockLayer[i], geo::k_StrataMaxLayers);
            const uint32_t family = std::min(in.Strata->Layers[layer].Info[0], static_cast<uint32_t>(k_FamilySeepMYr.size() - 1u));
            rate = k_FamilySeepMYr[family];
        }

        const double t = std::clamp(static_cast<double>(in.SedimentH[i]) / k_MudSealM, 0.0, 1.0);
        const double seal = t * t * (3.0 - (2.0 * t));
        return params.SeepScale * (rate + ((k_MudSeepMYr - rate) * seal));
    }
}

namespace planet::erosion
{
    LakeStats SolveLakes(const LakeInputs& in,
                         const LakeParams& params,
                         std::span<float> out_water,
                         std::span<float> out_closed)
    {
        const int32_t w = in.Width;
        const int32_t h = in.Height;
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        LakeStats stats{};

        FloodResult flood{};
        PriorityFlood(w, h, in.GroundH, in.IsSeed, in.GroundH, params.FillEpsM, flood);

        // Inflow: each cell drains to the cell that flooded it, so accumulate in reverse flood order.
        std::vector<double> acc(n, 0.0);
        for (size_t i = 0u; i < n; ++i)
        {
            acc[i] = static_cast<double>(in.WaterSource[i]);
        }

        for (auto it = flood.Order.rbegin(); it != flood.Order.rend(); ++it)
        {
            const int32_t p = flood.Parent[static_cast<size_t>(*it)];
            if (p >= 0)
            {
                acc[static_cast<size_t>(p)] += acc[static_cast<size_t>(*it)];
            }
        }

        std::vector<int32_t> label(n, -1);
        std::vector<uint8_t> lakeSeed(in.IsSeed.begin(), in.IsSeed.end());
        std::vector<float> seedH(in.GroundH.begin(), in.GroundH.end());
        std::vector<int32_t> stack;
        std::vector<int32_t> cells;
        std::fill(out_closed.begin(), out_closed.end(), 0.0f);

        const auto isDepression = [&](size_t i)
        {
            return (in.IsSeed[i] == 0u) && ((flood.Filled[i] - in.GroundH[i]) > k_MinDepthM);
        };

        for (size_t start = 0u; start < n; ++start)
        {
            if (label[start] >= 0 || !isDepression(start))
            {
                continue;
            }

            const int32_t id = stats.Depressions++;
            cells.clear();
            stack.clear();
            stack.push_back(static_cast<int32_t>(start));
            label[start] = id;
            double inflow = 0.0;
            float spill = -1.0e30f;

            while (!stack.empty())
            {
                const int32_t c = stack.back();
                stack.pop_back();
                cells.push_back(c);
                inflow = std::max(inflow, acc[static_cast<size_t>(c)]);
                spill = std::max(spill, flood.Filled[static_cast<size_t>(c)]);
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

                    if (label[ni] < 0 && isDepression(ni))
                    {
                        label[ni] = id;
                        stack.push_back(static_cast<int32_t>(ni));
                    }
                }
            }

            const auto byGround = [&](int32_t a, int32_t b)
            {
                return in.GroundH[static_cast<size_t>(a)] < in.GroundH[static_cast<size_t>(b)];
            };
            std::sort(cells.begin(), cells.end(), byGround);

            const double tempC = params.SeaLevelTempC - (0.0065 * std::max(static_cast<double>(spill) - params.SeaLevelM, 0.0));
            const double evap = params.EvapM0 * std::max(tempC, 0.0) / 20.0;
            double loss = 0.0;
            size_t lakeCount = cells.size();

            for (size_t k = 0u; k < cells.size(); ++k)
            {
                loss += (evap + SeepRate(in, params, static_cast<size_t>(cells[k]))) * params.CellAreaM2;

                if (loss >= inflow)
                {
                    lakeCount = k;
                    break;
                }
            }

            if (lakeCount == cells.size())
            {
                ++stats.OpenLakes;
                stats.OpenCells += static_cast<int64_t>(cells.size());
                continue;
            }

            if (lakeCount == 0u)
            {
                ++stats.DryBasins;
                // The lowest cell is a sink with no standing water: it takes the basin's load as a playa.
                lakeSeed[static_cast<size_t>(cells[0])] = 1u;
                out_closed[static_cast<size_t>(cells[0])] = 2.0f;
                continue;
            }

            ++stats.ClosedLakes;
            stats.ClosedCells += static_cast<int64_t>(lakeCount);
            const float level = in.GroundH[static_cast<size_t>(cells[lakeCount])];
            stats.MaxClosedDepthM = std::max(stats.MaxClosedDepthM, static_cast<double>(level - in.GroundH[static_cast<size_t>(cells[0])]));

            // Only the deepest cell is a seed (the sink). The flood fills the other lake cells to the level plus the fill
            // gradient, so they drain toward the sink and trap up to their depth.
            for (size_t k = 0u; k < lakeCount; ++k)
            {
                out_closed[static_cast<size_t>(cells[k])] = 1.0f;
            }

            const size_t deepest = static_cast<size_t>(cells[0]);
            lakeSeed[deepest] = 1u;
            seedH[deepest] = level;
            out_closed[deepest] = 2.0f;
        }

        // Second flood: each closed lake or dry basin has one sink at its level, so its floor drains into it.
        FloodResult water{};
        PriorityFlood(w, h, in.GroundH, lakeSeed, seedH, params.FillEpsM, water);
        std::copy(water.Filled.begin(), water.Filled.end(), out_water.begin());
        return stats;
    }
}
