#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <queue>
#include <span>
#include <utility>
#include <vector>

namespace planet::erosion
{
    // Exact Barnes (2014) Priority-Flood from the cells where is_seed[i] != 0, over the 8 neighbours.
    // Seed cells keep seed_h[i]; other cells rise to max(ground[i], parent + eps_k), with eps_k = eps on a side and
    // eps * sqrt(2) on a diagonal. With T = float the arithmetic is the GPU fill's (Drainage.slang): the result is
    // then at or above the fill that the GPU Planchon-Darboux passes reach, which they need, because they only lower.
    template <typename T>
    void PriorityFlood(int32_t width,
                       int32_t height,
                       std::span<const T> ground,
                       std::span<const T> seed_h,
                       std::span<const uint8_t> is_seed,
                       T eps,
                       std::span<T> out_filled)
    {
        using Node = std::pair<T, int32_t>;
        constexpr int32_t k_Dx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
        constexpr int32_t k_Dy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };
        const T epsSide = eps;
        const T epsDiag = eps * static_cast<T>(1.41421356237310);
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        std::vector<uint8_t> done(count, 0u);
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

        for (size_t i = 0u; i < count; ++i)
        {
            if (is_seed[i] != 0u)
            {
                done[i] = 1u;
                out_filled[i] = seed_h[i];
                open.emplace(seed_h[i], static_cast<int32_t>(i));
            }
            else
            {
                out_filled[i] = ground[i];
            }
        }

        while (!open.empty())
        {
            const auto [curH, cur] = open.top();
            open.pop();
            const int32_t cx = cur % width;
            const int32_t cy = cur / width;

            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = cx + k_Dx[k];
                const int32_t ny = cy + k_Dy[k];

                if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                {
                    continue;
                }

                const size_t n = (static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx);

                if (done[n] != 0u)
                {
                    continue;
                }

                done[n] = 1u;
                const T step = ((k & 1) != 0) ? epsDiag : epsSide;
                out_filled[n] = std::max(ground[n], curH + step);
                open.emplace(out_filled[n], static_cast<int32_t>(n));
            }
        }
    }
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
