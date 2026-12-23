#include "TerraneStrata.hpp"
#include "PatchTypes.hpp"
#include "geo/Healpix.hpp"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>

namespace
{
    using geo::RockFamily;

    constexpr double k_RadToDeg{ 180.0 / std::numbers::pi };
    constexpr double k_DegToRad{ std::numbers::pi / 180.0 };
    constexpr float k_CrustKm{ 20.0f };
    // a shallow sea over continental crust, and low dry land
    constexpr float k_ShelfTopKm{ 0.05f };
    constexpr float k_ShelfFloorKm{ -0.6f };
    constexpr float k_LowlandKm{ 0.7f };
    constexpr float k_WarmLatDeg{ 35.0f };
    constexpr float k_DesertLatDeg{ 15.0f };
    // sediment that lasts, in metres per My: a platform sea, and dune and river sand on dry land
    constexpr double k_ShelfMPerMy{ 40.0 };
    constexpr double k_DesertMPerMy{ 3.0 };
    constexpr double k_MostDepositedM{ 3500.0 };
    constexpr double k_SeamHalfWidthM{ 2500.0 };
    constexpr double k_PeakDamageFull{ 1.5 };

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
    // a number in [0, 1) from the terrane's id
    [[nodiscard]] double Pick(int32_t id, uint32_t salt) noexcept;
    [[nodiscard]] double SmoothRange(double low, double high, double value) noexcept;
    [[nodiscard]] double ShareOf(const planet::patch::TerraneFacts& facts, RockFamily family) noexcept;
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

    TerranePastBuilder::TerranePastBuilder(uint32_t healpix_order) :
        absLatDeg(geo::HealpixPixelCount(healpix_order)),
        sums(k_TerraneIdCount),
        frameCells(k_TerraneIdCount, 0.0),
        frameSums(k_TerraneIdCount)
    {
        for (size_t cell = 0u; cell < absLatDeg.size(); ++cell)
        {
            const math::Double3 center = geo::HealpixPixelCenter(cell, healpix_order);
            absLatDeg[cell] = static_cast<float>(std::abs(std::asin(std::clamp(center.z, -1.0, 1.0))) * k_RadToDeg);
        }
    }

    void TerranePastBuilder::AddFrame(std::span<const float> terrane_id,
                                      std::span<const float> thickness_km,
                                      std::span<const float> elevation_km,
                                      double sea_level_km,
                                      double span_my)
    {
        std::ranges::fill(frameCells, 0.0);
        std::ranges::fill(frameSums, TerranePast{});
        const float seaKm = static_cast<float>(sea_level_km);

        for (size_t cell = 0u; cell < absLatDeg.size(); ++cell)
        {
            if (thickness_km[cell] <= k_CrustKm)
            {
                continue;
            }

            const size_t id = static_cast<size_t>(terrane_id[cell]);
            const float heightKm = elevation_km[cell] - seaKm;
            const float latDeg = absLatDeg[cell];
            const bool isShelf = heightKm < k_ShelfTopKm && heightKm > k_ShelfFloorKm;
            const bool isDesert = heightKm >= k_ShelfTopKm && heightKm < k_LowlandKm && latDeg > k_DesertLatDeg && latDeg < k_WarmLatDeg;
            TerranePast& past = frameSums[id];
            frameCells[id] += 1.0;
            past.ShelfMy += isShelf ? 1.0 : 0.0;
            past.WarmShelfMy += (isShelf && latDeg < k_WarmLatDeg) ? 1.0 : 0.0;
            past.DesertMy += isDesert ? 1.0 : 0.0;
        }

        for (size_t id = 0u; id < k_TerraneIdCount; ++id)
        {
            if (frameCells[id] > 0.0)
            {
                const double weight = span_my / frameCells[id];
                sums[id].ShelfMy += weight * frameSums[id].ShelfMy;
                sums[id].WarmShelfMy += weight * frameSums[id].WarmShelfMy;
                sums[id].DesertMy += weight * frameSums[id].DesertMy;
            }
        }
    }

