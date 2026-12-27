#include "TerraneStrata.hpp"
#include "PatchTypes.hpp"
#include "geo/Healpix.hpp"
#include "geo/Strata.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

namespace
{
    using geo::RockFamily;

    constexpr double k_RadToDeg{ 180.0 / std::numbers::pi };
    constexpr double k_DegToRad{ std::numbers::pi / 180.0 };
    constexpr float k_CrustKm{ 20.0f };
    // low dry land
    constexpr float k_ShelfTopKm{ 0.05f };
    constexpr float k_LowlandKm{ 0.7f };
    constexpr float k_WarmLatDeg{ 35.0f };
    constexpr float k_DesertLatDeg{ 15.0f };
    // sediment that lasts, in metres per My: dune and river sand on dry land
    constexpr double k_DesertMPerMy{ 3.0 };
    constexpr double k_MostDepositedM{ 3500.0 };
    constexpr float k_LeastCoverM{ 1.0f };
    constexpr double k_SeamHalfWidthM{ 2500.0 };
    // crust that stretched by this much (ln beta) is broken through; the planet weakens it fully at the same number
    constexpr double k_BrokenStretch{ 0.45 };
    // what is left of the softness of a fault that is older than the record
    constexpr float k_OldFaultShare{ 0.35f };

    struct RockRecord
    {
        double Erodibility;
        double TalusDeg;
        double ScreeDeg;
        double Diffusivity;
        std::array<float, 3> Color;
    };

    struct LayerRecipe
    {
        RockFamily Family;
        double ThicknessM;
        double BedM;
        double BedContrast;
    };

    [[nodiscard]] RockRecord RockOf(RockFamily family) noexcept;
    [[nodiscard]] geo::StrataLayer MakeLayer(const LayerRecipe& recipe, double scale) noexcept;
    [[nodiscard]] planet::patch::StackKind PickKind(const planet::patch::TerraneFacts& facts) noexcept;
    [[nodiscard]] std::array<LayerRecipe, 4> RecipeOf(planet::patch::StackKind kind) noexcept;
    // how far each cell of the planet is from the equator
    [[nodiscard]] std::vector<float> AbsLatitudeDeg(uint32_t healpix_order);
    // a number in [0, 1) from the terrane's id
    [[nodiscard]] double Pick(int32_t id, uint32_t salt) noexcept;
    [[nodiscard]] double SmoothRange(double low, double high, double value) noexcept;
    [[nodiscard]] double ShareOf(const planet::patch::TerraneFacts& facts, RockFamily family) noexcept;
    [[nodiscard]] double FoldedShare(double shortening) noexcept;
}

namespace planet::patch
{
    std::string_view ToString(StackKind kind) noexcept
    {
        switch (kind)
        {
        case StackKind::CarbonatePlatform:
            return "carbonate_platform";
        case StackKind::ColdShelf:
            return "cold_shelf";
        case StackKind::RedBeds:
            return "red_beds";
        case StackKind::Traps:
            return "traps";
        case StackKind::VolcanicPile:
            return "volcanic_pile";
        default:
            return "invalid";
        }
    }

    std::vector<float> DesertBelt(uint32_t healpix_order)
    {
        std::vector<float> belt = AbsLatitudeDeg(healpix_order);
        const math::FloatVector8 warmLatDeg = math::FloatVector8::Replicate(k_WarmLatDeg);
        const math::FloatVector8 desertLatDeg = math::FloatVector8::Replicate(k_DesertLatDeg);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);

        // a planet of order 1 and more has whole groups of 8
        for (size_t cell = 0u; cell + 8u <= belt.size(); cell += 8u)
        {
            const math::FloatVector8 lat = math::FloatVector8::Load(&belt[cell]);
            math::Select(lat.CompareGreater(desertLatDeg) & lat.CompareLess(warmLatDeg), zero, one).Store(&belt[cell]);
        }

