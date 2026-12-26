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

    [[nodiscard]] bool IsDue(TimelineListener listener) const noexcept;
    [[nodiscard]] bool AtEnd() const noexcept;
    [[nodiscard]] int32_t Step() const noexcept;
    [[nodiscard]] int32_t StepCount() const noexcept;
    [[nodiscard]] double StepMy() const noexcept;
    [[nodiscard]] double NowMy() const noexcept;
    [[nodiscard]] std::span<const int32_t> DueSteps(TimelineListener listener) const noexcept;

private:
    double stepMy;
    int32_t stepCount;
    int32_t step;
    std::array<std::vector<int32_t>, static_cast<size_t>(TimelineListener::Count)> dueSteps;
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_TIMELINE_HPP
