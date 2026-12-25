#include "ErosionCascade.hpp"
#include "ErosionFlood.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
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
    // Gives the ocean cells among eight their seafloor. Land cells keep every value.
    void ShapeFloor8(float shelf_km,
                     float dx_km,
                     const float* sdf,
                     const float* ocean_base,
                     float* seafloor,
                     float* start,
                     float* sediment,
                     float* reference);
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

        if (shape_floor)
        {
            const size_t wideCount = count / 8u * 8u;

            for (size_t i = 0u; i < wideCount; i += 8u)
            {
                ShapeFloor8(shelfKm,
                            dxKm,
                            sdf.data() + i,
                            patch.OceanBase.data() + i,
                            patch.SeafloorH.data() + i,
                            patch.StartH.data() + i,
                            patch.InitialSediment.data() + i,
                            patch.CoarseRefH.data() + i);
            }

            // the last cells go through copies of eight
            if (const size_t rest = count - wideCount; rest > 0u)
            {
                std::array<math::Float32x8, 6> tail{};
                const std::array<float*, 6> fields
                {
                    nullptr,
                    patch.OceanBase.data(),
                    patch.SeafloorH.data(),
                    patch.StartH.data(),
                    patch.InitialSediment.data(),
                    patch.CoarseRefH.data(),
                };
                std::copy_n(sdf.data() + wideCount, rest, &tail[0][0]);

                for (size_t field = 1u; field < fields.size(); ++field)
                {
                    std::copy_n(fields[field] + wideCount, rest, &tail[field][0]);
                }

                ShapeFloor8(shelfKm,
                            dxKm,
                            &tail[0][0],
                            &tail[1][0],
                            &tail[2][0],
                            &tail[3][0],
                            &tail[4][0],
                            &tail[5][0]);

                for (size_t field = 2u; field < fields.size(); ++field)
                {
                    std::copy_n(&tail[field][0], rest, fields[field] + wideCount);
                }
            }
        }

        std::vector<float> baseHeights(count, 0.0f);
        std::vector<uint8_t> isSeed(count, 0u);
        const math::FloatVector8 threshold = math::FloatVector8::Replicate(k_LandSentinel * 0.5f);
        const math::IntVector8 seed = math::IntVector8::Replicate(1);
        const size_t wideCount = count / 8u * 8u;

        for (size_t i = 0u; i < wideCount; i += 8u)
        {
            const math::VectorMask8 isOcean =
                math::FloatVector8::Load(patch.OceanBase.data() + i).CompareGreater(threshold);
            (math::FloatVector8::Load(patch.StartH.data() + i) +
             math::FloatVector8::Load(patch.InitialSediment.data() + i))
                .Store(baseHeights.data() + i);
            math::Select(isOcean, math::IntVector8::Zero(), seed).StoreBytes(isSeed.data() + i);
        }

        for (size_t i = wideCount; i < count; ++i)
        {
            baseHeights[i] = patch.StartH[i] + patch.InitialSediment[i];
            isSeed[i] = (patch.OceanBase[i] > k_LandSentinel * 0.5f) ? 1u : 0u;
        }

        patch.MarineSpillH.assign(count, 0.0f);
        PriorityFlood(width, height, baseHeights, patch.StartH, isSeed, 0.0f, patch.MarineSpillH);
    }
}