        return belt;
    }

    std::vector<float> DryBasins(uint32_t healpix_order,
                                 std::span<const float> fill_km,
                                 std::span<const uint8_t> connected_ocean)
    {
        const std::vector<float> belt = DesertBelt(healpix_order);
        std::vector<float> dry = belt;
        // the thickest fill beside each cell without fill, which picks the basin that the cell follows
        std::vector<float> besideKm(belt.size(), 0.0f);
        std::vector<uint8_t> isDone(belt.size(), 0u);
        std::vector<size_t> basin;

        const auto hasFill = [&](size_t cell) -> bool
        {
            return connected_ocean[cell] == 0u && (1000.0f * fill_km[cell]) >= k_LeastCoverM;
        };

        // scalar, exception (b): most cells have no fill, and a basin has any shape
        for (size_t first = 0u; first < belt.size(); ++first)
        {
            if (isDone[first] != 0u || !hasFill(first))
            {
                continue;
            }

            basin.assign(1u, first);
            isDone[first] = 1u;
            double fill = 0.0;
            double dryFill = 0.0;

            for (size_t next = 0u; next < basin.size(); ++next)
            {
                const size_t cell = basin[next];
                fill += static_cast<double>(fill_km[cell]);
                dryFill += static_cast<double>(fill_km[cell] * belt[cell]);

                for (const int64_t neighbor : geo::HealpixNeighbors8(cell, healpix_order))
                {
                    if (neighbor >= 0 && isDone[static_cast<size_t>(neighbor)] == 0u &&
                        hasFill(static_cast<size_t>(neighbor)))
                    {
                        isDone[static_cast<size_t>(neighbor)] = 1u;
                        basin.push_back(static_cast<size_t>(neighbor));
                    }
                }
            }

            const float isDry = (dryFill > 0.5 * fill) ? 1.0f : 0.0f;

            for (const size_t cell : basin)
            {
                dry[cell] = isDry;

                for (const int64_t neighbor : geo::HealpixNeighbors8(cell, healpix_order))
                {
                    if (neighbor >= 0 && !hasFill(static_cast<size_t>(neighbor)) &&
                        fill_km[cell] > besideKm[static_cast<size_t>(neighbor)])
                    {
                        besideKm[static_cast<size_t>(neighbor)] = fill_km[cell];
                        dry[static_cast<size_t>(neighbor)] = isDry;
                    }
                }
            }
        }

        return dry;
    }

    DesertClock::DesertClock(uint32_t healpix_order, std::span<const double> my_by_terrane) :
        absLatDeg(AbsLatitudeDeg(healpix_order)),
        myByTerrane(my_by_terrane.begin(), my_by_terrane.end()),
        crustCells(k_TerraneIdCount, 0),
        desertCells(k_TerraneIdCount, 0)
    {
    }

    void DesertClock::Add(std::span<const float> terrane_id,
                          std::span<const float> thickness_km,
                          std::span<const float> elevation_km,
                          double sea_level_km,
                          double span_my)
    {
        std::ranges::fill(crustCells, 0);
        std::ranges::fill(desertCells, 0);
        const math::FloatVector8 crustKm = math::FloatVector8::Replicate(k_CrustKm);
        const math::FloatVector8 seaLevelKm = math::FloatVector8::Replicate(static_cast<float>(sea_level_km));
        const math::FloatVector8 shelfTopKm = math::FloatVector8::Replicate(k_ShelfTopKm);
        const math::FloatVector8 lowlandKm = math::FloatVector8::Replicate(k_LowlandKm);
        const math::FloatVector8 warmLatDeg = math::FloatVector8::Replicate(k_WarmLatDeg);
        const math::FloatVector8 desertLatDeg = math::FloatVector8::Replicate(k_DesertLatDeg);

        // the test of eight cells in lanes, and then one add per cell into its terrane. A planet has whole groups of 8.
        for (size_t cell = 0u; cell + 8u <= absLatDeg.size(); cell += 8u)
        {
            const math::FloatVector8 height = math::FloatVector8::Load(&elevation_km[cell]) - seaLevelKm;
            const math::FloatVector8 lat = math::FloatVector8::Load(&absLatDeg[cell]);
            const uint32_t desertBits =
                (height.CompareGreaterOrEqual(shelfTopKm) & height.CompareLess(lowlandKm) &
                 lat.CompareGreater(desertLatDeg) & lat.CompareLess(warmLatDeg)).LaneBits();

            for (uint32_t bits = math::FloatVector8::Load(&thickness_km[cell]).CompareGreater(crustKm).LaneBits();
                 bits != 0u;
                 bits &= bits - 1u)
            {
                const size_t lane = static_cast<size_t>(std::countr_zero(bits));
                const size_t id = static_cast<size_t>(terrane_id[cell + lane]);
                crustCells[id] += 1;
                desertCells[id] += static_cast<int32_t>((desertBits >> lane) & 1u);
            }
        }

        // scalar, exception (b): most ids have no desert
        for (size_t id = 0u; id < k_TerraneIdCount; ++id)
        {
            if (desertCells[id] > 0)
            {
                myByTerrane[id] +=
                    span_my * static_cast<double>(desertCells[id]) / static_cast<double>(crustCells[id]);
            }
        }
    }

    std::span<const double> DesertClock::MyByTerrane() const noexcept
    {
        return myByTerrane;
    }

    void DesertClock::WriteCells(std::span<const float> terrane_id,
                                 std::span<const float> thickness_km,
                                 std::span<float> out_my) const noexcept
    {
        for (size_t cell = 0u; cell < out_my.size(); ++cell)
        {
            const bool isCrust = thickness_km[cell] > k_CrustKm;
            out_my[cell] = isCrust ? static_cast<float>(myByTerrane[static_cast<size_t>(terrane_id[cell])]) : 0.0f;
        }
    }

    std::vector<TerraneFacts> GatherTerraneFacts(const ContinuumFrameData& frame,
                                                 std::span<const int32_t> ids,
                                                 const math::Double3& east,
                                                 const math::Double3& north)
    {
        std::vector<TerraneFacts> facts(ids.size());
        std::vector<std::array<double, 2>> strike(ids.size());
        const size_t families = std::min(static_cast<size_t>(frame.RockFamilyCount), k_RockFamilyCount);
        const bool hasStrike = frame.FoldStrikeXyz.size() == static_cast<size_t>(frame.CellCount) * 3u;

        for (size_t cell = 0u; cell < static_cast<size_t>(frame.CellCount); ++cell)
        {
            const int32_t id = static_cast<int32_t>(frame.TerraneId[cell]);
            const auto place = std::ranges::lower_bound(ids, id);

            if (frame.ThicknessKm[cell] <= k_CrustKm || place == ids.end() || *place != id)
            {
                continue;
            }

            const size_t slot = static_cast<size_t>(place - ids.begin());
            TerraneFacts& fact = facts[slot];
            ++fact.Cells;
            fact.ElevationKm += static_cast<double>(frame.ElevationAboveSeaKm[cell]);
            fact.PeakDamage += frame.PeakDamage.empty() ? 0.0 : static_cast<double>(frame.PeakDamage[cell]);
            fact.LipKm += frame.LipKm.empty() ? 0.0 : static_cast<double>(frame.LipKm[cell]);
            fact.VolcKm += frame.VolcKm.empty() ? 0.0 : static_cast<double>(frame.VolcKm[cell]);
            fact.WarmShelfM += frame.WarmShelfM.empty() ? 0.0 : static_cast<double>(frame.WarmShelfM[cell]);
            fact.CoolShelfM += frame.CoolShelfM.empty() ? 0.0 : static_cast<double>(frame.CoolShelfM[cell]);
            fact.DesertM += frame.DesertM.empty() ? 0.0 : static_cast<double>(frame.DesertM[cell]);
            const double shortening = frame.FoldShortening.empty() ? 1.0 : static_cast<double>(frame.FoldShortening[cell]);
            // the member starts at 1, and the first cell replaces it
            fact.FoldShortening = (fact.Cells == 1) ? shortening : (fact.FoldShortening + shortening);

            for (size_t f = 0u; f < families; ++f)
            {
                fact.FamilyShare[f] += static_cast<double>(frame.RockFamilyWeights[(cell * static_cast<size_t>(frame.RockFamilyCount)) + f]);
            }

            if (hasStrike)
            {
                const math::Double3 dir{ static_cast<double>(frame.FoldStrikeXyz[cell * 3u]),
                                         static_cast<double>(frame.FoldStrikeXyz[(cell * 3u) + 1u]),
                                         static_cast<double>(frame.FoldStrikeXyz[(cell * 3u) + 2u]) };
                const double toEast = (dir.x * east.x) + (dir.y * east.y) + (dir.z * east.z);
                const double toSouth = -((dir.x * north.x) + (dir.y * north.y) + (dir.z * north.z));
                const double weight = std::clamp(1.0 - shortening, 0.0, 1.0);
                // an axis has no sign, so its angle is doubled for the mean
                strike[slot][0] += weight * ((toEast * toEast) - (toSouth * toSouth));
                strike[slot][1] += weight * 2.0 * toEast * toSouth;
            }
        }

        for (size_t slot = 0u; slot < facts.size(); ++slot)
        {
            TerraneFacts& fact = facts[slot];
            fact.Id = ids[slot];
            const double inverse = 1.0 / static_cast<double>(std::max(fact.Cells, 1));
            fact.ElevationKm *= inverse;
            fact.PeakDamage *= inverse;
            fact.LipKm *= inverse;
            fact.VolcKm *= inverse;
            fact.WarmShelfM *= inverse;
            fact.CoolShelfM *= inverse;
            fact.DesertM *= inverse;
            fact.FoldShortening *= (fact.Cells > 0) ? inverse : 1.0;
            const double stretched = std::clamp(fact.PeakDamage / k_BrokenStretch, 0.0, 1.0);
            // damage counts only stretching, so a belt shows in its folds
            fact.Broken = std::max(stretched, FoldedShare(fact.FoldShortening));

            for (double& share : fact.FamilyShare)
            {
                share *= inverse;
            }

            const bool hasAxis = std::hypot(strike[slot][0], strike[slot][1]) > 1.0e-9;
            const double angle = hasAxis ? (0.5 * std::atan2(strike[slot][1], strike[slot][0])) : (std::numbers::pi * Pick(fact.Id, 1u));
            fact.FoldAxis = { std::cos(angle), std::sin(angle) };
        }

        return facts;
    }

    TerraneStack BuildTerraneStack(const TerraneFacts& facts)
    {
        const int32_t id = facts.Id;
        // 0 on a quiet platform, 1 in a mountain belt
        const double folded = FoldedShare(facts.FoldShortening);
        const double broken = facts.Broken;
        const double tiltDeg = 0.05 + (0.5 * Pick(id, 3u) * Pick(id, 3u));
        const double tiltAngle = 2.0 * std::numbers::pi * Pick(id, 4u);
        const double tilt = std::tan(tiltDeg * k_DegToRad);

        TerraneStack out{};
        out.Facts = facts;
        geo::StrataStack& stack = out.Stack;

        out.Params = geo::StrataParams
        {
            .FoldAxis = facts.FoldAxis,
            .Dip = { tilt * std::cos(tiltAngle), tilt * std::sin(tiltAngle) },
            // WithKind sets it, from the layers
            .Datum_m = 0.0,
            // folds and faults come from FoldFields
            .Shortening = 1.0,
            .Wavelength_m = 50000.0,
            .Sharpness = 0.0,
            .Phase_rad = 0.0,
            .WarpAmplitude_m = 0.0,
            .WarpWavelength_m = 50000.0,
            .PlungeVariation = 0.0,
            .PlungeWavelength_m = 50000.0,
            .FaultNormal = { 1.0, 0.0 },
            .FaultSpacing_m = 0.0,
            .FaultThrow_m = 0.0,
            .Seed = geo::StrataHash(static_cast<uint32_t>(id) + 1u),
            .FaultSoftness = 1.5 * broken,
        };

        out.Structure = TerraneStructure
        {
            .BandWidthM = std::lerp(2.0, 1.0, folded) * std::lerp(9000.0, 16000.0, Pick(id, 9u)),
            .BandShare = 0.0,
            .Stretch = std::lerp(3.0, 7.0, folded),
            .FaultSpacingM = std::lerp(70000.0, 14000.0, broken) * std::lerp(0.8, 1.25, Pick(id, 8u)),
            .FaultThrowM = std::lerp(40.0, 400.0, broken),
            .FoldWavelengthM = std::lerp(150000.0, 22000.0, folded),
            .QuietDipDeg = 0.4 + (0.8 * Pick(id, 2u)),
            .SteepDipDeg = 25.0,
        };

        // The basement: the planet's most common deep rock, and the next one in bands along the folds. Lava lies on top, so it is not in the list.
        constexpr std::array<RockFamily, 3> k_DeepRocks{ RockFamily::Granitic, RockFamily::Metamorphic, RockFamily::ShaleSlate };
        RockFamily first = RockFamily::Granitic;
        RockFamily second = RockFamily::Metamorphic;
        double firstShare = -1.0;
        double secondShare = -1.0;

        for (const RockFamily family : k_DeepRocks)
        {
            const double share = ShareOf(facts, family);

            if (share > firstShare)
            {
                second = first;
                secondShare = firstShare;
                first = family;
                firstShare = share;
            }
            else if (share > secondShare)
            {
                second = family;
                secondShare = share;
            }
        }

        stack.HasBasement = true;
        stack.BasementDepth_m = 1.0e6;
        stack.Basement = MakeLayer(LayerRecipe{ first, 0.0, 0.0, 0.0 }, 1.0);
        const double bandShare = secondShare / std::max(firstShare + secondShare, 1.0e-6);

        if (bandShare > 0.02)
        {
            stack.Bands.IsPresent = true;
            out.Structure.BandShare = bandShare;
            stack.Bands.Rock = MakeLayer(LayerRecipe{ second, 0.0, 0.0, 0.0 }, 1.0);
        }

        return WithKind(out, PickKind(facts));
    }

    TerraneStack WithKind(const TerraneStack& stack, StackKind kind) noexcept
    {
        const int32_t id = stack.Facts.Id;
        const double thickScale = std::exp2(1.2 * (Pick(id, 5u) - 0.5));
        TerraneStack out = stack;
        out.Kind = kind;
        out.Stack.LayerCount = 0u;
        double periodM = 0.0;

        for (const LayerRecipe& recipe : RecipeOf(kind))
        {
            geo::StrataLayer& layer = out.Stack.Layers[out.Stack.LayerCount];
            layer = MakeLayer(recipe, thickScale * std::lerp(0.75, 1.3, Pick(id, 16u + out.Stack.LayerCount)));
            periodM += layer.Thickness_m;
            ++out.Stack.LayerCount;
        }

        out.Params.Datum_m = (1000.0 * stack.Facts.ElevationKm) + (periodM * Pick(id, 6u));
        return out;
    }

    int32_t StackId(int32_t terrane_id, StackKind kind) noexcept
    {
        constexpr int32_t k_KindsPerTerrane{ 8 };
        return (terrane_id * k_KindsPerTerrane) + static_cast<int32_t>(kind);
    }

    std::vector<float> SeamFactors(std::span<const float> terrane_id,
                                   std::span<const float> ocean,
                                   int32_t width,
                                   int32_t height,
                                   double dx_m,
                                   double softness)
    {
        std::vector<float> factors(terrane_id.size(), 1.0f);
        // A seam thinner than a cell is spread over it, with the same total.
        const double halfWidthM = std::max(k_SeamHalfWidthM, 0.75 * dx_m);
        const double strength = softness * k_SeamHalfWidthM / halfWidthM;
        const int32_t reach = static_cast<int32_t>(std::ceil(2.0 * halfWidthM / dx_m));

        // Copies with a margin of ocean, so a window of eight cells needs no bounds test.
        const int32_t margin = std::min(reach, width);
        const int32_t stride = width + (2 * margin) + 8;
        std::vector<float> ids(static_cast<size_t>(stride) * static_cast<size_t>(height), 0.0f);
        std::vector<float> water(ids.size(), 1.0f);

        for (int32_t y = 0; y < height; ++y)
        {
            const size_t from = static_cast<size_t>(y) * static_cast<size_t>(width);
            const size_t to =
                (static_cast<size_t>(y) * static_cast<size_t>(stride)) + static_cast<size_t>(margin);
            std::copy_n(&terrane_id[from], width, &ids[to]);

            if (ocean.empty())
            {
                std::fill_n(&water[to], width, 0.0f);
            }
            else
            {
                std::copy_n(&ocean[from], width, &water[to]);
            }
        }

        const math::FloatVector8 landLimit = math::FloatVector8::Replicate(0.5f);
        const math::IntVector8 none = math::IntVector8::Replicate(std::numeric_limits<int32_t>::max());

        for (int32_t y = 0; y < height; ++y)
        {
            for (int32_t x = 0; x < width; x += 8)
            {
                const size_t at =
                    (static_cast<size_t>(y) * static_cast<size_t>(stride)) + static_cast<size_t>(margin + x);

                if (math::FloatVector8::Load(&water[at]).CompareLessOrEqual(landLimit).LaneBits() == 0u)
                {
                    continue;
                }

                // every lane has the same distance at one window offset
                const math::FloatVector8 own = math::FloatVector8::Load(&ids[at]);
                math::IntVector8 nearest = none;

                for (int32_t oy = std::max(y - reach, 0); oy <= std::min(y + reach, height - 1); ++oy)
                {
                    const size_t first =
                        (static_cast<size_t>(oy) * static_cast<size_t>(stride)) + static_cast<size_t>(x);

                    for (int32_t ox = 0; ox <= 2 * margin; ++ox)
                    {
                        const size_t other = first + static_cast<size_t>(ox);
                        const math::VectorMask8 isSeam =
                            math::FloatVector8::Load(&ids[other]).CompareNotEqual(own) &
                            math::FloatVector8::Load(&water[other]).CompareLessOrEqual(landLimit);
                        const math::IntVector8 distance2 = math::IntVector8::Replicate(
                            ((ox - margin) * (ox - margin)) + ((oy - y) * (oy - y)));
                        nearest = math::Select(isSeam, nearest, nearest.Min(distance2));
                    }
                }

                math::Int32x8 nearest2{};
                nearest.Store(nearest2);

                // the lanes past the row end are in the margin, which is water
                for (size_t lane = 0u; lane < 8u; ++lane)
                {
                    if (nearest2[lane] != std::numeric_limits<int32_t>::max() && water[at + lane] <= 0.5f)
                    {
                        // the seam runs between the two cells
                        const double distance =
                            (std::sqrt(static_cast<double>(nearest2[lane])) - 0.5) * dx_m / halfWidthM;
                        factors[(static_cast<size_t>(y) * static_cast<size_t>(width)) +
                                static_cast<size_t>(x) + lane] =
                            static_cast<float>(1.0 + (strength * std::exp(-distance * distance)));
                    }
                }
            }
        }

        return factors;
    }

    std::vector<float> FaultFreshness(std::span<const float> last_orogeny_my,
                                      std::span<const float> damage_now,
                                      double now_my,
                                      double half_heal_my)
    {
        const size_t cellCount = last_orogeny_my.size();
        std::vector<float> fresh(cellCount);

        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 floorShare = math::FloatVector8::Replicate(k_OldFaultShare);
        const math::FloatVector8 now = math::FloatVector8::Replicate(static_cast<float>(now_my));
        const math::FloatVector8 perHalfHeal = math::FloatVector8::Replicate(static_cast<float>(1.0 / half_heal_my));
        const math::FloatVector8 perFullDamage = math::FloatVector8::Replicate(static_cast<float>(1.0 / k_BrokenStretch));

        // the last group overlaps the one before it; a planet has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            const math::FloatVector8 orogeny = math::FloatVector8::Load(last_orogeny_my.data() + i);
            const math::FloatVector8 halfLives = (now - orogeny).Max(zero) * perHalfHeal;
            const math::FloatVector8 fromBelt = math::Select(orogeny.CompareLess(zero), one / (one + halfLives), zero);
            const math::FloatVector8 breaking = (math::FloatVector8::Load(damage_now.data() + i) * perFullDamage).Max(zero).Min(one);
            const math::FloatVector8 unhealed = fromBelt.Max(breaking);
            (floorShare + ((one - floorShare) * unhealed)).Store(fresh.data() + i);
        }

        return fresh;
    }

    std::vector<float> DesertCoverM(std::span<const float> desert_my)
    {
        std::vector<float> desertM(desert_my.size());
        const math::FloatVector8 metresPerMy = math::FloatVector8::Replicate(static_cast<float>(k_DesertMPerMy));
        const math::FloatVector8 mostM = math::FloatVector8::Replicate(static_cast<float>(k_MostDepositedM));

        // the last group overlaps the one before it; a planet has more than 8 cells
        for (size_t next = 0u; next < desertM.size(); next += 8u)
        {
            const size_t i = std::min(next, desertM.size() - 8u);
            (math::FloatVector8::Load(desert_my.data() + i) * metresPerMy).Min(mostM).Store(desertM.data() + i);
        }

        return desertM;
    }

    ShelfRock ShelfRockM(std::span<const float> warm_carbonate_km, std::span<const float> cool_clastic_km)
    {
        const size_t cellCount = warm_carbonate_km.size();
        ShelfRock rock{ .WarmM = std::vector<float>(cellCount), .CoolM = std::vector<float>(cellCount) };
        const math::FloatVector8 metresPerKm = math::FloatVector8::Replicate(1000.0f);
        const math::FloatVector8 mostM = math::FloatVector8::Replicate(static_cast<float>(k_MostDepositedM));

        // the last group overlaps the one before it; a planet has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            const math::FloatVector8 warm = math::FloatVector8::Load(warm_carbonate_km.data() + i) * metresPerKm;
            const math::FloatVector8 cool = math::FloatVector8::Load(cool_clastic_km.data() + i) * metresPerKm;
            // the limit is for both together
            const math::FloatVector8 kept = mostM / (warm + cool).Max(mostM);
            (warm * kept).Store(rock.WarmM.data() + i);
            (cool * kept).Store(rock.CoolM.data() + i);
        }

        return rock;
    }

    std::vector<StackKind> CoverKinds(const CoverLayers& layers)
    {
        const size_t cellCount = layers.WarmShelfM.size();
        std::vector<StackKind> kinds(cellCount, StackKind::Invalid);
        const auto lanesOf = [](StackKind kind) { return math::IntVector8::Replicate(static_cast<int32_t>(kind)); };
        const math::FloatVector8 leastM = math::FloatVector8::Replicate(k_LeastCoverM);
        const math::FloatVector8 metresPerKm = math::FloatVector8::Replicate(1000.0f);

        // the last group overlaps the one before it; a patch has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            const math::FloatVector8 warm = math::FloatVector8::Load(layers.WarmShelfM.data() + i);
            const math::FloatVector8 cool = math::FloatVector8::Load(layers.CoolShelfM.data() + i);
            const math::FloatVector8 worn = math::FloatVector8::Load(layers.WornKm.data() + i) * metresPerKm;
            const math::FloatVector8 desert = math::FloatVector8::Load(layers.DesertM.data() + i) - worn;
            const math::FloatVector8 shelf = warm + cool;
            const math::IntVector8 shelfKind = math::Select(warm.CompareGreater(cool),
                                                            lanesOf(StackKind::ColdShelf),
                                                            lanesOf(StackKind::CarbonatePlatform));
            const math::IntVector8 kind =
                math::Select(desert.CompareGreater(shelf), shelfKind, lanesOf(StackKind::RedBeds));
            const math::VectorMask8 isBare = shelf.Max(desert).CompareLess(leastM);
            static_assert(sizeof(StackKind) == 1u);
            math::Select(isBare, kind, lanesOf(StackKind::Invalid))
                .StoreBytes(reinterpret_cast<uint8_t*>(kinds.data() + i));
        }

        return kinds;
    }

    std::vector<float> PartM(std::span<const float> part_km)
    {
        const size_t cellCount = part_km.size();
        std::vector<float> partM(cellCount);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 metresPerKm = math::FloatVector8::Replicate(1000.0f);

        // the last group overlaps the one before it; a patch has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            (math::FloatVector8::Load(part_km.data() + i) * metresPerKm).Max(zero).Store(partM.data() + i);
        }

        return partM;
    }

    std::vector<float> CellCoverM(const CoverLayers& layers)
    {
        const size_t cellCount = layers.WarmShelfM.size();
        std::vector<float> coverM(cellCount);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 metresPerKm = math::FloatVector8::Replicate(1000.0f);

        // the last group overlaps the one before it; a patch has more than 8 cells
        for (size_t next = 0u; next < cellCount; next += 8u)
        {
            const size_t i = std::min(next, cellCount - 8u);
            const math::FloatVector8 shelf = math::FloatVector8::Load(layers.WarmShelfM.data() + i) +
                                             math::FloatVector8::Load(layers.CoolShelfM.data() + i);
            const math::FloatVector8 desert = math::FloatVector8::Load(layers.DesertM.data() + i);
            const math::FloatVector8 fill = math::FloatVector8::Load(layers.FillKm.data() + i);
            const math::FloatVector8 lava = math::FloatVector8::Load(layers.LavaKm.data() + i);
            const math::FloatVector8 fillAndLava = (fill + lava) * metresPerKm;
            const math::FloatVector8 worn = math::FloatVector8::Load(layers.WornKm.data() + i) * metresPerKm;
            const math::FloatVector8 cover = shelf + fillAndLava + (desert - worn).Max(zero);
            cover.Max(zero).Store(coverM.data() + i);
        }

        return coverM;
    }
}

