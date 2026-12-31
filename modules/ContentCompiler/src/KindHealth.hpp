#pragma once
#ifndef DIAMOND_DOGS_CC_KIND_HEALTH_HPP
#define DIAMOND_DOGS_CC_KIND_HEALTH_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include <atomic>
#include <cstdint>
#include <vector>

namespace cc
{
    // The recent crashes of the outside programs of one kind. The executor thread owns it; workers read BrokenFlag().
    class KindHealth
    {
    public:
        // Returns true if this crash must break the kind. A crash of a kind that is broken already does not count.
        [[nodiscard]] bool NoteCrash(const ChildProcessRules& rules, int64_t now_nanoseconds);
        // Every row that is refused from now on fails with this failure.
        void Break(FailureId refusal_id) noexcept;
        void Reset() noexcept;

        [[nodiscard]] bool IsBroken() const noexcept;
        [[nodiscard]] FailureId Refusal() const noexcept;
        [[nodiscard]] const std::atomic<bool>& BrokenFlag() const noexcept;

    private:
        // Oldest first, and only those inside the window.
        std::vector<int64_t> crashTimes;
        FailureId refusal;
        std::atomic<bool> isBroken{ false };
    };
}

#endif // !DIAMOND_DOGS_CC_KIND_HEALTH_HPP
