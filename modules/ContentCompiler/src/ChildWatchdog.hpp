#pragma once
#ifndef DIAMOND_DOGS_CC_CHILD_WATCHDOG_HPP
#define DIAMOND_DOGS_CC_CHILD_WATCHDOG_HPP
#include <cstdint>

namespace cc::detail
{
    // Decides when a child has run too long. A long gap between two looks counts as one second, so that a laptop that
    // slept, or an app that stopped in a debugger, does not end every child when it continues.
    class ChildWatchdog
    {
    public:
        ChildWatchdog(int32_t timeout_seconds, int64_t now_nanoseconds) noexcept;

        [[nodiscard]] bool IsOver(int64_t now_nanoseconds) noexcept;

    private:
        int64_t remaining{ 0 };
        int64_t lastLook{ 0 };
    };
}

#endif // !DIAMOND_DOGS_CC_CHILD_WATCHDOG_HPP
