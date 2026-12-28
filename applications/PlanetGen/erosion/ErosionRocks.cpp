#include "ErosionRocks.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace
{
    // The middle rock: the geometric mean of the rock at the surface of the two test places (0.47 and 0.55).
    constexpr double k_MiddleRock = 0.5;
}

namespace planet::erosion
{
    double ContrastedStrength(double erodibility, double rock_contrast) noexcept
    {
        return k_MiddleRock * std::pow(erodibility / k_MiddleRock, rock_contrast);
    }

    double CliffAngleDeg(geo::RockFamily family, double patch_deg, double cliff_angles) noexcept
    {
        double tableDeg = patch_deg;

        switch (family)
        {
        case geo::RockFamily::MaficVolcanic:
            tableDeg = 58.0;
            break;
        case geo::RockFamily::FelsicVolcanic:
        case geo::RockFamily::Limestone:
            tableDeg = 55.0;
            break;
        case geo::RockFamily::Granitic:
        case geo::RockFamily::Sandstone:
            tableDeg = 50.0;
            break;
        default:
            break;
        }

        constexpr double k_SteepestDeg = 80.0;
        return std::min(patch_deg + (cliff_angles * (tableDeg - patch_deg)), k_SteepestDeg);
    }

    std::array<float, 4> RockProps(const RockStrength& rock, double rock_contrast) noexcept
    {
        constexpr double k_ToRad = std::numbers::pi / 180.0;
        return
        {
            static_cast<float>(ContrastedStrength(rock.Erodibility, rock_contrast)),
            static_cast<float>(rock.Diffusivity),
            static_cast<float>(std::tan(rock.TalusDeg * k_ToRad)),
            static_cast<float>(std::tan(rock.ScreeDeg * k_ToRad)),
        };
    }

    std::array<float, 4> FillRockProps(double rock_contrast) noexcept
    {
        return RockProps(RockStrength{ 1.20, 1.275, 36.5, 32.0 }, rock_contrast);
    }

    std::array<std::array<float, 4>, k_GradedRockCount> GradedRockProps(double rock_contrast) noexcept
    {
        // Slate and gneiss are inside the ranges of Zondervan et al. 2020. Granulite has no source: it is our estimate, near granite.
        constexpr std::array<RockStrength, k_GradedRockCount> k_Rocks
        {
            RockStrength{ 0.55, 0.75, 44.0, 35.0 },
            RockStrength{ 0.40, 0.75, 44.0, 35.0 },
            RockStrength{ 0.30, 0.75, 45.0, 35.0 },
            RockStrength{ 0.70, 0.90, 40.0, 33.0 },
            RockStrength{ 0.55, 0.75, 44.0, 35.0 },
            RockStrength{ 0.35, 0.75, 45.0, 35.0 },
        };
        std::array<std::array<float, 4>, k_GradedRockCount> props{};

        // SIMD exception (c): six rocks, and tan has no wide form
        for (size_t i = 0u; i < k_Rocks.size(); ++i)
        {
            props[i] = RockProps(k_Rocks[i], rock_contrast);
        }

        return props;
    }
}
