#include "PatchTypes.hpp"

namespace planet::patch
{
    std::string_view ToString(PatchError error) noexcept
    {
        switch (error)
        {
        case PatchError::Invalid:
            return "Invalid";
        case PatchError::Success:
            return "Success";
        case PatchError::IoError:
            return "IoError";
        case PatchError::InvalidMetadata:
            return "InvalidMetadata";
        case PatchError::InvalidFrame:
            return "InvalidFrame";
        case PatchError::InvalidDimensions:
            return "InvalidDimensions";
        case PatchError::MissingField:
            return "MissingField";
        case PatchError::InvalidArguments:
            return "InvalidArguments";
        case PatchError::NoWearMarkers:
            return "NoWearMarkers: the run is older than the markers worn_km, meta_grade and cold_strain, make the planet again";
        }

        return "Unknown";
    }
}
