#include "CellSplit.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "math/MathWide.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace continuum::sphere
{

namespace
{
    using math::FloatVector8;
    using math::IntVector8;
    using math::VectorMask8;

    constexpr int32_t k_Lanes = 8;
    // Crust thinner than this has no meaningful share of anything
    constexpr float k_ThinnestCrustKm = 0.01f;
    // Below this part of a well-placed set of neighbours, they lie on one line and give no slope
    constexpr float k_FlattestSpread = 1.0e-3f;

    using ChildValues = std::array<FloatVector8, 4>;

    // Two axes along the children. A slope is a rise along each axis.
    struct ParentGeometry
    {
        ChildValues ChildA;
        ChildValues ChildB;
        ChildValues NeighborA;
        ChildValues NeighborB;
    };

    struct NeighborValues
    {
        ChildValues Values;
        std::array<VectorMask8, 4> Counts;
    };

    using Axis = std::array<FloatVector8, 3>;

    [[nodiscard]] IntVector8 ParentLanes(int32_t first_parent) noexcept;
    [[nodiscard]] IntVector8 ChildLanes(IntVector8 parents, int32_t child) noexcept;
    [[nodiscard]] FloatVector8 GatherComponent(std::span<const float> values,
                                               IntVector8 cells,
                                               int32_t component_count,
                                               int32_t component) noexcept;
    void ScatterComponent(FloatVector8 values,
                          IntVector8 cells,
                          int32_t component_count,
                          int32_t component,
                          std::span<float> out_values) noexcept;
    [[nodiscard]] std::array<IntVector8, 4> NeighborLanes(const SphereMeshData& mesh,
                                                          IntVector8 parents) noexcept;
    [[nodiscard]] Axis GatherDirection(const SphereMeshData& mesh, IntVector8 cells) noexcept;
    [[nodiscard]] FloatVector8 Dot(const Axis& a, const Axis& b) noexcept;
    [[nodiscard]] ParentGeometry MeasureParents(const SplitMeshes& meshes,
                                                IntVector8 parents,
                                                const std::array<IntVector8, 4>& neighbors) noexcept;
    // child_weights: how much of the parent's amount lies in each child
    [[nodiscard]] ChildValues ValuesOnLimitedPlane(const ParentGeometry& geometry,
                                                   FloatVector8 parent,
                                                   const NeighborValues& neighbors,
                                                   const ChildValues& child_weights) noexcept;
}

void SplitValues(const SplitMeshes& meshes,
                 int32_t component_count,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept
{
    const FloatVector8 one = FloatVector8::Replicate(1.0f);
    const ChildValues equalWeights{ one, one, one, one };
    const VectorMask8 always = one.CompareEqual(one);

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const IntVector8 cells = ParentLanes(first);
        const std::array<IntVector8, 4> neighbors = NeighborLanes(meshes.Coarse, cells);
        const ParentGeometry geometry = MeasureParents(meshes, cells, neighbors);

        for (int32_t component = 0; component < component_count; ++component)
        {
            NeighborValues around{};

            for (size_t k = 0u; k < 4u; ++k)
            {
                around.Values[k] = GatherComponent(parents, neighbors[k], component_count, component);
                around.Counts[k] = always;
            }

            const FloatVector8 parent = GatherComponent(parents, cells, component_count, component);
            const ChildValues children = ValuesOnLimitedPlane(geometry, parent, around, equalWeights);

            for (int32_t child = 0; child < 4; ++child)
            {
                ScatterComponent(children[static_cast<size_t>(child)],
                                 ChildLanes(cells, child),
                                 component_count,
                                 component,
                                 out_children);
            }
        }
    }
}

void SplitShares(const SplitMeshes& meshes,
                 std::span<const float> parent_thickness,
                 std::span<const float> child_thickness,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept
{
    const FloatVector8 thinnest = FloatVector8::Replicate(k_ThinnestCrustKm);

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const IntVector8 cells = ParentLanes(first);
        const std::array<IntVector8, 4> neighbors = NeighborLanes(meshes.Coarse, cells);
        const ParentGeometry geometry = MeasureParents(meshes, cells, neighbors);
        NeighborValues around{};

        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatVector8 thickness = GatherComponent(parent_thickness, neighbors[k], 1, 0);
            around.Counts[k] = thickness.CompareGreater(thinnest);
            around.Values[k] = GatherComponent(parents, neighbors[k], 1, 0) / thickness.Max(thinnest);
        }

        ChildValues childThickness{};

        for (int32_t child = 0; child < 4; ++child)
        {
            const IntVector8 childCells = ChildLanes(cells, child);
            childThickness[static_cast<size_t>(child)] = GatherComponent(child_thickness, childCells, 1, 0);
        }

        const FloatVector8 thickness = GatherComponent(parent_thickness, cells, 1, 0);
        const FloatVector8 amount = GatherComponent(parents, cells, 1, 0);
        const FloatVector8 share = amount / thickness.Max(thinnest);
        const ChildValues shares = ValuesOnLimitedPlane(geometry, share, around, childThickness);
        const VectorMask8 hasCrust = thickness.CompareGreater(thinnest);

        for (int32_t child = 0; child < 4; ++child)
        {
            const size_t c = static_cast<size_t>(child);
            const FloatVector8 childAmount = Select(hasCrust, amount, shares[c] * childThickness[c]);
            ScatterComponent(childAmount, ChildLanes(cells, child), 1, 0, out_children);
        }
    }
}