namespace
{
    RockRecord RockOf(RockFamily family) noexcept
    {
        switch (family)
        {
        case RockFamily::MaficVolcanic:
            return { 0.30, 46.0, 35.0, 0.60, { 0.22f, 0.21f, 0.20f } };
        case RockFamily::FelsicVolcanic:
            return { 0.40, 44.0, 35.0, 0.70, { 0.62f, 0.52f, 0.46f } };
        case RockFamily::Granitic:
            return { 0.25, 45.0, 35.0, 0.75, { 0.66f, 0.58f, 0.54f } };
        case RockFamily::Sandstone:
            return { 1.00, 43.0, 34.0, 0.85, { 0.64f, 0.52f, 0.36f } };
        case RockFamily::ShaleSlate:
            return { 1.40, 30.0, 30.0, 1.70, { 0.44f, 0.42f, 0.40f } };
        case RockFamily::Limestone:
            return { 0.55, 45.0, 35.0, 0.65, { 0.74f, 0.70f, 0.62f } };
        case RockFamily::Metamorphic:
            return { 0.55, 44.0, 35.0, 0.75, { 0.48f, 0.46f, 0.48f } };
        case RockFamily::ImpactBreccia:
            return { 2.50, 34.0, 32.0, 1.50, { 0.40f, 0.36f, 0.34f } };
        case RockFamily::Regolith:
            return { 3.50, 32.0, 30.0, 2.00, { 0.50f, 0.42f, 0.32f } };
        case RockFamily::IceRich:
            return { 3.00, 32.0, 30.0, 2.00, { 0.70f, 0.74f, 0.78f } };
        }

        return { 1.0, 40.0, 35.0, 1.0, { 0.5f, 0.5f, 0.5f } };
    }

