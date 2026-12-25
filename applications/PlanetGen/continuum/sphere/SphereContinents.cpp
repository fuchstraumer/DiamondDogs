#include "SphereContinents.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numbers>
#include <queue>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    constexpr double k_BeltTrait = -0.95;
    constexpr double k_VoronoiMobileShare = 0.15;
    constexpr double k_SwissSoftRank = 0.05;

    struct LandField
    {
        std::span<const Double3> CellDirs;
        std::span<const Double3> WarpedDirs;
        std::span<const uint32_t> LandCells;
        uint32_t NoiseSeed{ 0u };
        double RadiusKm{ 0.0 };
    };

    struct NearestSeeds
    {
        size_t First;
        size_t Second;
        double FirstRad;
        double SecondRad;
    };

    Double3 WarpDirection(const Double3& dir, uint32_t noise_seed) noexcept;
    std::vector<uint32_t> FindOceanCells(std::span<const double> score, double land_fraction);
    std::vector<double> DistanceFromCellsKm(const SphereMeshData& mesh,
                                            std::span<const uint32_t> cells,
                                            double reach_km);
    void SeedFbmTraits(const LandField& land, SphereSceneData& scene);
    void SeedCratonTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene);
    void SeedSwissTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene);
    void SeedVoronoiTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene);
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
                      bool traits_enabled,
                      int32_t terrane_count,
                      SphereSceneData& scene);
    std::vector<Double3> PlaceTerranes(const SphereMeshData& mesh,
                                       std::span<const uint32_t> deep_ocean,
                                       size_t wanted,
                                       uint64_t& rng);
    std::vector<uint32_t> FindDeepOcean(const SphereMeshData& mesh, const SphereSceneData& scene);
    NearestSeeds FindNearestSeeds(const Double3& dir, std::span<const Double3> seeds) noexcept;
    double RoundCratonTrait(const Double3& dir, const TraitFieldSpec& spec, uint32_t noise_seed) noexcept;
    double Smoothstep01(double x) noexcept;
    double WeakenByBelt(double craton_trait, double belt) noexcept;
    void SetTrait(SphereSceneData& scene, uint32_t cell, double trait) noexcept;
}

void SeedNoiseContinents(const SphereMeshData& mesh,
                         uint32_t seed,
                         double land_fraction,
                         bool traits_enabled,
                         double craton_interior_km,
                         int32_t terrane_count,
                         const TraitFieldSpec& trait_field,
                         SphereSceneData& scene)
{
    const size_t cellCount = mesh.CellDirs.size();
    const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(seed) & 0xffffffffu);
    std::vector<Double3> warpedDirs(cellCount);
    std::vector<double> score(cellCount);

    // Continent score: domain-warped macro fBm plus unwarped detail
    for (size_t i = 0; i < cellCount; ++i)
    {
        const Double3 r = mesh.CellDirs[i];
        warpedDirs[i] = WarpDirection(r, noiseSeed);
        const double macro = Fbm3D(warpedDirs[i] * k_NoiseMacroFreq, noiseSeed + 707u, k_NoiseMacroOctaves);
        const double detail = Fbm3D(r * k_NoiseDetailFreq, noiseSeed + 808u, k_NoiseDetailOctaves);
        score[i] = (k_NoiseMacroWeight * macro) + ((1.0 - k_NoiseMacroWeight) * detail);
    }

    const std::vector<double> coastKm = DistanceFromCellsKm(mesh,
                                                            FindOceanCells(score, land_fraction),
                                                            std::numeric_limits<double>::infinity());
    std::vector<uint32_t> landCells;

    for (size_t i = 0; i < cellCount; ++i)
    {
        const double thicknessKm = craton_interior_km * std::clamp(coastKm[i] / k_NoiseCoastRampKm, 0.0, 1.0);
        scene.T0[i] = static_cast<float>(thicknessKm);

        if (thicknessKm > 0.0)
        {
            landCells.push_back(static_cast<uint32_t>(i));
        }
    }

    const LandField land
    {
        .CellDirs = mesh.CellDirs,
        .WarpedDirs = warpedDirs,
        .LandCells = landCells,
        .NoiseSeed = noiseSeed,
        .RadiusKm = mesh.RadiusKm,
    };

    // The traits by rank need two cells
    if (traits_enabled && landCells.size() >= 2u)
    {
        switch (trait_field.Kind)
        {
        case TraitFieldKind::Cratons:
            SeedCratonTraits(land, trait_field, scene);
            break;
        case TraitFieldKind::Swiss:
            SeedSwissTraits(land, trait_field, scene);
            break;
        case TraitFieldKind::Voronoi:
            SeedVoronoiTraits(land, trait_field, scene);
            break;
        default:
            SeedFbmTraits(land, scene);
            break;
        }
    }

    if (terrane_count > 0)
    {
        SeedTerranes(mesh, seed, noiseSeed, traits_enabled, terrane_count, scene);
    }
}

