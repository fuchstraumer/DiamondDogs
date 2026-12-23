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
    }

    return "Unknown";
}
}
