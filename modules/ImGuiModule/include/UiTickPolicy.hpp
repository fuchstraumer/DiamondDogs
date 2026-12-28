#pragma once
#ifndef DIAMOND_DOGS_UI_TICK_POLICY_HPP
#define DIAMOND_DOGS_UI_TICK_POLICY_HPP
#include <cstdint>
#include <limits>

// When the UI runs a tick (ImGui frame plus UI draw). No ImGui here: the caller reads the signals, so the rule tests
// with no window. The README of ImGuiModule, "UI ticks", explains it.

/** @brief Why a UI tick runs. None: this frame runs no ImGui and no UI draw */
enum class UiTickReason : uint8_t
{
    None,
    Forced,
    Input,
    Animating,
    Idle,
};

/** @brief What the caller saw since the last UI tick */
struct UiTickSignals
{
    /** @brief A capture, a dropped UI frame, or anything else that must show this frame */
    bool Forced{ false };
    /** @brief A mouse, key, wheel, focus or resize event waits */
    bool Input{ false };
    /** @brief The last tick had an active item, a moving window, or a changed value */
    bool Animating{ false };
};

struct UiTickIntervals
{
    int64_t AnimatingNs{ 0 };
    int64_t IdleNs{ 0 };
};

struct UiTickCounts
{
    int32_t Frames{ 0 };
    int32_t Forced{ 0 };
    int32_t Input{ 0 };
    int32_t Animating{ 0 };
    int32_t Idle{ 0 };
};

class UiTickPolicy
{
public:
    // 60 Hz while something animates, 4 Hz idle
    static constexpr UiTickIntervals k_DefaultIntervals{ .AnimatingNs = 16'666'667, .IdleNs = 250'000'000 };

    explicit UiTickPolicy(const UiTickIntervals& tick_intervals) noexcept :
        intervals{ tick_intervals }
    {
    }

    /** @brief Decides for one frame. Changes nothing: call MarkTicked when the tick ran */
    [[nodiscard]] UiTickReason Decide(const UiTickSignals& signals, int64_t now_ns) const noexcept
    {
        if (signals.Forced)
        {
            return UiTickReason::Forced;
        }

        if (signals.Input)
        {
            return UiTickReason::Input;
        }

        // the first frame always ticks
        if (lastTickNs == k_NoTick)
        {
            return UiTickReason::Idle;
        }

        const int64_t elapsed = now_ns - lastTickNs;

        if (signals.Animating && elapsed >= intervals.AnimatingNs)
        {
            return UiTickReason::Animating;
        }

        if (elapsed >= intervals.IdleNs)
        {
            return UiTickReason::Idle;
        }

        return UiTickReason::None;
    }

    /** @brief Counts one frame. A reason other than None also records the tick time */
    void MarkFrame(UiTickReason reason, int64_t now_ns) noexcept
    {
        ++counts.Frames;

        switch (reason)
        {
        case UiTickReason::None:
            return;
        case UiTickReason::Forced:
            ++counts.Forced;
            break;
        case UiTickReason::Input:
            ++counts.Input;
            break;
        case UiTickReason::Animating:
            ++counts.Animating;
            break;
        case UiTickReason::Idle:
            ++counts.Idle;
            break;
        }

        lastTickNs = now_ns;
    }

    [[nodiscard]] const UiTickCounts& Counts() const noexcept
    {
        return counts;
    }

private:
    static constexpr int64_t k_NoTick = std::numeric_limits<int64_t>::min();

    UiTickIntervals intervals;
    UiTickCounts counts{};
    int64_t lastTickNs{ k_NoTick };
};

#endif // !DIAMOND_DOGS_UI_TICK_POLICY_HPP
