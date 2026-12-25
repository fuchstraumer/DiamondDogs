#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_TERRANE_STRATA_HPP
#define DIAMOND_DOGS_PLANET_GEN_TERRANE_STRATA_HPP
#include "geo/Strata.hpp"
#include "math/MathDouble.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// One stack of rock layers for each terrane, from what the whole terrane is and where it has been. README, "Rock of a terrane".
namespace planet::patch
{
    struct ContinuumFrameData;

    constexpr size_t k_TerraneIdCount{ 65536u };
    constexpr size_t k_RockFamilyCount{ 10u };

    // The time that a terrane spent in each setting up to the chosen frame, in My, as a mean over its cells.
    struct TerranePast
    {
        double ShelfMy{ 0.0 };
        double WarmShelfMy{ 0.0 };
        double DesertMy{ 0.0 };
    };

    enum class StackKind : uint8_t
    {
        Invalid = 0,
        CarbonatePlatform,
        ColdShelf,
        RedBeds,
        Traps,
        VolcanicPile,
    };

    [[nodiscard]] std::string_view ToString(StackKind kind) noexcept;

    // Where the thickness of the cover comes from (README, "The cover of each cell").
    enum class CoverRule : uint8_t
    {
        Invalid = 0,
        TerraneMean,
        NetOfWear,
    };

    // One value per cell, all of the same size. DesertM and ShelfM in metres, the rest in kilometres.
    struct CoverLayers
    {
        std::span<const float> ShelfM;
        std::span<const float> DesertM;
        std::span<const float> FillKm;
        std::span<const float> LavaKm;
        std::span<const float> WornKm;
    };

    struct TerraneFacts
    {
        int32_t Id{ 0 };
        int32_t Cells{ 0 };
        std::array<double, k_RockFamilyCount> FamilyShare{};
        double FoldShortening{ 1.0 };
        double PeakDamage{ 0.0 };
        // how shattered the terrane is by folding and stretching, 0 to 1
        double Broken{ 0.0 };
        double LipKm{ 0.0 };
        double VolcKm{ 0.0 };
        double ElevationKm{ 0.0 };
        // the mean fold axis in the plane of the patch: x east, y south
        std::array<double, 2> FoldAxis{ 1.0, 0.0 };
        TerranePast Past;
    };

    // The size of the bands, faults and folds of a terrane. FoldFields draws them along the planet's fold direction.
    struct TerraneStructure
    {
        double BandWidthM{ 10000.0 };
        double BandShare{ 0.0 };
        // length over width
        double Stretch{ 5.0 };
        double FaultSpacingM{ 30000.0 };
        double FaultThrowM{ 0.0 };
        double FoldWavelengthM{ 60000.0 };
        // the steepest dip of the folds where the planet has none, and where it is folded most
        double QuietDipDeg{ 0.0 };
        double SteepDipDeg{ 0.0 };
    };

    struct TerraneStack
    {
        TerraneFacts Facts;
        StackKind Kind{ StackKind::Invalid };
        // the sediment that its past laid down, before any wear
        double DepositedM{ 0.0 };
        geo::StrataParams Params{};
        geo::StrataStack Stack{};
        TerraneStructure Structure;
    };

    // Adds up the settings of every terrane, one frame at a time.
    class TerranePastBuilder
    {
    public:
        explicit TerranePastBuilder(uint32_t healpix_order);

        void AddFrame(std::span<const float> terrane_id,
                      std::span<const float> thickness_km,
                      std::span<const float> elevation_km,
                      double sea_level_km,
                      double span_my);
        [[nodiscard]] std::vector<TerranePast> Finish() const;

    private:
        std::vector<float> absLatDeg;
        std::vector<TerranePast> sums;
        std::vector<double> frameCells;
        std::vector<TerranePast> frameSums;
    };

    // The facts of every terrane in ids (sorted, unique), over the whole sphere.
    [[nodiscard]] std::vector<TerraneFacts> GatherTerraneFacts(const ContinuumFrameData& frame,
                                                               std::span<const int32_t> ids,
                                                               const math::Double3& east,
                                                               const math::Double3& north);

    [[nodiscard]] TerraneStack BuildTerraneStack(const TerraneFacts& facts);

    // The sand and dust that a terrane collected as dry lowland, in metres, before any wear.
    [[nodiscard]] double DesertCoverM(const TerranePast& past) noexcept;

    // The shelf rock that each cell of the planet still has, in metres. The markers already took off what wore away.
    [[nodiscard]] std::vector<float> ShelfCoverM(std::span<const float> warm_carbonate_my, std::span<const float> cool_clastic_my);

    // Kilometres to metres, not below 0.
    [[nodiscard]] std::vector<float> PartM(std::span<const float> part_km);

    // The cover of each cell in metres, for the rule NetOfWear.
    [[nodiscard]] std::vector<float> CellCoverM(const CoverLayers& layers);

    // The softness of a seam between two terranes, as a factor on K for each cell. softness 0 gives 1 everywhere.
    [[nodiscard]] std::vector<float> SeamFactors(std::span<const float> terrane_id,
                                                 std::span<const float> ocean,
                                                 int32_t width,
                                                 int32_t height,
                                                 double dx_m,
                                                 double softness);

    // How much of the softness of its faults each cell of the planet still has (README, "Old faults heal").
    [[nodiscard]] std::vector<float> FaultFreshness(std::span<const float> last_orogeny_my,
                                                    std::span<const float> damage_now,
                                                    double now_my,
                                                    double half_heal_my);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_TERRANE_STRATA_HPP