namespace
{
    void ShapeFloor8(float shelf_km,
                     float dx_km,
                     const float* sdf,
                     const float* ocean_base,
                     float* seafloor,
                     float* start,
                     float* sediment,
                     float* reference)
    {
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 shelf = math::FloatVector8::Replicate(shelf_km);
        const math::FloatVector8 distance =
            -math::FloatVector8::Load(sdf) * math::FloatVector8::Replicate(dx_km);

        // Shelf from -10 m to -120 m, a 50 km slope to -3500 m, then the abyss to -4500 m over 400 km.
        const math::FloatVector8 pastShelf = distance - shelf;
        const math::FloatVector8 t = (pastShelf / math::FloatVector8::Replicate(50.0f)).Max(zero).Min(one);
        const math::FloatVector8 smooth =
            t.MultiplyAdd(math::FloatVector8::Replicate(-2.0f), math::FloatVector8::Replicate(3.0f));
        const math::FloatVector8 slope = (t * t * smooth).MultiplyAdd(math::FloatVector8::Replicate(-3380.0f),
                                                                      math::FloatVector8::Replicate(-120.0f));
        const math::FloatVector8 deep =
            (pastShelf - math::FloatVector8::Replicate(50.0f)) / math::FloatVector8::Replicate(400.0f);
        const math::FloatVector8 abyss = math::FloatVector8::Replicate(-1000.0f) * deep.Max(zero).Min(one);
        const math::FloatVector8 onShelf =
            (distance / shelf)
                .MultiplyAdd(math::FloatVector8::Replicate(-110.0f), math::FloatVector8::Replicate(-10.0f));
        const math::VectorMask8 isShelf =
            (shelf_km > 0.0f) ? distance.CompareLessOrEqual(shelf) : math::VectorMask8{};
        const math::FloatVector8 profileM = math::Select(isShelf, slope + abyss, onShelf);

        const math::VectorMask8 isOcean =
            math::FloatVector8::Load(ocean_base)
                .CompareGreater(math::FloatVector8::Replicate(planet::erosion::k_LandSentinel * 0.5f));
        const math::FloatVector8 seafloorM = math::FloatVector8::Load(seafloor);
        const math::FloatVector8 floorM = profileM.Min(seafloorM.Min(math::FloatVector8::Replicate(-1.0f)));
        math::Select(isOcean, seafloorM, floorM).Store(seafloor);
        math::Select(isOcean, math::FloatVector8::Load(start), floorM).Store(start);
        math::Select(isOcean, math::FloatVector8::Load(sediment), zero).Store(sediment);
        math::Select(isOcean, math::FloatVector8::Load(reference), floorM).Store(reference);
    }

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
            // 0 on a target cell, infinity elsewhere
            std::vector<double> grid(count);
            const math::DoubleVector threshold =
                math::DoubleVector::Replicate(planet::erosion::k_LandSentinel * 0.5f);
            const math::DoubleVector ocean = math::DoubleVector::Replicate(target_ocean ? 0.0 : k_Inf);
            const math::DoubleVector land = math::DoubleVector::Replicate(target_ocean ? k_Inf : 0.0);
            const size_t wideCount = count / 4u * 4u;

            for (size_t i = 0u; i < wideCount; i += 4u)
            {
                const math::VectorMaskD isOcean =
                    math::DoubleVector::LoadFloat(ocean_base.data() + i).CompareGreater(threshold);
                math::Select(isOcean, land, ocean).Store(grid.data() + i);
            }

            for (size_t i = wideCount; i < count; ++i)
            {
                const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);
                grid[i] = (isOcean == target_ocean) ? 0.0 : k_Inf;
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

        const math::DoubleVector threshold =
            math::DoubleVector::Replicate(planet::erosion::k_LandSentinel * 0.5f);
        const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
        const size_t wideCount = count / 4u * 4u;

        // Each side measures to the nearest cell centre of the other side; the coast lies half a cell between
        // them. An empty target (all land or all ocean) gives an infinite distance.
        for (size_t i = 0u; i < wideCount; i += 4u)
        {
            const math::VectorMaskD isOcean =
                math::DoubleVector::LoadFloat(ocean_base.data() + i).CompareGreater(threshold);
            const math::DoubleVector toOcean =
                math::DoubleVector::Load(distToOceanSq.data() + i).Sqrt() - half;
            const math::DoubleVector toLand = math::DoubleVector::Load(distToLandSq.data() + i).Sqrt() - half;
            math::Select(isOcean, toOcean, -toLand).StoreFloat(sdf.data() + i);
        }

        for (size_t i = wideCount; i < count; ++i)
        {
            const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);
            sdf[i] = static_cast<float>(isOcean ? -(std::sqrt(distToLandSq[i]) - 0.5) : (std::sqrt(distToOceanSq[i]) - 0.5));
        }

        return sdf;
    }
}
