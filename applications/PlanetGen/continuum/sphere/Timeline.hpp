#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_TIMELINE_HPP
#define DIAMOND_DOGS_PLANETGEN_TIMELINE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// Enum order defines execution priority when multiple listeners trigger on the same step.
enum class TimelineListener : uint8_t
{
    Invalid = 0,
    Checkpoint,    // Captures state before any other listener due on this step executes.
    SlowProcesses, // Sea level, depressions, flexure, rifts, desert clock (only listener that mutates physics).
    SavedFrame,    // Read-only capture.
    Count,
};

/** Manages fixed step sizing, simulation time, and listener schedules for a run. */
class Timeline final
{
public:
    Timeline() noexcept;
    Timeline(double span_my, double longest_step_my);

    /** Schedules listener at step 0, nearest step to each multiple of every_my, and the final step. */
    void Listen(TimelineListener listener, double every_my);
    void Advance() noexcept;
    /** Advances the starting step when resuming from a checkpoint. */
    void StartAt(int32_t first_step) noexcept;
    /** Truncates the run at the step nearest stop_my without altering step size or scheduled due steps. */
    void StopAt(double stop_my) noexcept;

    [[nodiscard]] bool IsDue(TimelineListener listener) const noexcept;
    [[nodiscard]] bool AtEnd() const noexcept;
    [[nodiscard]] int32_t Step() const noexcept;
    [[nodiscard]] int32_t StepCount() const noexcept;
    [[nodiscard]] int32_t LastStep() const noexcept;
    [[nodiscard]] bool StopsEarly() const noexcept;
    [[nodiscard]] double StepMy() const noexcept;
    [[nodiscard]] double NowMy() const noexcept;
    [[nodiscard]] std::span<const int32_t> DueSteps(TimelineListener listener) const noexcept;

private:
    double stepMy;
    int32_t stepCount;
    int32_t lastStep;
    int32_t step;
    std::array<std::vector<int32_t>, static_cast<size_t>(TimelineListener::Count)> dueSteps;
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_TIMELINE_HPP
