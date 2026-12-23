#include "OceanClock.hpp"

namespace ocean
{

    void OceanClock::SetPaused(bool paused) noexcept
    {
        this->paused = paused;
    }

    void OceanClock::SetTime(double seconds) noexcept
    {
        // a step in progress would move the time on from here
        stepFramesLeft = 0;
        time = seconds;
        driftPinnedPending = true;
        timeJumpedPending = true;
    }

    void OceanClock::Step(int32_t frame_count, double step_seconds) noexcept
    {
        paused = true;
        stepFramesLeft = frame_count;
        stepIndex = 0;
        stepSeconds = step_seconds;
        stepBaseTime = time;
    }

    ClockTick OceanClock::Advance(double frame_seconds, double time_scale) noexcept
    {
        ClockTick tick{};
        tick.DriftPinned = driftPinnedPending;
        tick.TimeJumped = timeJumpedPending;
        driftPinnedPending = false;
        timeJumpedPending = false;

        if (paused && stepFramesLeft > 0)
        {
            // base + index x step, not an accumulated sum, so N steps from T land exactly on T + N x step
            ++stepIndex;
            --stepFramesLeft;
            time = stepBaseTime + (static_cast<double>(stepIndex) * stepSeconds);
            tick.FoamStep = stepSeconds;
            tick.DriftPinned = true;
        }
        else if (!paused)
        {
            const double scaledSeconds = frame_seconds * time_scale;
            time += scaledSeconds;
            tick.FoamStep = scaledSeconds;
        }

        tick.Time = time;
        return tick;
    }

    double OceanClock::Time() const noexcept
    {
        return time;
    }

    bool OceanClock::Paused() const noexcept
    {
        return paused;
    }

    bool OceanClock::Stepping() const noexcept
    {
        return stepFramesLeft > 0;
    }

}
