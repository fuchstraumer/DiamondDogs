#include "ErosionPlanet.hpp"
#include "PlanetConstants.hpp"
#include <cmath>

namespace planet::erosion
{
    double RiverK(double base_k, double stream_n, const PlanetConstants& world) noexcept
    {
        return base_k * std::pow(GravityInEarths(world), stream_n);
    }

    double RiverDepositionG(double deposition_g, double stream_n, const PlanetConstants& world) noexcept
    {
        return deposition_g * std::pow(GravityInEarths(world), stream_n);
    }
}
