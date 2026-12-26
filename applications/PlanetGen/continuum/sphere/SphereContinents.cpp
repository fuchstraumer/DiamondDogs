#include "SphereContinents.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include "SphereTypes.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
    constexpr uint64_t k_VoronoiSeedSalt = 0x766f726f6e6f69ull;
    constexpr uint64_t k_CratonExtraSalt = 0x637261746f6e7332ull;

    struct VoronoiCratons
    {
        std::vector<Double3> Seeds;
        std::vector<double> Traits;
        std::vector<double> OutlineScores;
        std::vector<double> ThickOffsetNorm;
        uint64_t EdgeBaseState{ 0ull };
    };

    struct LandField
    {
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

    Double3 WarpDirection(const Double3& dir,
                          uint32_t noise_seed,
                          double warp_freq,
                          double warp_amp) noexcept;
    VoronoiCratons BuildVoronoiCratons(uint32_t noise_seed, const TraitFieldSpec& spec);
    std::vector<uint32_t> FindOceanCells(std::span<const double> score, double land_fraction);
    std::vector<double> DistanceFromCellsKm(const SphereMeshData& mesh,
                                            std::span<const uint32_t> cells,
                                            double reach_km);
    void SeedVoronoiTraits(const LandField& land,
                           const VoronoiCratons& cratons,
                           const TraitFieldSpec& spec,
                           SphereSceneData& scene);
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
                      int32_t terrane_count,
                      SphereSceneData& scene);
    std::vector<Double3> PlaceTerranes(const SphereMeshData& mesh,
                                       std::span<const uint32_t> deep_ocean,
                                       size_t wanted,
                                       uint64_t& rng);
    std::vector<uint32_t> FindDeepOcean(const SphereMeshData& mesh, const SphereSceneData& scene);
    NearestSeeds FindNearestSeeds(const Double3& dir, std::span<const Double3> seeds) noexcept;
    double Smoothstep01(double x) noexcept;
    double WeakenByBelt(double craton_trait, double belt, double belt_trait) noexcept;
    void SeedNoiseContinentsInternal(const SphereMeshData& mesh,
                                     uint32_t seed,
                                     double land_fraction,
                                     double craton_interior_km,
                                     int32_t terrane_count,
                                     const ContinentShapeSpec& continent_shape,
                                     const TraitFieldSpec& trait_field,
                                     SphereSceneData& scene,
                                     std::vector<int32_t>* out_craton_id);
    StartPreviewMetrics ComputeStartMetrics(const SphereMeshData& mesh, const SphereSceneData& scene) noexcept;
    void SetTrait(SphereSceneData& scene, uint32_t cell, double trait) noexcept;
}

void SeedNoiseContinents(const SphereMeshData& mesh,
                         uint32_t seed,
                         double land_fraction,
                         double craton_interior_km,
                         int32_t terrane_count,
                         const ContinentShapeSpec& continent_shape,
                         const TraitFieldSpec& trait_field,
                         SphereSceneData& scene)
{
    SeedNoiseContinentsInternal(mesh,
                                seed,
                                land_fraction,
                                craton_interior_km,
                                terrane_count,
                                continent_shape,
                                trait_field,
                                scene,
                                nullptr);
}

StartPreviewMetrics SeedNoiseContinentsPreview(const SphereMeshData& mesh,
                                               uint32_t seed,
                                               double land_fraction,
                                               double craton_interior_km,
                                               int32_t terrane_count,
                                               const ContinentShapeSpec& continent_shape,
                                               const TraitFieldSpec& trait_field,
                                               SphereSceneData& scene,
                                               std::vector<int32_t>& out_craton_id)
{
    const size_t cellCount = mesh.CellDirs.size();
    scene.T0.assign(cellCount, 0.0f);
    scene.Trait0.assign(cellCount, 0.0f);
    scene.Lip0.assign(cellCount, 0.0f);
    SeedNoiseContinentsInternal(mesh,
                                seed,
                                land_fraction,
                                craton_interior_km,
                                terrane_count,
                                continent_shape,
                                trait_field,
                                scene,
                                &out_craton_id);
    return ComputeStartMetrics(mesh, scene);
}