namespace
{
    Double3 WarpDirection(const Double3& dir, uint32_t noise_seed) noexcept
    {
        const Double3 p = dir * k_NoiseWarpFreq;
        const Double3 warp
        {
            Fbm3D(p + Double3{ 3.1, -1.7, 0.5 }, noise_seed + 101u, k_NoiseWarpOctaves) - 0.5,
            Fbm3D(p + Double3{ -4.3, 2.9, -1.2 }, noise_seed + 202u, k_NoiseWarpOctaves) - 0.5,
            Fbm3D(p + Double3{ 1.4, 3.7, 2.3 }, noise_seed + 303u, k_NoiseWarpOctaves) - 0.5,
        };
        return NormalizedOrPole(dir + warp * k_NoiseWarpAmp);
    }

    // Land is the land_fraction of the cells with the highest score
    std::vector<uint32_t> FindOceanCells(std::span<const double> score, double land_fraction)
    {
        const size_t landCount =
            static_cast<size_t>(std::clamp(land_fraction, 0.0, 1.0) * static_cast<double>(score.size()));
        const size_t oceanCount = score.size() - std::max<size_t>(landCount, 1u);
        std::vector<double> ranked(score.begin(), score.end());
        std::ranges::nth_element(ranked, ranked.begin() + static_cast<std::ptrdiff_t>(oceanCount));
        const double threshold = ranked[oceanCount];
        std::vector<uint32_t> cells;
        cells.reserve(oceanCount);

        for (size_t i = 0; i < score.size(); ++i)
        {
            if (score[i] < threshold)
            {
                cells.push_back(static_cast<uint32_t>(i));
            }
        }

        return cells;
    }

    // Dijkstra over the cell centres. Cells farther than reach_km can get a larger distance or infinity
    std::vector<double> DistanceFromCellsKm(const SphereMeshData& mesh,
                                            std::span<const uint32_t> cells,
                                            double reach_km)
    {
        using QueueEntry = std::pair<double, uint32_t>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<>> frontier;
        std::vector<double> distanceKm(mesh.CellDirs.size(), std::numeric_limits<double>::infinity());

        for (const uint32_t cell : cells)
        {
            distanceKm[cell] = 0.0;
        }

        // Only the rim of the source cells can reach a new cell
        for (const uint32_t cell : cells)
        {
            const std::span<const uint32_t> neighbors{ &mesh.CellNbrs[size_t{ cell } * 4u], 4u };
            const auto isOutside = [&distanceKm](uint32_t neighbor) noexcept
            {
                return distanceKm[neighbor] != 0.0;
            };

            if (std::ranges::any_of(neighbors, isOutside))
            {
                frontier.emplace(0.0, cell);
            }
        }

        while (!frontier.empty())
        {
            const auto [distance, cell] = frontier.top();
            frontier.pop();

            if (distance > distanceKm[cell] || distance > reach_km)
            {
                continue;
            }

            for (size_t slot = size_t{ cell } * 4u; slot < (size_t{ cell } * 4u) + 4u; ++slot)
            {
                const uint32_t neighbor = mesh.CellNbrs[slot];
                const size_t edge = mesh.CellEdges[slot] & ~k_EdgeSignMask;
                const double next = distance + static_cast<double>(mesh.EdgeMidDist[(edge * 4u) + 3u]);

                if (next < distanceKm[neighbor])
                {
                    distanceKm[neighbor] = next;
                    frontier.emplace(next, neighbor);
                }
            }
        }

        return distanceKm;
    }