    geo::StrataLayer MakeLayer(const LayerRecipe& recipe, double scale) noexcept
    {
        const RockRecord rock = RockOf(recipe.Family);
        return geo::StrataLayer
        {
            .Thickness_m = recipe.ThicknessM * scale,
            .Erodibility = rock.Erodibility,
            .TalusAngle_deg = rock.TalusDeg,
            .Family = recipe.Family,
            .Color = rock.Color,
            .Diffusivity = rock.Diffusivity,
            .ScreeAngle_deg = rock.ScreeDeg,
            .BedThickness_m = recipe.BedM,
            .BedContrast = recipe.BedContrast,
        };
    }

    planet::patch::StackKind PickKind(const planet::patch::TerraneFacts& facts) noexcept
    {
        using planet::patch::StackKind;
        const double mafic = ShareOf(facts, RockFamily::MaficVolcanic);
        const double volcanic = mafic + ShareOf(facts, RockFamily::FelsicVolcanic);

        if (mafic > 0.5 && facts.LipKm > facts.VolcKm)
        {
            return StackKind::Traps;
        }

        if (volcanic > 0.5)
        {
            return StackKind::VolcanicPile;
        }

        if (facts.DesertM > facts.WarmShelfM + facts.CoolShelfM)
        {
            return StackKind::RedBeds;
        }

        return (facts.WarmShelfM > facts.CoolShelfM) ? StackKind::CarbonatePlatform : StackKind::ColdShelf;
    }

