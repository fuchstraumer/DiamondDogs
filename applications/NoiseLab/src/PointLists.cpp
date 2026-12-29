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
    if (const noise::CurveParams* const oldCurve = before.As<noise::CurveParams>(); oldCurve != nullptr)
    {
        noise::CurveParams* const curve = static_cast<noise::CurveParams*>(edited.MutableData());

        if (curve->Points.size() == oldCurve->Points.size() + 1 && oldCurve->Points.size() >= 2)
        {
            // Drop the default-appended element and insert the midpoint of the widest Input gap.
            curve->Points.pop_back();
            const size_t gap = WidestGap(curve->Points, [](const noise::ControlPoint& point) { return point.Input; });
            const noise::ControlPoint left = curve->Points[gap];
            const noise::ControlPoint right = curve->Points[gap + 1];
            const noise::ControlPoint middle{ .Input = (left.Input + right.Input) * 0.5f,
                                              .Output = (left.Output + right.Output) * 0.5f };
            curve->Points.insert(curve->Points.begin() + static_cast<std::ptrdiff_t>(gap) + 1, middle);
        }
    }
    else if (const noise::TerraceParams* const oldTerrace = before.As<noise::TerraceParams>(); oldTerrace != nullptr)
    {
        noise::TerraceParams* const terrace = static_cast<noise::TerraceParams*>(edited.MutableData());

        if (terrace->Levels.size() == oldTerrace->Levels.size() + 1 && oldTerrace->Levels.size() >= 2)
        {
            terrace->Levels.pop_back();
            const size_t gap = WidestGap(terrace->Levels, [](float level) { return level; });
            const float middle = (terrace->Levels[gap] + terrace->Levels[gap + 1]) * 0.5f;
            terrace->Levels.insert(terrace->Levels.begin() + static_cast<std::ptrdiff_t>(gap) + 1, middle);
        }
    }
}

}
