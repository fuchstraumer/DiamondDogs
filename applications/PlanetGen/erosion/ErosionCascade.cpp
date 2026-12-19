#include "ErosionCascade.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <queue>
#include <span>
#include <vector>

namespace
{
    void Edt1D(std::span<const float> f, std::span<float> d, std::vector<int32_t>& v, std::vector<float>& z);
}

namespace planet::erosion
{
    void PrepareOceanFloor(PatchData& patch, double shelf_width_km, bool shape_floor)
    {
        const int32_t width = patch.Width;
        const int32_t height = patch.Height;
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        const float dxKm = static_cast<float>(patch.DxM * 1.0e-3);
        const float shelfKm = static_cast<float>(shelf_width_km);
        const std::vector<float> sdf = ComputeSignedDistanceField(patch.OceanBase, width, height);

        // Shelf from -10 m to -120 m, a 50 km slope to -3500 m, then the abyss to -4500 m over 400 km.
        const auto profileM = [shelfKm](float dist_km) -> float
        {
            if (dist_km <= shelfKm)
            {
                return -10.0f - (110.0f * (dist_km / shelfKm));
            }

            const float t = std::clamp((dist_km - shelfKm) / 50.0f, 0.0f, 1.0f);
            const float slope = -120.0f - (3380.0f * (t * t * (3.0f - (2.0f * t))));
            const float abyss = -1000.0f * std::clamp((dist_km - shelfKm - 50.0f) / 400.0f, 0.0f, 1.0f);
            return slope + abyss;
        };

        for (size_t i = 0u; i < count; ++i)
        {
            if (shape_floor && patch.OceanBase[i] > k_LandSentinel * 0.5f)
            {
                const float floorM = std::min(profileM(-sdf[i] * dxKm), std::min(patch.SeafloorH[i], -1.0f));
                patch.SeafloorH[i] = floorM;
                patch.StartH[i] = floorM;
                patch.InitialSediment[i] = 0.0f;
                patch.CoarseRefH[i] = floorM;
            }
        }

        std::vector<float> baseHeights(count, 0.0f);
        std::vector<float> seedHeights(count, 0.0f);
        std::vector<uint8_t> isSeed(count, 0u);

        for (size_t i = 0u; i < count; ++i)
        {
            baseHeights[i] = patch.StartH[i] + patch.InitialSediment[i];
            seedHeights[i] = patch.StartH[i];

            if (patch.OceanBase[i] > k_LandSentinel * 0.5f)
            {
                isSeed[i] = 1u;
            }
        }

        patch.MarineSpillH.assign(count, 0.0f);
        ComputePriorityFlood(width, height, baseHeights, seedHeights, isSeed, 0.0f, patch.MarineSpillH);
    }

    void ComputePriorityFlood(int32_t width,
                              int32_t height,
                              std::span<const float> base_heights,
                              std::span<const float> initial_seed,
                              std::span<const uint8_t> is_seed,
                              float eps,
                              std::span<float> out_filled)
    {
        struct FloodNode
        {
            float WaterH;
            int32_t Idx;

            bool operator>(const FloodNode& other) const noexcept
            {
                return WaterH > other.WaterH;
            }
        };

        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        std::vector<uint8_t> done(count, 0u);
        std::priority_queue<FloodNode, std::vector<FloodNode>, std::greater<FloodNode>> open;

        for (size_t i = 0u; i < count; ++i)
        {
            if (is_seed[i] != 0u)
            {
                done[i] = 1u;
                out_filled[i] = initial_seed[i];
                open.push(FloodNode{ .WaterH = initial_seed[i], .Idx = static_cast<int32_t>(i) });
            }
            else
            {
                out_filled[i] = base_heights[i];
            }
        }

        constexpr int32_t k_FillDx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
        constexpr int32_t k_FillDy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };

        while (!open.empty())
        {
            const FloodNode cur = open.top();
            open.pop();
            const int32_t cx = cur.Idx % width;
            const int32_t cy = cur.Idx / width;

            for (int32_t k = 0; k < 8; ++k)
            {
                const int32_t nx = cx + k_FillDx[k];
                const int32_t ny = cy + k_FillDy[k];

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
                out_filled[n] = std::max(base_heights[n], cur.WaterH + eps);
                open.push(FloodNode{ .WaterH = out_filled[n], .Idx = static_cast<int32_t>(n) });
            }
        }
    }
}