    std::vector<TerranePast> TerranePastBuilder::Finish() const
    {
        return sums;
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
            fact.FoldShortening *= (fact.Cells > 0) ? inverse : 1.0;

            for (double& share : fact.FamilyShare)
            {
                share *= inverse;
            }

            const bool hasAxis = std::hypot(strike[slot][0], strike[slot][1]) > 1.0e-9;
            const double angle = hasAxis ? (0.5 * std::atan2(strike[slot][1], strike[slot][0])) : (std::numbers::pi * Pick(fact.Id, 1u));
            fact.FoldAxis = { std::cos(angle), std::sin(angle) };

            if (!frame.TerranePasts.empty())
            {
                fact.Past = frame.TerranePasts[static_cast<size_t>(fact.Id)];
            }
        }

        return facts;
    }

    TerraneStack BuildTerraneStack(const TerraneFacts& facts)
    {
        const int32_t id = facts.Id;
        // 0 on a quiet platform, 1 in a mountain belt
        const double folded = 1.0 - SmoothRange(0.35, 0.85, facts.FoldShortening);
        const double broken = std::clamp(facts.PeakDamage / k_PeakDamageFull, 0.0, 1.0);
        const double tiltDeg = 0.05 + (0.5 * Pick(id, 3u) * Pick(id, 3u));
        const double tiltAngle = 2.0 * std::numbers::pi * Pick(id, 4u);
        const double tilt = std::tan(tiltDeg * k_DegToRad);
        const double thickScale = std::exp2(1.2 * (Pick(id, 5u) - 0.5));

        TerraneStack out{};
        out.Facts = facts;
        out.Kind = PickKind(facts);
        out.DepositedM = std::min((k_ShelfMPerMy * facts.Past.ShelfMy) + (k_DesertMPerMy * facts.Past.DesertMy), k_MostDepositedM);

        geo::StrataStack& stack = out.Stack;
        double periodM = 0.0;

        for (const LayerRecipe& recipe : RecipeOf(out.Kind))
        {
            stack.Layers[stack.LayerCount] = MakeLayer(recipe, thickScale * std::lerp(0.75, 1.3, Pick(id, 16u + stack.LayerCount)));
            periodM += stack.Layers[stack.LayerCount].Thickness_m;
            ++stack.LayerCount;
        }

        out.Params = geo::StrataParams
        {
            .FoldAxis = facts.FoldAxis,
            .Dip = { tilt * std::cos(tiltAngle), tilt * std::sin(tiltAngle) },
            .Datum_m = (1000.0 * facts.ElevationKm) + (periodM * Pick(id, 6u)),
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

        // The basement: the planet's most common deep rock, and the next one in bands along the folds.
        constexpr std::array<RockFamily, 5> k_DeepRocks{ RockFamily::Granitic, RockFamily::Metamorphic, RockFamily::ShaleSlate, RockFamily::MaficVolcanic, RockFamily::FelsicVolcanic };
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

        return out;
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

        const auto isLand = [&](int32_t x, int32_t y) -> bool
        {
            return ocean.empty() || ocean[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] <= 0.5f;
        };

        const auto idAt = [&](int32_t x, int32_t y) -> float
        {
            return terrane_id[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)];
        };

        for (int32_t y = 0; y < height; ++y)
        {
            for (int32_t x = 0; x < width; ++x)
            {
                const float own = idAt(x, y);
                int32_t nearest2 = std::numeric_limits<int32_t>::max();

                for (int32_t oy = std::max(y - reach, 0); oy <= std::min(y + reach, height - 1); ++oy)
                {
                    for (int32_t ox = std::max(x - reach, 0); ox <= std::min(x + reach, width - 1); ++ox)
                    {
                        if (idAt(ox, oy) != own && isLand(ox, oy))
                        {
                            nearest2 = std::min(nearest2, ((ox - x) * (ox - x)) + ((oy - y) * (oy - y)));
                        }
                    }
                }

                if (nearest2 != std::numeric_limits<int32_t>::max() && isLand(x, y))
                {
                    // the seam runs between the two cells
                    const double distance = (std::sqrt(static_cast<double>(nearest2)) - 0.5) * dx_m / halfWidthM;
                    factors[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = static_cast<float>(1.0 + (strength * std::exp(-distance * distance)));
                }
            }
        }

        return factors;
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

        if (facts.Past.DesertMy > facts.Past.ShelfMy)
        {
            return StackKind::RedBeds;
        }

        return (facts.Past.WarmShelfMy > 0.5 * facts.Past.ShelfMy) ? StackKind::CarbonatePlatform : StackKind::ColdShelf;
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
}