void SplitOceanState(const SplitMeshes& meshes,
                     std::span<const float> parent_thickness,
                     std::span<const float> child_thickness,
                     std::span<const float> parents,
                     std::span<float> out_children) noexcept
{
    const FloatVector8 one = FloatVector8::Replicate(1.0f);
    const FloatVector8 zero = FloatVector8::Zero();
    const ChildValues equalWeights{ one, one, one, one };
    const FloatVector8 thickestSeaFloor = FloatVector8::Replicate(static_cast<float>(k_SeaBasinThickKm));

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const IntVector8 cells = ParentLanes(first);
        const std::array<IntVector8, 4> neighbors = NeighborLanes(meshes.Coarse, cells);
        const ParentGeometry geometry = MeasureParents(meshes, cells, neighbors);
        const FloatVector8 thickness = GatherComponent(parent_thickness, cells, 1, 0);
        const VectorMask8 parentIsSeaFloor = thickness.CompareLessOrEqual(thickestSeaFloor);
        NeighborValues around{};
        FloatVector8 floorCount = zero;

        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatVector8 neighborThickness = GatherComponent(parent_thickness, neighbors[k], 1, 0);
            around.Counts[k] = neighborThickness.CompareLessOrEqual(thickestSeaFloor);
            floorCount = floorCount + Select(around.Counts[k], zero, one);
        }

        for (int32_t component = 0; component < 2; ++component)
        {
            FloatVector8 floorSum = zero;

            for (size_t k = 0u; k < 4u; ++k)
            {
                around.Values[k] = GatherComponent(parents, neighbors[k], 2, component);
                floorSum = floorSum + Select(around.Counts[k], zero, around.Values[k]);
            }

            const FloatVector8 parent = GatherComponent(parents, cells, 2, component);
            const ChildValues onFloor = ValuesOnLimitedPlane(geometry, parent, around, equalWeights);
            // New sea floor beside a continent: like the floor around it, or age 0 where there is none
            const FloatVector8 besideContinent = floorSum / floorCount.Max(one);

            for (int32_t child = 0; child < 4; ++child)
            {
                const IntVector8 childCells = ChildLanes(cells, child);
                const FloatVector8 childThickness = GatherComponent(child_thickness, childCells, 1, 0);
                const VectorMask8 childIsSeaFloor = childThickness.CompareLessOrEqual(thickestSeaFloor);
                const FloatVector8 floorValue =
                    Select(parentIsSeaFloor, besideContinent, onFloor[static_cast<size_t>(child)]);
                const FloatVector8 continentValue = Select(parentIsSeaFloor, parent, zero);
                const FloatVector8 value = Select(childIsSeaFloor, continentValue, floorValue);
                ScatterComponent(value, childCells, 2, component, out_children);
            }
        }
    }
}

void ProjectVelocitiesToGround(const SphereMeshData& mesh, std::span<float> velocities) noexcept
{
    for (int32_t first = 0; first < mesh.CellCount; first += k_Lanes)
    {
        const IntVector8 cells = ParentLanes(first);
        const Axis up = GatherDirection(mesh, cells);
        Axis velocity{};

        for (int32_t axis = 0; axis < 3; ++axis)
        {
            velocity[static_cast<size_t>(axis)] = GatherComponent(velocities, cells, 4, axis);
        }

        const FloatVector8 outward = Dot(velocity, up);

        for (int32_t axis = 0; axis < 3; ++axis)
        {
            const size_t a = static_cast<size_t>(axis);
            ScatterComponent(velocity[a] - (outward * up[a]), cells, 4, axis, velocities);
        }
    }
}