namespace
{
    // Exact O(N) 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher 2012).
    void Edt1D(std::span<const float> f, std::span<float> d, std::vector<int32_t>& v, std::vector<float>& z)
    {
        const int32_t n = static_cast<int32_t>(f.size());
        v.resize(static_cast<size_t>(n));
        z.resize(static_cast<size_t>(n + 1));

        int32_t k = 0;
        v[0] = 0;
        z[0] = -std::numeric_limits<float>::infinity();
        z[1] = std::numeric_limits<float>::infinity();

        for (int32_t q = 1; q < n; ++q)
        {
            float s = 0.0f;

            while (true)
            {
                const int32_t vk = v[static_cast<size_t>(k)];
                const float fq = f[static_cast<size_t>(q)];
                const float fv = f[static_cast<size_t>(vk)];
                s = ((fq + static_cast<float>(q * q)) - (fv + static_cast<float>(vk * vk)))
                    / static_cast<float>(2 * (q - vk));

                if (s > z[static_cast<size_t>(k)] || k == 0)
                {
                    if (s <= z[static_cast<size_t>(k)] && k == 0)
                    {
                        break;
                    }

                    break;
                }

                --k;
            }

            ++k;
            v[static_cast<size_t>(k)] = q;
            z[static_cast<size_t>(k)] = s;
            z[static_cast<size_t>(k + 1)] = std::numeric_limits<float>::infinity();
        }

        k = 0;

        for (int32_t q = 0; q < n; ++q)
        {
            while (z[static_cast<size_t>(k + 1)] < static_cast<float>(q))
            {
                ++k;
            }

            const int32_t vk = v[static_cast<size_t>(k)];
            const float diff = static_cast<float>(q - vk);
            d[static_cast<size_t>(q)] = (diff * diff) + f[static_cast<size_t>(vk)];
        }
    }
}

namespace planet::erosion
{
    std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        constexpr float k_Inf = 1.0e20f;

        const auto runEdt2D = [&](bool target_ocean) -> std::vector<float>
        {
            std::vector<float> grid(count, k_Inf);

            for (size_t i = 0u; i < count; ++i)
            {
                const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);

                if (isOcean == target_ocean)
                {
                    grid[i] = 0.0f;
                }
            }

            std::vector<float> tmp(count, 0.0f);
            std::vector<float> lineIn(static_cast<size_t>(std::max(width, height)), 0.0f);
            std::vector<float> lineOut(static_cast<size_t>(std::max(width, height)), 0.0f);
            std::vector<int32_t> v;
            std::vector<float> z;

            for (int32_t x = 0; x < width; ++x)
            {
                for (int32_t y = 0; y < height; ++y)
                {
                    lineIn[static_cast<size_t>(y)] = grid[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)];
                }

                Edt1D(std::span{ lineIn.data(), static_cast<size_t>(height) },
                      std::span{ lineOut.data(), static_cast<size_t>(height) },
                      v,
                      z);

                for (int32_t y = 0; y < height; ++y)
                {
                    tmp[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = lineOut[static_cast<size_t>(y)];
                }
            }

            for (int32_t y = 0; y < height; ++y)
            {
                const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(width);
                Edt1D(std::span{ tmp.data() + rowBase, static_cast<size_t>(width) },
                      std::span{ grid.data() + rowBase, static_cast<size_t>(width) },
                      v,
                      z);
            }

            return grid;
        };

        const std::vector<float> distToOceanSq = runEdt2D(true);
        const std::vector<float> distToLandSq = runEdt2D(false);
        std::vector<float> sdf(count, 0.0f);

        for (size_t i = 0u; i < count; ++i)
        {
            const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);
            sdf[i] = isOcean ? -std::sqrt(distToLandSq[i]) : std::sqrt(distToOceanSq[i]);
        }

        return sdf;
    }
}
