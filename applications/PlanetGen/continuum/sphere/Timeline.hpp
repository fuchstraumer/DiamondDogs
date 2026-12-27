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

// The order of the values is the order of work when several are due at one moment.
enum class TimelineListener : uint8_t
{
    Invalid = 0,
    Checkpoint,    // writes the state before anything else that is due
    SlowProcesses, // sea level, basins, plate bending and rifts: the only listener that changes the planet
    SavedFrame,    // only watches
    Count,
};

/** Owns the time of a run: the step length, the time now, and the steps at which each listener is due. README, "The
 * timeline". */
class Timeline final
{
public:
    Timeline() noexcept;
    Timeline(double span_my, double longest_step_my);

    /** Makes a listener due at the start, at the step nearest to each multiple of every_my, and at the end. */
    void Listen(TimelineListener listener, double every_my);
    void Advance() noexcept;
    /** Starts at a later step, for a run that goes on from a checkpoint. */
    void StartAt(int32_t first_step) noexcept;
    /** Ends the run at the step nearest to stop_my. The length of the step and all due times stay as they are. */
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
