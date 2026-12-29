#include "PointLists.hpp"
#include "NoiseKinds.hpp"
#include "ParamsBox.hpp"
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace noise_lab
{

namespace
{
    // The index of the first of the two elements around the widest gap. The list has two elements or more.
    template<typename T, typename Position>
    [[nodiscard]] size_t WidestGap(const std::vector<T>& elements, Position position)
    {
        size_t widest = 0;

        for (size_t index = 1; index + 1 < elements.size(); ++index)
        {
            const float gap = position(elements[index + 1]) - position(elements[index]);

            if (gap > position(elements[widest + 1]) - position(elements[widest]))
            {
                widest = index;
            }
        }

        return widest;
    }
}

void PlaceNewPoint(const cc::ParamsBox& before, cc::ParamsBox& edited)
{
    if (const noise::CurveParams* const curve = before.As<noise::CurveParams>(); curve != nullptr)
    {
        if (edited.As<noise::CurveParams>()->Points.size() == curve->Points.size() + 1 && curve->Points.size() >= 2)
        {
            noise::CurveParams changed = *curve;
            const size_t gap = WidestGap(changed.Points, [](const noise::ControlPoint& point) { return point.Input; });
            const noise::ControlPoint left = changed.Points[gap];
            const noise::ControlPoint right = changed.Points[gap + 1];
            const noise::ControlPoint middle{ .Input = (left.Input + right.Input) * 0.5f,
                                              .Output = (left.Output + right.Output) * 0.5f };
            changed.Points.insert(changed.Points.begin() + static_cast<std::ptrdiff_t>(gap) + 1, middle);
            edited = cc::ParamsBox::Make(std::move(changed));
        }
    }
    else if (const noise::TerraceParams* const terrace = before.As<noise::TerraceParams>(); terrace != nullptr)
    {
        if (edited.As<noise::TerraceParams>()->Levels.size() == terrace->Levels.size() + 1 && terrace->Levels.size() >= 2)
        {
            noise::TerraceParams changed = *terrace;
            const size_t gap = WidestGap(changed.Levels, [](float level) { return level; });
            const float middle = (changed.Levels[gap] + changed.Levels[gap + 1]) * 0.5f;
            changed.Levels.insert(changed.Levels.begin() + static_cast<std::ptrdiff_t>(gap) + 1, middle);
            edited = cc::ParamsBox::Make(std::move(changed));
        }
    }
}

}