    // The province rank among the land cells sets the trait, so it is independent of the noise amplitude. The
    // tanh makes rigid craton cores with narrow weak mobile belts between them.
    void SeedFbmTraits(const LandField& land, SphereSceneData& scene)
    {
        std::vector<double> province(land.CellDirs.size(), 0.0);

        for (const uint32_t cell : land.LandCells)
        {
            province[cell] = Fbm3D(land.WarpedDirs[cell] * k_NoiseProvinceFreq,
                                   land.NoiseSeed + 909u,
                                   k_NoiseProvinceOctaves);
        }

        const auto provinceOf = [&province](uint32_t cell) noexcept
        {
            return province[cell];
        };
        std::vector<uint32_t> ranked(land.LandCells.begin(), land.LandCells.end());
        std::ranges::sort(ranked, {}, provinceOf);
        const double rankScale = 2.0 / static_cast<double>(ranked.size() - 1u);

        for (size_t rank = 0; rank < ranked.size(); ++rank)
        {
            const double linearTrait = (static_cast<double>(rank) * rankScale) - 1.0;
            SetTrait(scene, ranked[rank], std::tanh(2.8 * (linearTrait + 0.08)));
        }
    }

    // Round cratons with soft edges. Belts: the zero line of a warped two-octave field (ridged), weak, so
    // long sinuous belts wrap around the cratons.
    void SeedCratonTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene)
    {
        const double beltWidth = std::max(spec.BeltWidth, 1e-4);

        for (const uint32_t cell : land.LandCells)
        {
            const double beltNoise =
                Fbm3D(land.WarpedDirs[cell] * spec.BeltFreq, land.NoiseSeed + 2222u, 2) - 0.5;
            const double belt = std::clamp(1.0 - (std::abs(beltNoise) / beltWidth), 0.0, 1.0);
            const double cratonTrait = RoundCratonTrait(land.CellDirs[cell], spec, land.NoiseSeed);
            SetTrait(scene, cell, WeakenByBelt(cratonTrait, belt));
        }
    }

    // Round cratons as above. Weak belts: the highest SwissShare of the land by Swiss crest value, with a
    // soft edge in rank, so the share is exact whatever the noise distribution.
    void SeedSwissTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene)
    {
        std::vector<double> crest(land.CellDirs.size(), 0.0);

        for (const uint32_t cell : land.LandCells)
        {
            crest[cell] = SwissTurbulence3D(land.WarpedDirs[cell] * spec.BeltFreq, land.NoiseSeed + 2222u, 4);
        }

        const auto crestOf = [&crest](uint32_t cell) noexcept
        {
            return crest[cell];
        };
        std::vector<uint32_t> ranked(land.LandCells.begin(), land.LandCells.end());
        std::ranges::sort(ranked, {}, crestOf);
        const double rankScale = 1.0 / static_cast<double>(ranked.size() - 1u);

        for (size_t rank = 0; rank < ranked.size(); ++rank)
        {
            const double q = static_cast<double>(rank) * rankScale;
            const double x =
                std::clamp((q - (1.0 - spec.SwissShare - k_SwissSoftRank)) / (2.0 * k_SwissSoftRank),
                           0.0,
                           1.0);
            const double cratonTrait = RoundCratonTrait(land.CellDirs[ranked[rank]], spec, land.NoiseSeed);
            SetTrait(scene, ranked[rank], WeakenByBelt(cratonTrait, Smoothstep01(x)));
        }
    }

    // Convex cratons: the cells of a spherical Voronoi diagram on noise-warped positions. Weak belts run
    // along the cell edges with a set half-width, so no belt is thinner than that and the belts form a
    // connected network (sutures between cratons). Each craton has its own stiffness; a few are weak mobile
    // blocks.
    void SeedVoronoiTraits(const LandField& land, const TraitFieldSpec& spec, SphereSceneData& scene)
    {
        uint64_t state = MixSeed64(static_cast<uint64_t>(land.NoiseSeed) ^ 0x766f726f6e6f69ull);
        const size_t seedCount = static_cast<size_t>(spec.VoronoiCount);
        std::vector<Double3> seeds(seedCount);
        std::vector<double> seedTrait(seedCount);

        for (size_t s = 0; s < seedCount; ++s)
        {
            seeds[s] = SeedDirection(state);
            const bool mobile = SeedUniform(state) < k_VoronoiMobileShare;
            seedTrait[s] =
                mobile ? (-0.35 + (0.2 * SeedUniform(state))) : (0.55 + (0.4 * SeedUniform(state)));
        }

        for (const uint32_t cell : land.LandCells)
        {
            const Double3 w = land.WarpedDirs[cell];
            const NearestSeeds nearest = FindNearestSeeds(w, seeds);

            // Each edge (seed pair) has its own belt: present or not, and its own width
            const uint64_t pairLo = static_cast<uint64_t>(std::min(nearest.First, nearest.Second));
            const uint64_t pairHi = static_cast<uint64_t>(std::max(nearest.First, nearest.Second));
            uint64_t edgeState = MixSeed64(state ^ (pairLo * 0x9e3779b97f4a7c15ull) ^ (pairHi << 32u));
            const bool hasBelt = SeedUniform(edgeState) < spec.VoronoiBeltShare;
            const double edgeWidth =
                std::exp2(spec.VoronoiBeltSpread * ((2.0 * SeedUniform(edgeState)) - 1.0));

            // Distance to the bisector between the two nearest seeds, about half the angle difference
            const double edgeKm = 0.5 * (nearest.SecondRad - nearest.FirstRad) * land.RadiusKm;
            const double widthJitter = 0.7 + (0.6 * Fbm3D(w * spec.BeltFreq, land.NoiseSeed + 2222u, 2));
            const double x =
                std::clamp(1.0 - (edgeKm / (spec.VoronoiBeltKm * edgeWidth * widthJitter)), 0.0, 1.0);
            SetTrait(scene, cell, WeakenByBelt(seedTrait[nearest.First], hasBelt ? Smoothstep01(x) : 0.0));
        }
    }

    // Siletzia-style buoyant oceanic plateaus in the deep ocean basins
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
                      bool traits_enabled,
                      int32_t terrane_count,
                      SphereSceneData& scene)
    {
        const std::vector<uint32_t> deepOcean = FindDeepOcean(mesh, scene);

        if (deepOcean.empty())
        {
            return;
        }

        uint64_t rng = MixSeed64(static_cast<uint64_t>(seed) ^ 0x511E721A9B3C4D5Eull);
        const std::vector<Double3> centers =
            PlaceTerranes(mesh, deepOcean, static_cast<size_t>(terrane_count), rng);

        for (size_t k = 0; k < centers.size(); ++k)
        {
            const double peakKm = 27.0 + (7.0 * SeedUniform(rng));
            const double radiusKm = 320.0 + (180.0 * SeedUniform(rng));
            const uint32_t shapeSeed = noise_seed + 1500u + (static_cast<uint32_t>(k) * 37u);

            for (size_t i = 0; i < mesh.CellDirs.size(); ++i)
            {
                if (scene.T0[i] > 0.0f)
                {
                    continue;
                }

                const Double3 r = mesh.CellDirs[i];
                const double distanceKm = GeodesicKm(r, centers[k], mesh.RadiusKm);

                if (distanceKm >= radiusKm * 1.35)
                {
                    continue;
                }

                const double warp = 0.82 + (0.36 * Fbm3D(r * 12.0, shapeSeed, 2));
                const double u = (distanceKm * warp) / radiusKm;

                if (u >= 1.05)
                {
                    continue;
                }

                const double edge =
                    (u <= 0.55) ? 1.0 : 0.5 * (1.0 + std::cos(std::numbers::pi * (u - 0.55) / 0.50));
                const double thicknessKm = peakKm * edge;

                if (thicknessKm > 0.5)
                {
                    scene.T0[i] = static_cast<float>(thicknessKm);
                    scene.Trait0[i] = traits_enabled ? static_cast<float>(thicknessKm * 0.55) : 0.0f;
                    scene.Lip0[i] = static_cast<float>(thicknessKm * 0.85);
                }
            }
        }
    }

    // Random deep ocean cells, 950 km apart, or 600 km when that does not find enough of them
    std::vector<Double3> PlaceTerranes(const SphereMeshData& mesh,
                                       std::span<const uint32_t> deep_ocean,
                                       size_t wanted,
                                       uint64_t& rng)
    {
        std::vector<Double3> centers;
        centers.reserve(wanted);

        for (size_t attempt = 0; attempt < wanted * 64u && centers.size() < wanted; ++attempt)
        {
            rng = MixSeed64(rng);
            const Double3 candidate = mesh.CellDirs[deep_ocean[rng % deep_ocean.size()]];
            const double minSeparationKm = (attempt < wanted * 32u) ? 950.0 : 600.0;
            const auto isTooClose = [&](const Double3& center) noexcept
            {
                return GeodesicKm(candidate, center, mesh.RadiusKm) < minSeparationKm;
            };

            if (std::ranges::none_of(centers, isTooClose))
            {
                centers.push_back(candidate);
            }
        }

        return centers;
    }

    // The ocean cells at least 300 km from land, or 180 km where an ocean is too narrow for that
    std::vector<uint32_t> FindDeepOcean(const SphereMeshData& mesh, const SphereSceneData& scene)
    {
        std::vector<uint32_t> landCells;

        for (size_t i = 0; i < scene.T0.size(); ++i)
        {
            if (scene.T0[i] > 0.0f)
            {
                landCells.push_back(static_cast<uint32_t>(i));
            }
        }

        const std::vector<double> landDistanceKm = DistanceFromCellsKm(mesh, landCells, 1400.0);
        std::vector<uint32_t> cells;

        for (const double minDistanceKm : { 300.0, 180.0 })
        {
            for (size_t i = 0; i < landDistanceKm.size(); ++i)
            {
                if (landDistanceKm[i] >= minDistanceKm)
                {
                    cells.push_back(static_cast<uint32_t>(i));
                }
            }

            if (!cells.empty())
            {
                break;
            }
        }

        return cells;
    }

    NearestSeeds FindNearestSeeds(const Double3& dir, std::span<const Double3> seeds) noexcept
    {
        NearestSeeds nearest{ .First = 0, .Second = 0, .FirstRad = 4.0, .SecondRad = 4.0 };

        for (size_t s = 0; s < seeds.size(); ++s)
        {
            const double angle = std::acos(std::clamp(dir.Dot(seeds[s]), -1.0, 1.0));

            if (angle < nearest.FirstRad)
            {
                nearest = { .First = s,
                            .Second = nearest.First,
                            .FirstRad = angle,
                            .SecondRad = nearest.FirstRad };
            }
            else if (angle < nearest.SecondRad)
            {
                nearest.Second = s;
                nearest.SecondRad = angle;
            }
        }

        return nearest;
    }

    // One unwarped octave, stiff where it is above its middle
    double RoundCratonTrait(const Double3& dir, const TraitFieldSpec& spec, uint32_t noise_seed) noexcept
    {
        const double craton = Fbm3D(dir * spec.CratonFreq, noise_seed + 1111u, 1);
        return std::tanh(8.0 * (craton - 0.5));
    }

    double Smoothstep01(double x) noexcept
    {
        return x * x * (3.0 - (2.0 * x));
    }

    double WeakenByBelt(double craton_trait, double belt) noexcept
    {
        return craton_trait + ((k_BeltTrait - craton_trait) * belt);
    }

    void SetTrait(SphereSceneData& scene, uint32_t cell, double trait) noexcept
    {
        scene.Trait0[cell] = static_cast<float>(static_cast<double>(scene.T0[cell]) * trait);
    }
}

}
