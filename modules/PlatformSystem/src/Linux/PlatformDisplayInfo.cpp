#include "PlatformDisplayInfo.hpp"

bool IsHDRSupportedAndEnabled()
{
    return false;
}

DisplayInfo RetrievePlatformPrimaryDisplayInfo() noexcept
{
    return DisplayInfo{};
}
