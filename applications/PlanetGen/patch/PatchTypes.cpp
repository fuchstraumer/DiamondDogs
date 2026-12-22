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
        }

        return "Unknown";
    }
}
