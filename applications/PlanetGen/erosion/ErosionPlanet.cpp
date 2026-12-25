#include "ErosionPlanet.hpp"
#include "PlanetConstants.hpp"

namespace planet::erosion
{
    double RiverK(double base_k, const PlanetConstants& world) noexcept
    {
        return base_k * GravityInEarths(world);
    }

    double RiverDepositionG(double deposition_g, const PlanetConstants& world) noexcept
    {
        return deposition_g * GravityInEarths(world);
    }
}
