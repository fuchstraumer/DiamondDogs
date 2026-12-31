#include "ChildWatchdog.hpp"
#include <algorithm>

namespace
{
    constexpr int64_t k_NanosecondsPerSecond = 1'000'000'000;
}

namespace cc::detail
{
    ChildWatchdog::ChildWatchdog(int32_t timeout_seconds, int64_t now_nanoseconds) noexcept :
        remaining{ timeout_seconds * k_NanosecondsPerSecond },
        lastLook{ now_nanoseconds }
    {
    }

    bool ChildWatchdog::IsOver(int64_t now_nanoseconds) noexcept
    {
        remaining -= std::min(now_nanoseconds - lastLook, k_NanosecondsPerSecond);
        lastLook = now_nanoseconds;

        return remaining <= 0;
    }
}