    std::array<LayerRecipe, 4> RecipeOf(planet::patch::StackKind kind) noexcept
    {
        using planet::patch::StackKind;

        switch (kind)
        {
        case StackKind::CarbonatePlatform:
            return {{ { RockFamily::Limestone, 420.0, 60.0, 0.35 }, { RockFamily::ShaleSlate, 260.0, 45.0, 0.30 },
                      { RockFamily::Limestone, 300.0, 80.0, 0.35 }, { RockFamily::Sandstone, 340.0, 70.0, 0.45 } }};
        case StackKind::RedBeds:
            return {{ { RockFamily::Sandstone, 500.0, 90.0, 0.45 }, { RockFamily::ShaleSlate, 220.0, 45.0, 0.35 },
                      { RockFamily::Sandstone, 380.0, 60.0, 0.55 }, { RockFamily::ShaleSlate, 200.0, 40.0, 0.35 } }};
        case StackKind::Traps:
            return {{ { RockFamily::MaficVolcanic, 600.0, 45.0, 0.45 }, { RockFamily::ShaleSlate, 140.0, 40.0, 0.20 },
                      { RockFamily::MaficVolcanic, 450.0, 55.0, 0.45 }, { RockFamily::Sandstone, 220.0, 60.0, 0.35 } }};
        case StackKind::VolcanicPile:
            return {{ { RockFamily::FelsicVolcanic, 450.0, 80.0, 0.50 }, { RockFamily::ShaleSlate, 260.0, 50.0, 0.40 },
                      { RockFamily::MaficVolcanic, 380.0, 50.0, 0.45 }, { RockFamily::Sandstone, 240.0, 60.0, 0.40 } }};
        default:
            return {{ { RockFamily::ShaleSlate, 480.0, 50.0, 0.35 }, { RockFamily::Sandstone, 260.0, 60.0, 0.45 },
                      { RockFamily::ShaleSlate, 340.0, 45.0, 0.35 }, { RockFamily::Sandstone, 420.0, 80.0, 0.45 } }};
        }
    }

