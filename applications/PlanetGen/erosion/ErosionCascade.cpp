#include "ErosionCascade.hpp"
#include "ErosionFlood.hpp"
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
    void Edt1D(std::span<const double> f, std::span<double> d, std::vector<int32_t>& v, std::vector<double>& z);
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
            if (shelfKm > 0.0f && dist_km <= shelfKm)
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
        PriorityFlood<float>(width, height, baseHeights, seedHeights, isSeed, 0.0f, patch.MarineSpillH);
    }
}

namespace
{
    // Exact O(N) 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher 2012), in double: f + q^2 stays
    // exact past 2^24, where float fails at a width of 4096. Infinite entries (no target) are left out of the lower
    // envelope; a line with no finite entry stays infinite.
    void Edt1D(std::span<const double> f, std::span<double> d, std::vector<int32_t>& v, std::vector<double>& z)
    {
        constexpr double k_Inf = std::numeric_limits<double>::infinity();
        const int32_t n = static_cast<int32_t>(f.size());
        v.resize(static_cast<size_t>(n));
        z.resize(static_cast<size_t>(n + 1));
        int32_t k = -1;

        for (int32_t q = 0; q < n; ++q)
        {
            const double fq = f[static_cast<size_t>(q)];

            if (!std::isfinite(fq))
            {
                continue;
            }

            const double qd = static_cast<double>(q);
            double s = -k_Inf;

            while (k >= 0)
            {
                const int32_t vk = v[static_cast<size_t>(k)];
                const double vd = static_cast<double>(vk);
                s = ((fq + (qd * qd)) - (f[static_cast<size_t>(vk)] + (vd * vd))) / (2.0 * (qd - vd));

                if (s <= z[static_cast<size_t>(k)])
                {
                    --k;
                }
                else
                {
                    break;
                }
            }

            if (k < 0)
            {
                s = -k_Inf;
            }

            ++k;
            v[static_cast<size_t>(k)] = q;
            z[static_cast<size_t>(k)] = s;
            z[static_cast<size_t>(k + 1)] = k_Inf;
        }

        if (k < 0)
        {
            std::fill(d.begin(), d.end(), k_Inf);
            return;
        }

        k = 0;

        for (int32_t q = 0; q < n; ++q)
        {
            const double qd = static_cast<double>(q);

            while (z[static_cast<size_t>(k + 1)] < qd)
            {
                ++k;
            }

            const int32_t vk = v[static_cast<size_t>(k)];
            const double diff = qd - static_cast<double>(vk);
            d[static_cast<size_t>(q)] = (diff * diff) + f[static_cast<size_t>(vk)];
        }
    }
}

namespace planet::erosion
{
    std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        constexpr double k_Inf = std::numeric_limits<double>::infinity();

        const auto runEdt2D = [&](bool target_ocean) -> std::vector<double>
        {
            std::vector<double> grid(count, k_Inf);

            for (size_t i = 0u; i < count; ++i)
            {
                const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);

                if (isOcean == target_ocean)
                {
                    grid[i] = 0.0;
                }
            }

            std::vector<double> tmp(count, 0.0);
            std::vector<double> lineIn(static_cast<size_t>(std::max(width, height)), 0.0);
            std::vector<double> lineOut(static_cast<size_t>(std::max(width, height)), 0.0);
            std::vector<int32_t> v;
            std::vector<double> z;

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

        const std::vector<double> distToOceanSq = runEdt2D(true);
        const std::vector<double> distToLandSq = runEdt2D(false);
        std::vector<float> sdf(count, 0.0f);

        for (size_t i = 0u; i < count; ++i)
        {
            const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);
            // Each side measures to the nearest cell centre of the other side; the coast lies half a cell between them.
            // An empty target (all land or all ocean) gives an infinite distance.
            sdf[i] = static_cast<float>(isOcean ? -(std::sqrt(distToLandSq[i]) - 0.5) : (std::sqrt(distToOceanSq[i]) - 0.5));
        }

        return sdf;
    }
}
