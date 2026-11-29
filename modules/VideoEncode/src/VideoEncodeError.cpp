#include "VideoEncodeError.hpp"
#include <string_view>

namespace video
{
    std::string_view ToString(EncodeError error) noexcept
    {
        switch (error)
        {
        case EncodeError::Invalid:
            return "Invalid";
        case EncodeError::Success:
            return "Success";
        case EncodeError::NoEncodeQueue:
            return "NoEncodeQueue";
        case EncodeError::InvalidConfig:
            return "InvalidConfig";
        case EncodeError::ProfileUnsupported:
            return "ProfileUnsupported";
        case EncodeError::ExtentUnsupported:
            return "ExtentUnsupported";
        case EncodeError::LevelUnsupported:
            return "LevelUnsupported";
        case EncodeError::FormatUnsupported:
            return "FormatUnsupported";
        case EncodeError::RateControlUnsupported:
            return "RateControlUnsupported";
        case EncodeError::QpOutOfRange:
            return "QpOutOfRange";
        case EncodeError::QualityLevelOutOfRange:
            return "QualityLevelOutOfRange";
        case EncodeError::ReferencesUnsupported:
            return "ReferencesUnsupported";
        case EncodeError::SessionCreationFailed:
            return "SessionCreationFailed";
        case EncodeError::SessionMemoryFailed:
            return "SessionMemoryFailed";
        case EncodeError::ParametersCreationFailed:
            return "ParametersCreationFailed";
        case EncodeError::HeaderReadbackFailed:
            return "HeaderReadbackFailed";
        case EncodeError::ResourceCreationFailed:
            return "ResourceCreationFailed";
        case EncodeError::CommandSetupFailed:
            return "CommandSetupFailed";
        case EncodeError::WrongSourceSlot:
            return "WrongSourceSlot";
        case EncodeError::SubmitFailed:
            return "SubmitFailed";
        case EncodeError::WaitFailed:
            return "WaitFailed";
        case EncodeError::BitstreamOverflow:
            return "BitstreamOverflow";
        case EncodeError::EncodeFailed:
            return "EncodeFailed";
        case EncodeError::SinkFailed:
            return "SinkFailed";
        default:
            return "Unknown";
        }
    }
}
