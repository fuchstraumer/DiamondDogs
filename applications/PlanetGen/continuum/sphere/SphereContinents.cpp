#include "SphereContinents.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/Batch.hpp"
#include "math/MathDouble.hpp"
#include "threading/CpuTopology.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <queue>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    constexpr uint64_t k_VoronoiSeedSalt = 0x766f726f6e6f69ull;
    constexpr uint64_t k_CratonExtraSalt = 0x637261746f6e7332ull;
    constexpr uint64_t k_TerraneSalt = 0x7465727261ull;
    // Bends of the terrane borders: about 1000 km long, and up to 400 km to a side
    constexpr double k_TerraneWarpFreq = 6.0;
    constexpr double k_TerraneWarpAmp = 0.25;
    constexpr size_t k_MaxTerraneBlocks = 1024u;
    // Outline of an ocean plateau: a stretched patch, its border bent in waves of about 500 km, up to 200 km to a side
    constexpr double k_PlateauWarpFreq = 12.0;
    constexpr double k_PlateauWarpAmp = 0.1;
    constexpr double k_PlateauMostStretch = 3.5;
    constexpr double k_PlateauReachKm = 1200.0;
    // Pieces of crust that are one terrane: a belt between two cratons, or a plateau in the ocean
    constexpr uint32_t k_BeltPiece = k_WholePieceBit;
    constexpr uint32_t k_PlateauPiece = k_WholePieceBit | 0x40000000u;
    constexpr uint32_t k_MaxCratons = 1024u;

    struct VoronoiCratons
    {
        std::vector<Double3> Seeds;
        std::vector<double> SeedX;
        std::vector<double> SeedY;
        std::vector<double> SeedZ;
        std::vector<double> Traits;
        std::vector<double> OutlineScores;
        std::vector<double> MaficShares;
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
    std::vector<double> FindBeltStrength(const LandField& land, const TraitFieldSpec& spec);
    void SeedVoronoiTraits(const LandField& land,
                           const VoronoiCratons& cratons,
                           const TraitFieldSpec& spec,
                           std::span<uint32_t> out_piece,
                           SphereSceneData& scene);
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
                      int32_t terrane_count,
                      std::span<uint32_t> out_piece,
                      SphereSceneData& scene);
    Double3 TangentAt(const Double3& dir, double angle) noexcept;
    std::vector<Double3> PlaceTerranes(const SphereMeshData& mesh,
                                       std::span<const uint32_t> deep_ocean,
                                       size_t wanted,
                                       uint64_t& rng);
    std::vector<uint32_t> FindDeepOcean(const SphereMeshData& mesh, const SphereSceneData& scene);
    NearestSeeds FindNearestSeeds(const Double3& dir, const VoronoiCratons& cratons) noexcept;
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
    [[nodiscard]] std::span<const uint32_t> GetPerformanceCoreIds() noexcept;

    template <class Fn>
    void ParallelForRange(size_t count, Fn&& fn)
    {
        constexpr size_t k_ParallelThreshold = 16384u;
        const std::span<const uint32_t> pCores = GetPerformanceCoreIds();
        const size_t workerCount = std::clamp(pCores.size(), size_t{ 1u }, size_t{ 16u });

        if (count < k_ParallelThreshold || workerCount <= 1u)
        {
            fn(size_t{ 0u }, count);
            return;
        }

        const size_t chunk = (count + workerCount - 1u) / workerCount;
        std::vector<std::jthread> workers;
        workers.reserve(workerCount - 1u);

        for (size_t t = 1u; t < workerCount; ++t)
        {
            const size_t begin = t * chunk;

            if (begin >= count)
            {
                break;
            }

            const size_t end = std::min(begin + chunk, count);
            const uint32_t coreId = pCores[t];
            const auto runSlice = [&fn, begin, end, coreId]()
            {
                const foundation::threading::ScopedThreadPin pin(coreId);
                fn(begin, end);
            };
            workers.emplace_back(runSlice);
        }

        const foundation::threading::ScopedThreadPin mainPin(pCores[0u]);
        fn(size_t{ 0u }, std::min(chunk, count));
    }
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
    scene.Mafic0.assign(cellCount, 0.0f);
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

