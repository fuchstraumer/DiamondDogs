#include "ClimateTypes.hpp"

namespace planet::climate
{
std::string_view ToString(ClimateError error) noexcept
{
    switch (error)
    {
    case ClimateError::Invalid:
        return "Invalid";
    case ClimateError::Success:
        return "Success";
    case ClimateError::InvalidArguments:
        return "InvalidArguments";
    case ClimateError::InvalidMesh:
        return "InvalidMesh";
    case ClimateError::InvalidDimensions:
        return "InvalidDimensions";
    case ClimateError::DidNotConverge:
        return "DidNotConverge";
    case ClimateError::NonFiniteResult:
        return "NonFiniteResult";
    case ClimateError::NotImplemented:
        return "NotImplemented";
    }

    return "Unknown";
}

std::string_view ToString(FidelityTier tier) noexcept
{
    switch (tier)
    {
    case FidelityTier::Invalid:
        return "Invalid";
    case FidelityTier::Fast:
        return "Fast";
    case FidelityTier::Standard:
        return "Standard";
    case FidelityTier::Deep:
        return "Deep";
    }

    return "Unknown";
}

std::string_view ToString(SpinMode spin) noexcept
{
    switch (spin)
    {
    case SpinMode::Invalid:
        return "Invalid";
    case SpinMode::Free:
        return "Free";
    case SpinMode::LockedToStar:
        return "LockedToStar";
    case SpinMode::LockedToPlanet:
        return "LockedToPlanet";
    }

    return "Unknown";
}

std::string_view ToString(BiosphereMode biosphere) noexcept
{
    switch (biosphere)
    {
    case BiosphereMode::Invalid:
        return "Invalid";
    case BiosphereMode::None:
        return "None";
    case BiosphereMode::Lichen:
        return "Lichen";
    case BiosphereMode::Vascular:
        return "Vascular";
    }

    return "Unknown";
}
}
