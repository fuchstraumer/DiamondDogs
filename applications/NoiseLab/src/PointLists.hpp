#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_POINT_LISTS_HPP
#define DIAMOND_DOGS_NOISE_LAB_POINT_LISTS_HPP

namespace cc
{
    class ParamsBox;
}

namespace noise_lab
{

/** For ParameterEdits. The points of a curve and the levels of a terrace must stay in order, and a new element at the end
 * has the value 0, so the node would fail. This puts the new one in the middle of the widest gap instead. */
void PlaceNewPoint(const cc::ParamsBox& before, cc::ParamsBox& edited);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_POINT_LISTS_HPP
