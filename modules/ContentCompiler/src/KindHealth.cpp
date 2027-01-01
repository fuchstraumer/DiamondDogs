#include "KindHealth.hpp"
#include <iterator>

namespace cc
{
    bool KindHealth::NoteCrash(const ChildProcessRules& rules, int64_t now_nanoseconds)
    {
        constexpr int64_t k_NanosecondsPerSecond = 1'000'000'000;

        if (IsBroken())
        {
            return false;
        }

        const int64_t windowStart = now_nanoseconds - rules.CrashWindowSeconds * k_NanosecondsPerSecond;

        std::erase_if(crashTimes, [windowStart](int64_t time)
        {
            return time < windowStart;
        });
        crashTimes.push_back(now_nanoseconds);

        return std::ssize(crashTimes) >= rules.MaxCrashes;
    }

    // relaxed in all of these: the flag publishes no other memory
    void KindHealth::Break(FailureId refusal_id) noexcept
    {
        refusal = refusal_id;
        isBroken.store(true, std::memory_order_relaxed);
    }

    void KindHealth::Reset() noexcept
    {
        crashTimes.clear();
        refusal = FailureId{};
        isBroken.store(false, std::memory_order_relaxed);
    }

    bool KindHealth::IsBroken() const noexcept
    {
        return isBroken.load(std::memory_order_relaxed);
    }

    FailureId KindHealth::Refusal() const noexcept
    {
        return refusal;
    }

    const std::atomic<bool>& KindHealth::BrokenFlag() const noexcept
    {
        return isBroken;
    }
}
