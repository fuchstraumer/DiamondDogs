#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_CLOCK_HPP
#define OCEAN_FFT_LOOM_OCEAN_CLOCK_HPP
#include <cstdint>

namespace ocean
{
    // What one frame of the clock did. The simulation reads Time, the foam step reads FoamStep and DriftPinned
    struct ClockTick
    {
        double Time{ 0.0 };
        // the seconds the foam advances by this frame. 0 while paused
        double FoamStep{ 0.0 };
        // true when a tool set the time or stepped it: the foam then places its drift by Time alone, so that a jump
        // to T and N steps to T sample the foam texture at the same offset
        bool DriftPinned{ false };
        // true on the frame after SetTime: the foam is history, and a replay rebuilds it for the new time
        bool TimeJumped{ false };
    };

    // The simulation time. It runs, pauses, jumps to a commanded time, or takes N exact steps for tools. One
    // Advance per frame; every other call only queues what the next Advance does.
    class OceanClock
    {
    public:
        void SetPaused(bool _paused) noexcept;
        void SetTime(double seconds) noexcept;
        // pauses, then advances by exactly step_seconds on each of the next frame_count frames
        void Step(int32_t frame_count, double step_seconds) noexcept;

        // frame_seconds is the frame's own duration (or the fixed step of a scripted run), before the time scale
        [[nodiscard]] ClockTick Advance(double frame_seconds, double time_scale) noexcept;

        [[nodiscard]] double Time() const noexcept;
        [[nodiscard]] bool Paused() const noexcept;
        [[nodiscard]] bool Stepping() const noexcept;

    private:
        double time{ 0.0 };
        bool paused{ false };
        bool driftPinnedPending{ false };
        bool timeJumpedPending{ false };
        int32_t stepFramesLeft{ 0 };
        int32_t stepIndex{ 0 };
        double stepSeconds{ 0.0 };
        double stepBaseTime{ 0.0 };
    };
}

#endif // !OCEAN_FFT_LOOM_OCEAN_CLOCK_HPP