void SeedTerraneIds(const SphereMeshData& mesh,
                    uint32_t seed,
                    std::span<const uint32_t> piece_of_cell,
                    SphereSceneData& scene)
{
    const double sphereKm2 = 4.0 * std::numbers::pi * mesh.RadiusKm * mesh.RadiusKm;
    const double wanted = std::round(sphereKm2 / (k_TerraneWidthKm * k_TerraneWidthKm));
    const size_t blockCount = static_cast<size_t>(std::clamp(wanted, 1.0, static_cast<double>(k_MaxTerraneBlocks)));
    const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(static_cast<uint64_t>(seed) ^ k_TerraneSalt));
    uint64_t state = MixSeed64(static_cast<uint64_t>(noiseSeed) ^ k_TerraneSalt);
    VoronoiCratons blocks{};
    std::vector<uint32_t> pieceOfBlock(blockCount);

    for (size_t b = 0; b < blockCount; ++b)
    {
        const Double3 dir = SeedDirection(state);
        blocks.Seeds.push_back(dir);
        blocks.SeedX.push_back(dir.x);
        blocks.SeedY.push_back(dir.y);
        blocks.SeedZ.push_back(dir.z);
        pieceOfBlock[b] = piece_of_cell[geo::HealpixNestedIndex(dir, mesh.Order)];
    }

    // Belts, plateaus, and cratons without a block of their own: one id for each, after the ids of the blocks
    std::vector<uint32_t> wholePieces;

    for (const uint32_t piece : piece_of_cell)
    {
        if (piece != 0u && (wholePieces.empty() || wholePieces.back() != piece)
            && ((piece & k_WholePieceBit) != 0u || std::ranges::find(pieceOfBlock, piece) == pieceOfBlock.end()))
        {
            wholePieces.push_back(piece);
        }
    }

    std::ranges::sort(wholePieces);
    const auto repeats = std::ranges::unique(wholePieces);
    wholePieces.erase(repeats.begin(), repeats.end());
    scene.TerraneSeed.assign(piece_of_cell.size(), 0u);

    const auto nameSlice = [&](size_t begin, size_t end)
    {
        for (size_t i = begin; i < end; ++i)
        {
            const Double3 bent = WarpDirection(mesh.CellDirs[i], noiseSeed, k_TerraneWarpFreq, k_TerraneWarpAmp);
            const size_t province = FindNearestSeeds(bent, blocks).First;
            const uint32_t piece = piece_of_cell[i];
            size_t block = province;

            // A terrane does not cross the border of its craton: the nearest block of the same craton
            if (piece != 0u && pieceOfBlock[province] != piece)
            {
                const auto whole = std::ranges::lower_bound(wholePieces, piece);

                if (whole != wholePieces.end() && *whole == piece)
                {
                    block = blockCount + static_cast<size_t>(whole - wholePieces.begin());
                }
                else
                {
                    double nearestDot = -2.0;

                    for (size_t b = 0; b < blockCount; ++b)
                    {
                        const double dot = bent.Dot(blocks.Seeds[b]);

                        if (pieceOfBlock[b] == piece && dot > nearestDot)
                        {
                            nearestDot = dot;
                            block = b;
                        }
                    }
                }
            }

            const uint32_t terrane = std::min(static_cast<uint32_t>(block) + 1u, k_FirstEventTerrane - 1u);
            scene.TerraneSeed[i] = terrane | (static_cast<uint32_t>(province) << 16u);
        }
    };
    ParallelForRange(piece_of_cell.size(), nameSlice);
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
        const auto computeScoreSlice = [&](size_t begin, size_t end)
        {
            for (size_t i = begin; i < end; ++i)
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
        };
        ParallelForRange(cellCount, computeScoreSlice);

        const VoronoiCratons cratons = BuildVoronoiCratons(noiseSeed, trait_field);
        const double outlineMix = std::clamp(continent_shape.CratonOutlineMix, 0.0, 1.0);
        const double isolation = std::clamp(continent_shape.CratonIsolation, 0.0, 1.0);
        const double thickSpreadKm = std::max(continent_shape.CratonThickSpreadKm, 0.0);
        const bool needAllCratons =
            (outlineMix > 0.0 || isolation > 0.0 || thickSpreadKm > 0.0 || out_craton_id != nullptr);
        std::vector<size_t> cellCraton;

        if (needAllCratons)
        {
            cellCraton.resize(cellCount);
            const double channelKm = std::max(trait_field.VoronoiBeltKm * 0.75, 180.0);
            const auto assignCratonSlice = [&](size_t begin, size_t end)
            {
                for (size_t i = begin; i < end; ++i)
                {
                    const NearestSeeds nearest = FindNearestSeeds(warpedDirs[i], cratons);
                    cellCraton[i] = nearest.First;

                    if (outlineMix > 0.0)
                    {
                        score[i] = ((1.0 - outlineMix) * score[i]) + (outlineMix * cratons.OutlineScores[nearest.First]);
                    }

                    if (isolation > 0.0)
                    {
                        const double edgeKm = 0.5 * (nearest.SecondRad - nearest.FirstRad) * mesh.RadiusKm;
                        const double t = Smoothstep01(std::clamp(edgeKm / channelKm, 0.0, 1.0));
                        score[i] -= isolation * 0.65 * (1.0 - t);
                    }
                }
            };
            ParallelForRange(cellCount, assignCratonSlice);
        }

        const double rampKm = std::max(continent_shape.CoastRampKm, 1.0);
        const std::vector<double> coastKm = DistanceFromCellsKm(mesh,
                                                                FindOceanCells(score, land_fraction),
                                                                rampKm);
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

        std::vector<uint32_t> pieceOfCell(cellCount, 0u);
        SeedVoronoiTraits(land, cratons, trait_field, pieceOfCell, scene);

        if (terrane_count > 0)
        {
            SeedTerranes(mesh, seed, noiseSeed, terrane_count, pieceOfCell, scene);
        }

        // The editor's preview draws no terranes
        if (out_craton_id == nullptr)
        {
            SeedTerraneIds(mesh, seed, pieceOfCell, scene);
        }
    }

    StartPreviewMetrics ComputeStartMetrics(const SphereMeshData& mesh, const SphereSceneData& scene) noexcept
    {
        StartPreviewMetrics m{};
        const int32_t cellCount = static_cast<int32_t>(scene.T0.size());

        if (cellCount == 0)
        {
            return m;
        }

        using FloatBatch = math::Batch<float, math::k_FloatLanes>;
        using FloatMask = math::BatchMask<math::k_FloatLanes>;

        constexpr int32_t k_Lanes = math::k_FloatLanes;
        const float epsF = static_cast<float>(k_EpsKm);
        const FloatBatch epsVec = FloatBatch::Replicate(epsF);
        const FloatBatch zeroVec = FloatBatch::Zero();
        const FloatBatch maxSentinel = FloatBatch::Replicate(std::numeric_limits<float>::max());

        int32_t landCount = 0;
        int32_t mobileCount = 0;
        FloatBatch minVec = maxSentinel;
        FloatBatch maxVec = zeroVec;
        FloatBatch sumVec = zeroVec;
        int32_t i = 0;

        for (; i + k_Lanes <= cellCount; i += k_Lanes)
        {
            const FloatBatch thick = FloatBatch::Load(scene.T0.data() + i);
            const FloatBatch trait = FloatBatch::Load(scene.Trait0.data() + i);
            const FloatMask isLand = thick.CompareGreater(epsVec);
            const uint32_t landBits = isLand.LaneBits();

            if (landBits != 0u)
            {
                landCount += std::popcount(landBits);
                const FloatMask isMobile = isLand & trait.CompareLess(zeroVec);
                mobileCount += std::popcount(isMobile.LaneBits());
                minVec = minVec.Min(math::Select(isLand, maxSentinel, thick));
                maxVec = maxVec.Max(math::Select(isLand, zeroVec, thick));
                sumVec = sumVec + math::Select(isLand, zeroVec, thick);
            }
        }

        double minThick = static_cast<double>(minVec.HorizontalMin());
        double maxThick = static_cast<double>(maxVec.HorizontalMax());
        double sumThick = static_cast<double>(sumVec.HorizontalSum());

        for (; i < cellCount; ++i)
        {
            const double thick = static_cast<double>(scene.T0[static_cast<size_t>(i)]);

            if (thick > k_EpsKm)
            {
                ++landCount;
                minThick = std::min(minThick, thick);
                maxThick = std::max(maxThick, thick);
                sumThick += thick;

                if (static_cast<double>(scene.Trait0[static_cast<size_t>(i)]) < 0.0)
                {
                    ++mobileCount;
                }
            }
        }

        if (landCount == 0)
        {
            return m;
        }

        double coastLenKm = 0.0;

        for (int32_t e = 0; e < mesh.EdgeCount; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const uint32_t a = mesh.EdgeCells[eIdx * 2u];
            const uint32_t b = mesh.EdgeCells[(eIdx * 2u) + 1u];
            const bool landA = scene.T0[a] > epsF;
            const bool landB = scene.T0[b] > epsF;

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
        cratons.SeedX.resize(seedCount);
        cratons.SeedY.resize(seedCount);
        cratons.SeedZ.resize(seedCount);
        cratons.Traits.resize(seedCount);
        cratons.OutlineScores.resize(seedCount);
        cratons.MaficShares.resize(seedCount);
        cratons.ThickOffsetNorm.resize(seedCount);

        for (size_t s = 0; s < seedCount; ++s)
        {
            const Double3 dir = SeedDirection(state);
            cratons.Seeds[s] = dir;
            cratons.SeedX[s] = dir.x;
            cratons.SeedY[s] = dir.y;
            cratons.SeedZ[s] = dir.z;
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

        for (size_t s = 0; s < seedCount; ++s)
        {
            cratons.MaficShares[s] = k_MeanMaficShare * (1.0 + (spec.ProvinceSpread * ((2.0 * SeedUniform(extraState)) - 1.0)));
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

    // One value per land cell: 1 where a belt is soft, 0 where its two cratons are welded. Empty without gaps
    std::vector<double> FindBeltStrength(const LandField& land, const TraitFieldSpec& spec)
    {
        std::vector<double> strength;

        if (spec.VoronoiBeltGaps <= 0.0 || land.LandCells.empty())
        {
            return strength;
        }

        strength.resize(land.LandCells.size());
        const double cratonWidthRad = std::sqrt(4.0 * std::numbers::pi / std::max(spec.VoronoiCount, 1));
        const double freq = k_BeltGapsPerCraton / cratonWidthRad;
        const auto noiseSlice = [&](size_t begin, size_t end)
        {
            for (size_t idx = begin; idx < end; ++idx)
            {
                strength[idx] = Fbm3D(land.WarpedDirs[land.LandCells[idx]] * freq, land.NoiseSeed + 3131u, 2);
            }
        };
        ParallelForRange(strength.size(), noiseSlice);

        std::vector<double> ranked = strength;
        const size_t gapCount = static_cast<size_t>(spec.VoronoiBeltGaps * static_cast<double>(ranked.size()));
        const auto gapEnd = ranked.begin() + static_cast<std::ptrdiff_t>(std::min(gapCount, ranked.size() - 1u));
        std::ranges::nth_element(ranked, gapEnd);
        const double gapEdge = *gapEnd;

        for (double& value : strength)
        {
            value = Smoothstep01(std::clamp(((value - gapEdge) / k_BeltGapRamp) + 0.5, 0.0, 1.0));
        }

        return strength;
    }

    // Convex cratons: the cells of a spherical Voronoi diagram on noise-warped positions. Weak belts run
    // along the cell edges with a set half-width, so no belt is thinner than that and the belts form a
    // connected network (sutures between cratons). Each craton has its own stiffness; a few are weak mobile
    // blocks.
    void SeedVoronoiTraits(const LandField& land,
                           const VoronoiCratons& cratons,
                           const TraitFieldSpec& spec,
                           std::span<uint32_t> out_piece,
                           SphereSceneData& scene)
    {
        const std::vector<double> beltStrength = FindBeltStrength(land, spec);
        const auto traitSlice = [&](size_t begin, size_t end)
        {
            for (size_t idx = begin; idx < end; ++idx)
            {
                const uint32_t cell = land.LandCells[idx];
                const Double3 w = land.WarpedDirs[cell];
                const NearestSeeds nearest = FindNearestSeeds(w, cratons);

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
                const double strength = beltStrength.empty() ? 1.0 : beltStrength[idx];
                const double belt = hasBelt ? strength * Smoothstep01(x) : 0.0;

                // Provinces meet in the middle at a border without a belt. A belt is arc rock, which is average crust.
                const double own = 0.5 + (0.5 * std::clamp(edgeKm / k_ProvinceBlendKm, 0.0, 1.0));
                const double craton = std::lerp(cratons.MaficShares[nearest.Second], cratons.MaficShares[nearest.First], own);
                const double mafic = std::lerp(craton, k_MeanMaficShare, belt);
                scene.Mafic0[cell] = static_cast<float>(static_cast<double>(scene.T0[cell]) * mafic);
                SetTrait(scene, cell, WeakenByBelt(cratons.Traits[nearest.First], belt, spec.BeltTrait));
                out_piece[cell] = (belt > 0.5)
                    ? (k_BeltPiece | static_cast<uint32_t>((pairLo * k_MaxCratons) + pairHi))
                    : static_cast<uint32_t>(nearest.First + 1u);
            }
        };
        ParallelForRange(land.LandCells.size(), traitSlice);
    }

    // Siletzia-style buoyant oceanic plateaus in the deep ocean basins
    void SeedTerranes(const SphereMeshData& mesh,
                      uint32_t seed,
                      uint32_t noise_seed,
                      int32_t terrane_count,
                      std::span<uint32_t> out_piece,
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
            const double stretch = std::pow(k_PlateauMostStretch, SeedUniform(rng));
            const Double3 along = TangentAt(centers[k], 2.0 * std::numbers::pi * SeedUniform(rng));
            const Double3 across = centers[k].Cross(along);
            // The stretch keeps the area
            const double halfLengthKm = radiusKm * std::sqrt(stretch);
            const double halfWidthKm = radiusKm / std::sqrt(stretch);
            const uint32_t shapeSeed = noise_seed + 1500u + (static_cast<uint32_t>(k) * 37u);

            for (size_t i = 0; i < mesh.CellDirs.size(); ++i)
            {
                if (scene.T0[i] > 0.0f)
                {
                    continue;
                }

                const Double3 r = mesh.CellDirs[i];

                if (GeodesicKm(r, centers[k], mesh.RadiusKm) >= k_PlateauReachKm)
                {
                    continue;
                }

                const Double3 bent = WarpDirection(r, shapeSeed, k_PlateauWarpFreq, k_PlateauWarpAmp);
                const double u = std::hypot(bent.Dot(along) * mesh.RadiusKm / halfLengthKm,
                                            bent.Dot(across) * mesh.RadiusKm / halfWidthKm);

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
                    scene.Mafic0[i] = scene.T0[i];
                    scene.Lip0[i] = static_cast<float>(thicknessKm * 0.85);
                    out_piece[i] = k_PlateauPiece | static_cast<uint32_t>(k);
                }
            }
        }
    }

    Double3 TangentAt(const Double3& dir, double angle) noexcept
    {
        const Double3 pole = (std::abs(dir.z) < 0.9) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
        const Double3 east = NormalizedOrPole(pole.Cross(dir));
        return (east * std::cos(angle)) + (dir.Cross(east) * std::sin(angle));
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

    NearestSeeds FindNearestSeeds(const Double3& dir, const VoronoiCratons& cratons) noexcept
    {
        const size_t seedCount = cratons.SeedX.size();
        size_t first = 0u;
        size_t second = 0u;
        double firstDot = -2.0;
        double secondDot = -2.0;

        const math::DoubleVector dx{ dir.x };
        const math::DoubleVector dy{ dir.y };
        const math::DoubleVector dz{ dir.z };
        size_t s = 0u;

        // Larger dot product equals smaller geodesic angle on the unit sphere; defer acos to the final pair.
        for (; s + 4u <= seedCount; s += 4u)
        {
            const math::DoubleVector sx = math::DoubleVector::Load(cratons.SeedX.data() + s);
            const math::DoubleVector sy = math::DoubleVector::Load(cratons.SeedY.data() + s);
            const math::DoubleVector sz = math::DoubleVector::Load(cratons.SeedZ.data() + s);
            const math::DoubleVector dots = (dx * sx) + (dy * sy) + (dz * sz);
            const uint32_t beatSecond = dots.CompareGreater(math::DoubleVector{ secondDot }).LaneBits();

            if (beatSecond != 0u)
            {
                math::Double4 vals{};
                dots.Store(vals);

                for (size_t lane = 0u; lane < 4u; ++lane)
                {
                    const double d = vals[lane];

                    if (d > firstDot)
                    {
                        second = first;
                        secondDot = firstDot;
                        first = s + lane;
                        firstDot = d;
                    }
                    else if (d > secondDot)
                    {
                        second = s + lane;
                        secondDot = d;
                    }
                }
            }
        }

        for (; s < seedCount; ++s)
        {
            const double d = (dir.x * cratons.SeedX[s]) + (dir.y * cratons.SeedY[s]) + (dir.z * cratons.SeedZ[s]);

            if (d > firstDot)
            {
                second = first;
                secondDot = firstDot;
                first = s;
                firstDot = d;
            }
            else if (d > secondDot)
            {
                second = s;
                secondDot = d;
            }
        }

        return NearestSeeds
        {
            .First = first,
            .Second = second,
            .FirstRad = (firstDot >= -1.0) ? std::acos(std::clamp(firstDot, -1.0, 1.0)) : 4.0,
            .SecondRad = (secondDot >= -1.0) ? std::acos(std::clamp(secondDot, -1.0, 1.0)) : 4.0,
        };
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

    std::span<const uint32_t> GetPerformanceCoreIds() noexcept
    {
        static const foundation::threading::CpuTopology s_Topology =
            foundation::threading::CpuTopology::Query(foundation::threading::CpuTopology::PhysicalCoresOnly::True);
        const std::span<const uint32_t> pCores = s_Topology.PerformanceCores();
        return !pCores.empty() ? pCores : s_Topology.AllCores();
    }
}

}
