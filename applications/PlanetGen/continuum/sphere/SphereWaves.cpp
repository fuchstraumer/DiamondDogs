#include "SphereWaves.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    // Weaker waves than this do not count, so the search over a shelf ends.
    constexpr float k_LeastWaveStrength = 0.02f;
    // A coast of square cells is a stair, 4 / pi times longer than the coast, on average over all directions.
    constexpr double k_CoastPerStair = 0.25 * std::numbers::pi;

    // Sets the strength in the open sea, and carries it over the shallow sea to the coasts.
    void SpreadWaves(const SphereMeshData& mesh,
                     std::span<const float> above_sea_km,
                     std::span<const uint8_t> connected_ocean,
                     const WaveLaw& law,
                     std::vector<float>& out_strength);
}

bool HasWaves(const RunOptions& options) noexcept
{
    return options.WaveWear > 0.0;
}

WaveLaw MakeWaveLaw(const RunOptions& options) noexcept
{
    return WaveLaw
    {
        .RetreatKmPerMy = options.WaveWear * k_WaveRetreatKmPerMy,
        .BaseKm = k_WaveBaseKm,
        .ShelterKm = k_WaveShelterKm,
    };
}

void SolveWaves(const SphereMeshData& mesh,
                std::span<const float> above_sea_km,
                std::span<const uint8_t> connected_ocean,
                const WaveLaw& law,
                WaveMap& out_map)
{
    using FloatBatch = math::Batch<float, math::k_FloatLanes>;
    using IntBatch = math::Batch<int32_t, math::k_FloatLanes>;
    using FourSides = math::InterleavedInts4<math::k_FloatLanes>;

    constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
    const size_t nCells = above_sea_km.size();
    SpreadWaves(mesh, above_sea_km, connected_ocean, law, out_map.Strength);
    out_map.WearKmPerMy.resize(nCells);

    // Each side of the cell that has waves goes back, and takes the whole height of the cell above the wave base.
    const FloatBatch perSide = FloatBatch::Replicate(static_cast<float>(law.RetreatKmPerMy * k_CoastPerStair / mesh.DxKm));
    const FloatBatch base = FloatBatch::Replicate(static_cast<float>(law.BaseKm));
    const FloatBatch none = FloatBatch::Zero();
    const int32_t* const neighbors = reinterpret_cast<const int32_t*>(mesh.CellNbrs.data());

    for (size_t first = 0u; first < nCells; first += k_Lanes)
    {
        const FourSides across = math::LoadInterleaved4<math::k_FloatLanes>(neighbors + (first * 4u));
        FloatBatch sides = none;

        for (const IntBatch next : { across.First, across.Second, across.Third, across.Fourth })
        {
            sides = sides + FloatBatch::Gather(out_map.Strength.data(), next);
        }

        const FloatBatch height = (FloatBatch::Load(&above_sea_km[first]) + base).Max(none);
        (sides * perSide * height).Store(&out_map.WearKmPerMy[first]);
    }
}

namespace
{
    void SpreadWaves(const SphereMeshData& mesh,
                     std::span<const float> above_sea_km,
                     std::span<const uint8_t> connected_ocean,
                     const WaveLaw& law,
                     std::vector<float>& out_strength)
    {
        struct Front
        {
            uint32_t Cell;
            float Strength;
        };

        const float shallowKm = static_cast<float>(-k_WaveDeepKm);
        const float overOneCell = static_cast<float>(std::exp(-mesh.DxKm / law.ShelterKm));
        const float overOneCorner = static_cast<float>(std::exp(-std::numbers::sqrt2 * mesh.DxKm / law.ShelterKm));
        out_strength.assign(above_sea_km.size(), 0.0f);
        std::vector<Front> front;

        // scalar, SIMD exception (b): the open sea is one test, and only the cells at its edge go on
        for (size_t cell = 0u; cell < above_sea_km.size(); ++cell)
        {
            out_strength[cell] = (connected_ocean[cell] != 0u && above_sea_km[cell] <= shallowKm) ? 1.0f : 0.0f;
        }

        const auto pass = [&](uint32_t from, float strength, std::vector<Front>& out_front)
        {
            const std::span<const int32_t> ring = std::span{ mesh.CellRing }.subspan(size_t{ from } * 8u, 8u);

            for (size_t k = 0u; k < 8u; ++k)
            {
                const uint32_t next = static_cast<uint32_t>(ring[k]);
                // odd places of the ring are corners
                const float here = strength * (((k & 1u) != 0u) ? overOneCorner : overOneCell);
                const bool isShallowSea = connected_ocean[next] != 0u && above_sea_km[next] > shallowKm;

                if (isShallowSea && here > out_strength[next] && here > k_LeastWaveStrength)
                {
                    out_strength[next] = here;
                    out_front.push_back(Front{ .Cell = next, .Strength = here });
                }
            }
        };

        for (size_t cell = 0u; cell < above_sea_km.size(); ++cell)
        {
            if (connected_ocean[cell] != 0u && above_sea_km[cell] <= shallowKm)
            {
                pass(static_cast<uint32_t>(cell), 1.0f, front);
            }
        }

        std::vector<Front> next;

        while (!front.empty())
        {
            next.clear();

            for (const Front& at : front)
            {
                // a stronger wave came another way
                if (at.Strength == out_strength[at.Cell])
                {
                    pass(at.Cell, at.Strength, next);
                }
            }

            std::swap(front, next);
        }
    }
}

}
