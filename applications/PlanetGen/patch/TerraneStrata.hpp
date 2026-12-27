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

// The rock layers of each terrane, and the kind of cover at each place. README, "Rock of a terrane".
namespace planet::patch
{
    struct ContinuumFrameData;

    constexpr size_t k_TerraneIdCount{ 65536u };
    constexpr size_t k_RockFamilyCount{ 10u };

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

    // One value per cell, all of the same size. The shelf rock and DesertM in metres, the rest in kilometres.
    struct CoverLayers
    {
        std::span<const float> WarmShelfM;
        std::span<const float> CoolShelfM;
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
        // the cover that is left, in metres, as a mean over the cells
        double WarmShelfM{ 0.0 };
        double CoolShelfM{ 0.0 };
        double DesertM{ 0.0 };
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
        geo::StrataParams Params{};
        geo::StrataStack Stack{};
        TerraneStructure Structure;
    };

    // 1 for each cell of the planet in the desert belts north and south of the equator, 0 elsewhere.
    [[nodiscard]] std::vector<float> DesertBelt(uint32_t healpix_order);

    // DesertBelt, but a whole basin has one kind: that of most of its fill. A basin is land with fill, joined over the
    // 8 neighbours. The cells around it follow it, because the fill of a patch is smooth and reaches over them.
    [[nodiscard]] std::vector<float> DryBasins(uint32_t healpix_order,
                                               std::span<const float> fill_km,
                                               std::span<const uint8_t> connected_ocean);

    // Counts how long each terrane was dry lowland in the desert belt, in My, as a mean over its cells. The tectonics
    // keeps one while it runs (continuum README, "Desert time").
    class DesertClock
    {
    public:
        // my_by_terrane has k_TerraneIdCount values
        DesertClock(uint32_t healpix_order, std::span<const double> my_by_terrane);

        void Add(std::span<const float> terrane_id,
                 std::span<const float> thickness_km,
                 std::span<const float> elevation_km,
                 double sea_level_km,
                 double span_my);
        [[nodiscard]] std::span<const double> MyByTerrane() const noexcept;
        // The time of the terrane of each cell, 0 on sea floor.
        void WriteCells(std::span<const float> terrane_id,
                        std::span<const float> thickness_km,
                        std::span<float> out_my) const noexcept;

    private:
        std::vector<float> absLatDeg;
        std::vector<double> myByTerrane;
        std::vector<int32_t> crustCells;
        std::vector<int32_t> desertCells;
    };

    // The facts of every terrane in ids (sorted, unique), over the whole sphere.
    [[nodiscard]] std::vector<TerraneFacts> GatherTerraneFacts(const ContinuumFrameData& frame,
                                                               std::span<const int32_t> ids,
                                                               const math::Double3& east,
                                                               const math::Double3& north);

    // The stack that most of the terrane has.
    [[nodiscard]] TerraneStack BuildTerraneStack(const TerraneFacts& facts);

    // The same terrane under another cover: its basement, folds and faults stay.
    [[nodiscard]] TerraneStack WithKind(const TerraneStack& stack, StackKind kind) noexcept;

    // Names one cover of one terrane. A float holds every one of them.
    [[nodiscard]] int32_t StackId(int32_t terrane_id, StackKind kind) noexcept;

    // The sand and dust that dry lowland collected, in metres, before any wear.
    [[nodiscard]] std::vector<float> DesertCoverM(std::span<const float> desert_my);

    // The shelf rock that each cell of the planet still has, in metres. The markers already took off what wore away.
    struct ShelfRock
    {
        std::vector<float> WarmM;
        std::vector<float> CoolM;
    };

    [[nodiscard]] ShelfRock ShelfRockM(std::span<const float> warm_carbonate_km,
                                       std::span<const float> cool_clastic_km);

    // The kind of cover that has the most rock in each cell, Invalid where there is less than a metre of all. Lava and
    // basin fill have rock of their own and do not count.
    [[nodiscard]] std::vector<StackKind> CoverKinds(const CoverLayers& layers);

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
