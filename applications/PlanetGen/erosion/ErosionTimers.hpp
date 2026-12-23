#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_TIMERS_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_TIMERS_HPP
#include "timing/MonotonicClock.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace planet::erosion
{
    // Where the host spends the wall time of a level. Every stage is on the thread that runs the level.
    enum class HostStage : uint8_t
    {
        Invalid = 0,
        Setup,
        Submit,
        GpuWait,
        Readback,
        Anchor,
        Frames,
        LakeInputs,
        LakeReceivers,
        LakeFlats,
        LakePools,
        LakeSaddles,
        LakeSettle,
        LakeLevels,
        LakeFlood,
        LakeSpillways,
        BareFlood,
        Upload,
        Outputs,
        Count,
    };

    class StageTimes
    {
    public:

        void Add(HostStage stage, int64_t nanoseconds) noexcept;
        [[nodiscard]] int64_t Nanoseconds(HostStage stage) const noexcept;
        // Prints each stage that ran: its total, its share of the total, and its mean per step.
        void Print(std::string_view label, int32_t steps) const;

    private:

        std::array<int64_t, static_cast<size_t>(HostStage::Count)> nanosecondsOf{};
    };

    // Adds the time since the last Begin to its stage, on each Begin and on destruction.
    class StageTimer
    {
    public:

        StageTimer(StageTimes& _times, HostStage _stage) noexcept;
        ~StageTimer();
        StageTimer(const StageTimer&) = delete;
        StageTimer& operator=(const StageTimer&) = delete;

        void Begin(HostStage _stage) noexcept;
        // Ends the current stage. The time until the next Begin belongs to no stage of this timer.
        void Pause() noexcept;

    private:

        StageTimes& times;
        foundation::Stopwatch watch;
        HostStage stage;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_TIMERS_HPP
