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

    // Equal-length per-cell spans; WarmShelfM/CoolShelfM/DesertM are in metres, FillKm/LavaKm/WornKm in km.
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
        // Normalized shattering index [0, 1] from folding and peak damage.
        double Broken{ 0.0 };
        double LipKm{ 0.0 };
        double VolcKm{ 0.0 };
        double ElevationKm{ 0.0 };
        // Mean fold axis in patch plane (x east, y south).
        std::array<double, 2> FoldAxis{ 1.0, 0.0 };
        double WarmShelfM{ 0.0 };
        double CoolShelfM{ 0.0 };
        double DesertM{ 0.0 };
    };

    struct TerraneStructure
    {
        double BandWidthM{ 10000.0 };
        double BandShare{ 0.0 };
        // Aspect ratio (length / width).
        double Stretch{ 5.0 };
        double FaultSpacingM{ 30000.0 };
        double FaultThrowM{ 0.0 };
        double FoldWavelengthM{ 60000.0 };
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

    // Returns 1 for cells in the 15-35 deg desert belts, 0 elsewhere.
    [[nodiscard]] std::vector<float> DesertBelt(uint32_t healpix_order);

    // DesertBelt, but each connected basin takes the kind of most of its fill. Cells around a basin follow it, because
    // resampled fill reaches past the basin edge.
    [[nodiscard]] std::vector<float> DryBasins(uint32_t healpix_order,
                                               std::span<const float> fill_km,
                                               std::span<const uint8_t> connected_ocean);

    // Accumulates per-terrane mean My spent as dry lowland in the 15-35 deg desert belt.
    class DesertClock
    {
    public:
        // my_by_terrane must have k_TerraneIdCount entries.
        DesertClock(uint32_t healpix_order, std::span<const double> my_by_terrane);

        void Add(std::span<const float> terrane_id,
                 std::span<const float> thickness_km,
                 std::span<const float> elevation_km,
                 double sea_level_km,
                 double span_my);
        [[nodiscard]] std::span<const double> MyByTerrane() const noexcept;
        void WriteCells(std::span<const float> terrane_id,
                        std::span<const float> thickness_km,
                        std::span<float> out_my) const noexcept;

    private:
        std::vector<float> absLatDeg;
        std::vector<double> myByTerrane;
        std::vector<int32_t> crustCells;
        std::vector<int32_t> desertCells;
    };

    // Aggregates sphere-wide stats for sorted, unique terrane IDs.
    [[nodiscard]] std::vector<TerraneFacts> GatherTerraneFacts(const ContinuumFrameData& frame,
                                                               std::span<const int32_t> ids,
                                                               const math::Double3& east,
                                                               const math::Double3& north);

    [[nodiscard]] TerraneStack BuildTerraneStack(const TerraneFacts& facts);

    // Clones stack with a different cover kind while keeping identical basement, folds, bands, and faults.
    [[nodiscard]] TerraneStack WithKind(const TerraneStack& stack, StackKind kind) noexcept;

    // Encodes (terrane_id, kind) into a unique float32-representable stack ID.
    [[nodiscard]] int32_t StackId(int32_t terrane_id, StackKind kind) noexcept;

    [[nodiscard]] std::vector<float> DesertCoverM(std::span<const float> desert_my);

    // Remaining shelf rock in metres (denudation already deducted on continuum markers).
    struct ShelfRock
    {
        std::vector<float> WarmM;
        std::vector<float> CoolM;
    };

    [[nodiscard]] ShelfRock ShelfRockM(std::span<const float> warm_carbonate_km,
                                       std::span<const float> cool_clastic_km);

    // Selects dominant cover kind per cell (excluding lava/fill), or Invalid when total cover < 1 m.
    [[nodiscard]] std::vector<StackKind> CoverKinds(const CoverLayers& layers);

    [[nodiscard]] std::vector<float> PartM(std::span<const float> part_km);

    [[nodiscard]] std::vector<float> CellCoverM(const CoverLayers& layers);

    [[nodiscard]] std::vector<float> SeamFactors(std::span<const float> terrane_id,
                                                 std::span<const float> ocean,
                                                 int32_t width,
                                                 int32_t height,
                                                 double dx_m,
                                                 double softness);

    [[nodiscard]] std::vector<float> FaultFreshness(std::span<const float> last_orogeny_my,
                                                    std::span<const float> damage_now,
                                                    double now_my,
                                                    double half_heal_my);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_TERRANE_STRATA_HPP