    std::vector<float> AbsLatitudeDeg(uint32_t healpix_order)
    {
        std::vector<float> absLatDeg(geo::HealpixPixelCount(healpix_order));
        // A pixel's z depends only on its ring, so we ask for one pixel of every ring. The rings count from
        // the north pole, 1 to 4 nside - 1: face 0 has those above 2 nside, face 4 has that one, face 8 has
        // the rest.
        const int64_t nside = int64_t{ 1 } << healpix_order;
        std::vector<float> ringLat(static_cast<size_t>(4 * nside));

        for (int64_t ring = 1; ring < 4 * nside; ++ring)
        {
            const uint32_t face = (ring < 2 * nside) ? 0u : ((ring == 2 * nside) ? 4u : 8u);
            const int64_t diagonal = ((2 + static_cast<int64_t>(face / 4u)) * nside) - ring - 1;
            const int64_t x = std::min(diagonal, nside - 1);
            const geo::HealpixFacePixel pixel
            {
                .Face = face,
                .X = static_cast<uint32_t>(x),
                .Y = static_cast<uint32_t>(diagonal - x),
            };
            const math::Double3 center =
                geo::HealpixPixelCenter(geo::HealpixFromFacePixel(pixel, healpix_order), healpix_order);
            ringLat[static_cast<size_t>(ring)] =
                static_cast<float>(std::abs(std::asin(std::clamp(center.z, -1.0, 1.0))) * k_RadToDeg);
        }

        const auto ringOfCell = [&](size_t cell) -> int32_t
        {
            const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(cell, healpix_order);
            const int64_t southRing = 2 + static_cast<int64_t>(pixel.Face / 4u);
            return static_cast<int32_t>((southRing * nside) - pixel.X - pixel.Y - 1);
        };

        // Nested indices are in Morton order, so in a group of 8 cells x + y goes up from the first cell like
        // this.
        const math::Int32x8 diagonalSteps{ { 0, 1, 1, 2, 2, 3, 3, 4 } };
        const math::IntVector8 steps = math::IntVector8::Load(diagonalSteps);
        size_t cell = 0u;

        // a face of order 2 or more holds whole groups
        for (; healpix_order >= 2u && cell < absLatDeg.size(); cell += 8u)
        {
            const math::IntVector8 rings = math::IntVector8::Replicate(ringOfCell(cell)) - steps;
            math::FloatVector8::Gather(ringLat.data(), rings).Store(&absLatDeg[cell]);
        }

        for (; cell < absLatDeg.size(); ++cell)
        {
            absLatDeg[cell] = ringLat[static_cast<size_t>(ringOfCell(cell))];
        }

        return absLatDeg;
    }

    double Pick(int32_t id, uint32_t salt) noexcept
    {
        const uint32_t hash = geo::StrataHash(geo::StrataHash(static_cast<uint32_t>(id) + 0x5bd1e995u) ^ (salt * 0x9E3779B9u));
        return static_cast<double>(hash >> 8u) / 16777216.0;
    }

    double SmoothRange(double low, double high, double value) noexcept
    {
        const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
        return t * t * (3.0 - (2.0 * t));
    }

    double ShareOf(const planet::patch::TerraneFacts& facts, RockFamily family) noexcept
    {
        return facts.FamilyShare[static_cast<size_t>(family)];
    }

    double FoldedShare(double shortening) noexcept
    {
        return 1.0 - SmoothRange(0.35, 0.85, shortening);
    }
}