void SeaFloorHeights(std::span<const float> thickness,
                     std::span<const float> ocean_state,
                     std::span<float> out_heights) noexcept
{
    // ArcDepositCS stops the sinking at this age
    const FloatVector8 oldestSinking = FloatVector8::Replicate(90.0f);
    const FloatVector8 ridge = FloatVector8::Replicate(static_cast<float>(k_RidgeElevationKm));
    const FloatVector8 sink = FloatVector8::Replicate(static_cast<float>(-k_SeaFloorSinkKmPerRootMy));
    const FloatVector8 thickestSeaFloor = FloatVector8::Replicate(static_cast<float>(k_SeaBasinThickKm));
    const FloatVector8 zero = FloatVector8::Zero();

    for (int32_t first = 0; first < static_cast<int32_t>(thickness.size()); first += k_Lanes)
    {
        const IntVector8 cells = ParentLanes(first);
        const FloatVector8 age = GatherComponent(ocean_state, cells, 2, 0).Max(zero).Min(oldestSinking);
        const VectorMask8 isSeaFloor =
            GatherComponent(thickness, cells, 1, 0).CompareLessOrEqual(thickestSeaFloor);
        const FloatVector8 height = age.Sqrt().MultiplyAdd(sink, ridge);
        ScatterComponent(Select(isSeaFloor, zero, height), cells, 1, 0, out_heights);
    }
}

namespace
{
    IntVector8 ParentLanes(int32_t first_parent) noexcept
    {
        constexpr std::array<int32_t, 8> k_LaneOffsets{ 0, 1, 2, 3, 4, 5, 6, 7 };
        return IntVector8::Replicate(first_parent) + IntVector8::Load(k_LaneOffsets.data());
    }

    IntVector8 ChildLanes(IntVector8 parents, int32_t child) noexcept
    {
        return parents.ShiftLeft(2) + IntVector8::Replicate(child);
    }

    FloatVector8 GatherComponent(std::span<const float> values,
                                 IntVector8 cells,
                                 int32_t component_count,
                                 int32_t component) noexcept
    {
        const IntVector8 at =
            (cells * IntVector8::Replicate(component_count)) + IntVector8::Replicate(component);
        return FloatVector8::Gather(values.data(), at);
    }

    void ScatterComponent(FloatVector8 values,
                          IntVector8 cells,
                          int32_t component_count,
                          int32_t component,
                          std::span<float> out_values) noexcept
    {
        const IntVector8 at =
            (cells * IntVector8::Replicate(component_count)) + IntVector8::Replicate(component);
        values.Scatter(out_values.data(), at);
    }

    std::array<IntVector8, 4> NeighborLanes(const SphereMeshData& mesh, IntVector8 parents) noexcept
    {
        const int32_t* const neighbors = reinterpret_cast<const int32_t*>(mesh.CellNbrs.data());
        const IntVector8 firstSlot = parents.ShiftLeft(2);
        return std::array<IntVector8, 4>
        {
            IntVector8::Gather(neighbors, firstSlot),
            IntVector8::Gather(neighbors, firstSlot + IntVector8::Replicate(1)),
            IntVector8::Gather(neighbors, firstSlot + IntVector8::Replicate(2)),
            IntVector8::Gather(neighbors, firstSlot + IntVector8::Replicate(3)),
        };
    }

    Axis GatherDirection(const SphereMeshData& mesh, IntVector8 cells) noexcept
    {
        return Axis
        {
            GatherComponent(mesh.CellPos, cells, 4, 0),
            GatherComponent(mesh.CellPos, cells, 4, 1),
            GatherComponent(mesh.CellPos, cells, 4, 2),
        };
    }

    FloatVector8 Dot(const Axis& a, const Axis& b) noexcept
    {
        return a[0].MultiplyAdd(b[0], a[1].MultiplyAdd(b[1], a[2] * b[2]));
    }