namespace
{
    void SeedNoiseContinentsInternal(const SphereMeshData& mesh,
                                     uint32_t seed,
                                     double land_fraction,
                                     double craton_interior_km,
                                     int32_t terrane_count,
                                     const ContinentShapeSpec& continent_shape,
                                     const TraitFieldSpec& trait_field,
                                     SphereSceneData& scene,
                                     std::vector<int32_t>* out_craton_id)
    {
        const size_t cellCount = mesh.CellDirs.size();
        const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(seed) & 0xffffffffu);
        std::vector<Double3> warpedDirs(cellCount);
        std::vector<double> score(cellCount);

        // Continent score: domain-warped macro fBm plus unwarped detail.
        for (size_t i = 0; i < cellCount; ++i)
        {
            const Double3 r = mesh.CellDirs[i];
            warpedDirs[i] = WarpDirection(r, noiseSeed, continent_shape.WarpFreq, continent_shape.WarpAmp);
            const double macro = Fbm3D(warpedDirs[i] * continent_shape.MacroFreq,
                                       noiseSeed + 707u,
                                       k_NoiseMacroOctaves,
                                       continent_shape.NoiseGain);
            const double detail = Fbm3D(r * continent_shape.DetailFreq,
                                        noiseSeed + 808u,
                                        k_NoiseDetailOctaves,
                                        continent_shape.NoiseGain);
            score[i] = (continent_shape.MacroWeight * macro) + ((1.0 - continent_shape.MacroWeight) * detail);
        }

        const VoronoiCratons cratons = BuildVoronoiCratons(noiseSeed, trait_field);
        const double outlineMix = std::clamp(continent_shape.CratonOutlineMix, 0.0, 1.0);
        const double thickSpreadKm = std::max(continent_shape.CratonThickSpreadKm, 0.0);
        const bool needAllCratons = (outlineMix > 0.0 || thickSpreadKm > 0.0 || out_craton_id != nullptr);
        std::vector<size_t> cellCraton;

        if (needAllCratons)
        {
            cellCraton.resize(cellCount);

            for (size_t i = 0; i < cellCount; ++i)
            {
                const NearestSeeds nearest = FindNearestSeeds(warpedDirs[i], cratons.Seeds);
                cellCraton[i] = nearest.First;

                if (outlineMix > 0.0)
                {
                    score[i] = ((1.0 - outlineMix) * score[i]) + (outlineMix * cratons.OutlineScores[nearest.First]);
                }
            }
        }

        const std::vector<double> coastKm = DistanceFromCellsKm(mesh,
                                                                FindOceanCells(score, land_fraction),
                                                                std::numeric_limits<double>::infinity());
        const double rampKm = std::max(continent_shape.CoastRampKm, 1.0);
        std::vector<uint32_t> landCells;

        if (out_craton_id != nullptr)
        {
            out_craton_id->assign(cellCount, -1);
        }

        for (size_t i = 0; i < cellCount; ++i)
        {
            double interiorKm = craton_interior_km;

            if (thickSpreadKm > 0.0)
            {
                interiorKm = std::max(k_EpsKm + 1.0,
                                      craton_interior_km + (thickSpreadKm * cratons.ThickOffsetNorm[cellCraton[i]]));
            }

            const double thicknessKm = interiorKm * std::clamp(coastKm[i] / rampKm, 0.0, 1.0);
            scene.T0[i] = static_cast<float>(thicknessKm);

            if (thicknessKm > 0.0)
            {
                landCells.push_back(static_cast<uint32_t>(i));

                if (out_craton_id != nullptr)
                {
                    (*out_craton_id)[i] = static_cast<int32_t>(cellCraton[i]);
                }
            }
        }

