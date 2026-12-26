#include "Timeline.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

Timeline::Timeline() noexcept :
    stepMy{ 0.0 },
    stepCount{ 0 },
    step{ 0 },
    dueSteps{}
{
}

Timeline::Timeline(double span_my, double longest_step_my) :
    stepMy{ longest_step_my },
    stepCount{ std::max(1, static_cast<int32_t>(std::round(span_my / longest_step_my))) },
    step{ 0 },
    dueSteps{}
{
}

void Timeline::Listen(TimelineListener listener, double every_my)
{
    const double spanMy = static_cast<double>(stepCount) * stepMy;
    const int32_t count = std::max(1, static_cast<int32_t>(std::floor((spanMy / every_my) + 1.0e-6)));
    std::vector<int32_t>& due = dueSteps[static_cast<size_t>(listener)];
    due.clear();
    due.reserve(static_cast<size_t>(count) + 2u);

    for (int32_t i = 0; i <= count; ++i)
    {
        const double nearest = std::round(static_cast<double>(i) * every_my / stepMy);
        const int32_t dueStep = std::clamp(static_cast<int32_t>(nearest), 0, stepCount);

        if (due.empty() || due.back() != dueStep)
        {
            due.push_back(dueStep);
        }
    }

    if (due.back() != stepCount)
    {
        due.push_back(stepCount);
    }
}

void Timeline::Advance() noexcept
{
    ++step;
}

bool Timeline::IsDue(TimelineListener listener) const noexcept
{
    return std::ranges::binary_search(dueSteps[static_cast<size_t>(listener)], step);
}

bool Timeline::AtEnd() const noexcept
{
    return step >= stepCount;
}

int32_t Timeline::Step() const noexcept
{
    return step;
}

int32_t Timeline::StepCount() const noexcept
{
    return stepCount;
}

double Timeline::StepMy() const noexcept
{
    return stepMy;
}

double Timeline::NowMy() const noexcept
{
    return static_cast<double>(step) * stepMy;
}

std::span<const int32_t> Timeline::DueSteps(TimelineListener listener) const noexcept
{
    return dueSteps[static_cast<size_t>(listener)];
}

}