    ParentGeometry MeasureParents(const SplitMeshes& meshes,
                                  IntVector8 parents,
                                  const std::array<IntVector8, 4>& neighbors) noexcept
    {
        // Lengths in cells of the parent, so that the products below stay near 1
        const FloatVector8 toCells =
            FloatVector8::Replicate(static_cast<float>(meshes.Coarse.RadiusKm / meshes.Coarse.DxKm));
        const FloatVector8 quarter = FloatVector8::Replicate(0.25f);
        const Axis parentPlace = GatherDirection(meshes.Coarse, parents);
        std::array<Axis, 4> children{};
        std::array<Axis, 4> around{};

        for (int32_t child = 0; child < 4; ++child)
        {
            const size_t c = static_cast<size_t>(child);
            children[c] = GatherDirection(meshes.Fine, ChildLanes(parents, child));
            around[c] = GatherDirection(meshes.Coarse, neighbors[c]);
        }

        Axis alongA{};
        Axis alongB{};

        for (size_t axis = 0u; axis < 3u; ++axis)
        {
            const FloatVector8 sum =
                (children[0][axis] + children[1][axis]) + (children[2][axis] + children[3][axis]);
            const FloatVector8 middle = sum * quarter;

            for (size_t c = 0u; c < 4u; ++c)
            {
                children[c][axis] = (children[c][axis] - middle) * toCells;
                around[c][axis] = (around[c][axis] - parentPlace[axis]) * toCells;
            }

            alongA[axis] = (children[1][axis] + children[3][axis]) - (children[0][axis] + children[2][axis]);
            alongB[axis] = (children[2][axis] + children[3][axis]) - (children[0][axis] + children[1][axis]);
        }

        ParentGeometry geometry{};

        for (size_t c = 0u; c < 4u; ++c)
        {
            geometry.ChildA[c] = Dot(children[c], alongA);
            geometry.ChildB[c] = Dot(children[c], alongB);
            geometry.NeighborA[c] = Dot(around[c], alongA);
            geometry.NeighborB[c] = Dot(around[c], alongB);
        }

        return geometry;
    }

    ChildValues ValuesOnLimitedPlane(const ParentGeometry& geometry,
                                     FloatVector8 parent,
                                     const NeighborValues& neighbors,
                                     const ChildValues& child_weights) noexcept
    {
        const FloatVector8 zero = FloatVector8::Zero();
        const FloatVector8 one = FloatVector8::Replicate(1.0f);
        FloatVector8 lowest = parent;
        FloatVector8 highest = parent;
        FloatVector8 sumAA = zero;
        FloatVector8 sumAB = zero;
        FloatVector8 sumBB = zero;
        FloatVector8 riseA = zero;
        FloatVector8 riseB = zero;

        // Least squares plane through the parent
        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatVector8 value = Select(neighbors.Counts[k], parent, neighbors.Values[k]);
            const FloatVector8 a = Select(neighbors.Counts[k], zero, geometry.NeighborA[k]);
            const FloatVector8 b = Select(neighbors.Counts[k], zero, geometry.NeighborB[k]);
            const FloatVector8 rise = value - parent;
            lowest = lowest.Min(value);
            highest = highest.Max(value);
            sumAA = a.MultiplyAdd(a, sumAA);
            sumAB = a.MultiplyAdd(b, sumAB);
            sumBB = b.MultiplyAdd(b, sumBB);
            riseA = a.MultiplyAdd(rise, riseA);
            riseB = b.MultiplyAdd(rise, riseB);
        }

        const FloatVector8 determinant = (sumAA * sumBB) - (sumAB * sumAB);
        const FloatVector8 flattest = sumAA * sumBB * FloatVector8::Replicate(k_FlattestSpread);
        const VectorMask8 hasSlope = determinant.CompareGreater(flattest);
        const FloatVector8 safeDeterminant = Select(hasSlope, one, determinant);
        const FloatVector8 slopeA =
            Select(hasSlope, zero, ((riseA * sumBB) - (riseB * sumAB)) / safeDeterminant);
        const FloatVector8 slopeB =
            Select(hasSlope, zero, ((riseB * sumAA) - (riseA * sumAB)) / safeDeterminant);

        ChildValues steps{};
        FloatVector8 weightedSteps = zero;
        FloatVector8 weightSum = zero;

        for (size_t c = 0u; c < 4u; ++c)
        {
            steps[c] = geometry.ChildA[c].MultiplyAdd(slopeA, geometry.ChildB[c] * slopeB);
            weightedSteps = child_weights[c].MultiplyAdd(steps[c], weightedSteps);
            weightSum = weightSum + child_weights[c];
        }

        const VectorMask8 hasWeight = weightSum.CompareGreater(zero);
        const FloatVector8 middleStep =
            Select(hasWeight, zero, weightedSteps / Select(hasWeight, one, weightSum));
        FloatVector8 kept = one;

        for (size_t c = 0u; c < 4u; ++c)
        {
            steps[c] = steps[c] - middleStep;
            const VectorMask8 rises = steps[c].CompareGreater(zero);
            const VectorMask8 falls = steps[c].CompareLess(zero);
            const FloatVector8 room = Select(rises, lowest - parent, highest - parent);
            const VectorMask8 moves = rises | falls;
            const FloatVector8 share = room / Select(moves, one, steps[c]);
            kept = kept.Min(Select(moves, one, share));
        }

        ChildValues children{};

        for (size_t c = 0u; c < 4u; ++c)
        {
            // the limits only catch the last digit here
            children[c] = steps[c].MultiplyAdd(kept, parent).Max(lowest).Min(highest);
        }

        return children;
    }
}

}