        const LandField land
        {
            .WarpedDirs = warpedDirs,
            .LandCells = landCells,
            .NoiseSeed = noiseSeed,
            .RadiusKm = mesh.RadiusKm,
        };

        SeedVoronoiTraits(land, cratons, trait_field, scene);

        if (terrane_count > 0)
        {
            SeedTerranes(mesh, seed, noiseSeed, terrane_count, scene);
        }
    }

    StartPreviewMetrics ComputeStartMetrics(const SphereMeshData& mesh, const SphereSceneData& scene) noexcept
    {
        StartPreviewMetrics m{};
        const size_t cellCount = scene.T0.size();

        if (cellCount == 0u)
        {
            return m;
        }

        size_t landCount = 0u;
        size_t mobileCount = 0u;
        double minThick = std::numeric_limits<double>::max();
        double maxThick = 0.0;
        double sumThick = 0.0;

        for (size_t i = 0; i < cellCount; ++i)
        {
            const double thick = static_cast<double>(scene.T0[i]);

            if (thick > k_EpsKm)
            {
                ++landCount;
                minThick = std::min(minThick, thick);
                maxThick = std::max(maxThick, thick);
                sumThick += thick;

                if (static_cast<double>(scene.Trait0[i]) < 0.0)
                {
                    ++mobileCount;
                }
            }
        }

        if (landCount == 0u)
        {
            return m;
        }

        double coastLenKm = 0.0;

        for (int32_t e = 0; e < mesh.EdgeCount; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const uint32_t a = mesh.EdgeCells[eIdx * 2u];
            const uint32_t b = mesh.EdgeCells[(eIdx * 2u) + 1u];
            const bool landA = static_cast<double>(scene.T0[a]) > k_EpsKm;
            const bool landB = static_cast<double>(scene.T0[b]) > k_EpsKm;

            if (landA != landB)
            {
                coastLenKm += static_cast<double>(mesh.EdgeNormalLen[(eIdx * 4u) + 3u]);
            }
        }

        const double landAreaKm2 = static_cast<double>(landCount) * mesh.CellAreaKm2;
        m.LandFraction = static_cast<double>(landCount) / static_cast<double>(cellCount);
        m.CoastRoughness = (landAreaKm2 > 0.0) ? (coastLenKm / std::sqrt(landAreaKm2)) : 0.0;
        m.MinLandThickKm = minThick;
        m.MaxLandThickKm = maxThick;
        m.MeanLandThickKm = sumThick / static_cast<double>(landCount);
        m.MobileLandFraction = static_cast<double>(mobileCount) / static_cast<double>(landCount);
        return m;
    }
    Double3 WarpDirection(const Double3& dir,
                          uint32_t noise_seed,
                          double warp_freq,
                          double warp_amp) noexcept
    {
        const Double3 p = dir * warp_freq;
        const Double3 warp
        {
            Fbm3D(p + Double3{ 3.1, -1.7, 0.5 }, noise_seed + 101u, k_NoiseWarpOctaves) - 0.5,
            Fbm3D(p + Double3{ -4.3, 2.9, -1.2 }, noise_seed + 202u, k_NoiseWarpOctaves) - 0.5,
            Fbm3D(p + Double3{ 1.4, 3.7, 2.3 }, noise_seed + 303u, k_NoiseWarpOctaves) - 0.5,
        };
        return NormalizedOrPole(dir + warp * warp_amp);
    }

    VoronoiCratons BuildVoronoiCratons(uint32_t noise_seed, const TraitFieldSpec& spec)
    {
        uint64_t state = MixSeed64(static_cast<uint64_t>(noise_seed) ^ k_VoronoiSeedSalt);
        const size_t seedCount = static_cast<size_t>(std::max(spec.VoronoiCount, 1));
        VoronoiCratons cratons{};
        cratons.Seeds.resize(seedCount);
        cratons.Traits.resize(seedCount);
        cratons.OutlineScores.resize(seedCount);
        cratons.ThickOffsetNorm.resize(seedCount);

        for (size_t s = 0; s < seedCount; ++s)
        {
            cratons.Seeds[s] = SeedDirection(state);
            const bool mobile = SeedUniform(state) < spec.VoronoiMobileShare;
            cratons.Traits[s] =
                mobile ? (-0.35 + (0.2 * SeedUniform(state))) : (0.55 + (0.4 * SeedUniform(state)));
        }

        cratons.EdgeBaseState = state;

        // Salted stream for per-craton outline and thickness offsets so default seeds/traits stay bit-identical.
        uint64_t extraState = MixSeed64(state ^ k_CratonExtraSalt);

        for (size_t s = 0; s < seedCount; ++s)
        {
            cratons.OutlineScores[s] = SeedUniform(extraState);
            cratons.ThickOffsetNorm[s] = (2.0 * SeedUniform(extraState)) - 1.0;
        }

        return cratons;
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

    // Convex cratons: the cells of a spherical Voronoi diagram on noise-warped positions. Weak belts run
    // along the cell edges with a set half-width, so no belt is thinner than that and the belts form a
    // connected network (sutures between cratons). Each craton has its own stiffness; a few are weak mobile
    // blocks.
    void SeedVoronoiTraits(const LandField& land,
                           const VoronoiCratons& cratons,
                           const TraitFieldSpec& spec,
                           SphereSceneData& scene)
    {
        for (const uint32_t cell : land.LandCells)
        {
            const Double3 w = land.WarpedDirs[cell];
            const NearestSeeds nearest = FindNearestSeeds(w, cratons.Seeds);

            // Each edge (seed pair) has its own belt: present or not, and its own width.
            const uint64_t pairLo = static_cast<uint64_t>(std::min(nearest.First, nearest.Second));
            const uint64_t pairHi = static_cast<uint64_t>(std::max(nearest.First, nearest.Second));
            uint64_t edgeState =
                MixSeed64(cratons.EdgeBaseState ^ (pairLo * 0x9e3779b97f4a7c15ull) ^ (pairHi << 32u));
            const bool hasBelt = SeedUniform(edgeState) < spec.VoronoiBeltShare;
            const double edgeWidth =
                std::exp2(spec.VoronoiBeltSpread * ((2.0 * SeedUniform(edgeState)) - 1.0));

            // Distance to the bisector between the two nearest seeds, about half the angle difference.
            const double edgeKm = 0.5 * (nearest.SecondRad - nearest.FirstRad) * land.RadiusKm;
            const double widthJitter = 0.7 + (0.6 * Fbm3D(w * k_NoiseBeltFreq, land.NoiseSeed + 2222u, 2));
            const double x =
                std::clamp(1.0 - (edgeKm / (spec.VoronoiBeltKm * edgeWidth * widthJitter)), 0.0, 1.0);
            SetTrait(scene,
                     cell,
                     WeakenByBelt(cratons.Traits[nearest.First], hasBelt ? Smoothstep01(x) : 0.0, spec.BeltTrait));
        }
    }

    // Siletzia-style buoyant oceanic plateaus in the deep ocean basins
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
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
                    scene.Trait0[i] = static_cast<float>(thicknessKm * 0.55);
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

    double Smoothstep01(double x) noexcept
    {
        return x * x * (3.0 - (2.0 * x));
    }

    double WeakenByBelt(double craton_trait, double belt, double belt_trait) noexcept
    {
        return craton_trait + ((belt_trait - craton_trait) * belt);
    }

    void SetTrait(SphereSceneData& scene, uint32_t cell, double trait) noexcept
    {
        scene.Trait0[cell] = static_cast<float>(static_cast<double>(scene.T0[cell]) * trait);
    }
}

}
