#include "CellSplit.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace continuum::sphere
{

namespace
{
    constexpr int32_t k_Lanes = math::k_FloatLanes;
    using FloatBatch = math::Batch<float, k_Lanes>;
    using IntBatch = math::Batch<int32_t, k_Lanes>;
    using Mask = math::BatchMask<k_Lanes>;

    // Crust thinner than this has no meaningful share of anything
    constexpr float k_ThinnestCrustKm = 0.01f;
    // Below this part of a well-placed set of neighbours, they lie on one line and give no slope
    constexpr float k_FlattestSpread = 1.0e-3f;

    using ChildValues = std::array<FloatBatch, 4>;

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
        std::array<Mask, 4> Counts;
    };

    using Axis = std::array<FloatBatch, 3>;

    // The loops walk over parents in order, so a parent, its children and its neighbor indices are contiguous.
    [[nodiscard]] FloatBatch LoadComponent(std::span<const float> values,
                                           int32_t first_cell,
                                           int32_t component_count,
                                           int32_t component) noexcept;
    [[nodiscard]] FloatBatch GatherComponent(std::span<const float> values,
                                             IntBatch cells,
                                             int32_t component_count,
                                             int32_t component) noexcept;
    [[nodiscard]] ChildValues LoadChildren(std::span<const float> values, int32_t first_parent) noexcept;
    void StoreChildren(const ChildValues& children,
                       int32_t first_parent,
                       int32_t component_count,
                       int32_t component,
                       std::span<float> out_values) noexcept;
    [[nodiscard]] std::array<IntBatch, 4> NeighborLanes(const SphereMeshData& mesh,
                                                        int32_t first_parent) noexcept;
    [[nodiscard]] Axis LoadDirection(const SphereMeshData& mesh, int32_t first_cell) noexcept;
    [[nodiscard]] Axis GatherDirection(const SphereMeshData& mesh, IntBatch cells) noexcept;
    [[nodiscard]] FloatBatch Dot(const Axis& a, const Axis& b) noexcept;
    [[nodiscard]] ParentGeometry MeasureParents(const SplitMeshes& meshes,
                                                int32_t first_parent,
                                                const std::array<IntBatch, 4>& neighbors) noexcept;
    // child_weights: how much of the parent's amount lies in each child
    [[nodiscard]] ChildValues ValuesOnLimitedPlane(const ParentGeometry& geometry,
                                                   FloatBatch parent,
                                                   const NeighborValues& neighbors,
                                                   const ChildValues& child_weights) noexcept;
}

void SplitValues(const SplitMeshes& meshes,
                 int32_t component_count,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept
{
    const FloatBatch one = FloatBatch::Replicate(1.0f);
    const ChildValues equalWeights{ one, one, one, one };
    const Mask always = one.CompareEqual(one);

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const std::array<IntBatch, 4> neighbors = NeighborLanes(meshes.Coarse, first);
        const ParentGeometry geometry = MeasureParents(meshes, first, neighbors);

        for (int32_t component = 0; component < component_count; ++component)
        {
            NeighborValues around{};

            for (size_t k = 0u; k < 4u; ++k)
            {
                around.Values[k] = GatherComponent(parents, neighbors[k], component_count, component);
                around.Counts[k] = always;
            }

            const FloatBatch parent = LoadComponent(parents, first, component_count, component);
            const ChildValues children = ValuesOnLimitedPlane(geometry, parent, around, equalWeights);
            StoreChildren(children, first, component_count, component, out_children);
        }
    }
}

void SplitShares(const SplitMeshes& meshes,
                 std::span<const float> parent_thickness,
                 std::span<const float> child_thickness,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept
{
    const FloatBatch thinnest = FloatBatch::Replicate(k_ThinnestCrustKm);

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const std::array<IntBatch, 4> neighbors = NeighborLanes(meshes.Coarse, first);
        const ParentGeometry geometry = MeasureParents(meshes, first, neighbors);
        NeighborValues around{};

        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatBatch thickness = GatherComponent(parent_thickness, neighbors[k], 1, 0);
            around.Counts[k] = thickness.CompareGreater(thinnest);
            around.Values[k] = GatherComponent(parents, neighbors[k], 1, 0) / thickness.Max(thinnest);
        }

        const ChildValues childThickness = LoadChildren(child_thickness, first);
        const FloatBatch thickness = FloatBatch::Load(&parent_thickness[static_cast<size_t>(first)]);
        const FloatBatch amount = FloatBatch::Load(&parents[static_cast<size_t>(first)]);
        const FloatBatch share = amount / thickness.Max(thinnest);
        const ChildValues shares = ValuesOnLimitedPlane(geometry, share, around, childThickness);
        const Mask hasCrust = thickness.CompareGreater(thinnest);

        ChildValues children{};

        for (size_t c = 0u; c < 4u; ++c)
        {
            children[c] = Select(hasCrust, amount, shares[c] * childThickness[c]);
        }

        StoreChildren(children, first, 1, 0, out_children);
    }
}

void SplitOceanState(const SplitMeshes& meshes,
                     std::span<const float> parent_thickness,
                     std::span<const float> child_thickness,
                     std::span<const float> parents,
                     std::span<float> out_children) noexcept
{
    const FloatBatch one = FloatBatch::Replicate(1.0f);
    const FloatBatch zero = FloatBatch::Zero();
    const ChildValues equalWeights{ one, one, one, one };
    const FloatBatch thickestSeaFloor = FloatBatch::Replicate(static_cast<float>(k_SeaBasinThickKm));

    for (int32_t first = 0; first < meshes.Coarse.CellCount; first += k_Lanes)
    {
        const std::array<IntBatch, 4> neighbors = NeighborLanes(meshes.Coarse, first);
        const ParentGeometry geometry = MeasureParents(meshes, first, neighbors);
        const ChildValues childThickness = LoadChildren(child_thickness, first);
        const FloatBatch thickness = FloatBatch::Load(&parent_thickness[static_cast<size_t>(first)]);
        const Mask parentIsSeaFloor = thickness.CompareLessOrEqual(thickestSeaFloor);
        NeighborValues around{};
        FloatBatch floorCount = zero;

        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatBatch neighborThickness = GatherComponent(parent_thickness, neighbors[k], 1, 0);
            around.Counts[k] = neighborThickness.CompareLessOrEqual(thickestSeaFloor);
            floorCount = floorCount + Select(around.Counts[k], zero, one);
        }

        for (int32_t component = 0; component < 2; ++component)
        {
            FloatBatch floorSum = zero;

            for (size_t k = 0u; k < 4u; ++k)
            {
                around.Values[k] = GatherComponent(parents, neighbors[k], 2, component);
                floorSum = floorSum + Select(around.Counts[k], zero, around.Values[k]);
            }

            const FloatBatch parent = LoadComponent(parents, first, 2, component);
            const ChildValues onFloor = ValuesOnLimitedPlane(geometry, parent, around, equalWeights);
            // New sea floor beside a continent: like the floor around it, or age 0 where there is none
            const FloatBatch besideContinent = floorSum / floorCount.Max(one);

            const FloatBatch continentValue = Select(parentIsSeaFloor, parent, zero);
            ChildValues children{};

            for (size_t c = 0u; c < 4u; ++c)
            {
                const Mask childIsSeaFloor = childThickness[c].CompareLessOrEqual(thickestSeaFloor);
                const FloatBatch floorValue = Select(parentIsSeaFloor, besideContinent, onFloor[c]);
                children[c] = Select(childIsSeaFloor, continentValue, floorValue);
            }

            StoreChildren(children, first, 2, component, out_children);
        }
    }
}

void ProjectVelocitiesToGround(const SphereMeshData& mesh, std::span<float> velocities) noexcept
{
    for (int32_t first = 0; first < mesh.CellCount; first += k_Lanes)
    {
        float* const at = &velocities[static_cast<size_t>(first) * 4u];
        const Axis up = LoadDirection(mesh, first);
        const math::Interleaved4<k_Lanes> velocity = math::LoadInterleaved4<k_Lanes>(at);
        const FloatBatch outward = Dot(Axis{ velocity.First, velocity.Second, velocity.Third }, up);
        math::StoreInterleaved4(at,
                                velocity.First - (outward * up[0]),
                                velocity.Second - (outward * up[1]),
                                velocity.Third - (outward * up[2]),
                                velocity.Fourth);
    }
}

void SeaFloorHeights(std::span<const float> thickness,
                     std::span<const float> ocean_state,
                     std::span<float> out_heights) noexcept
{
    // ArcDepositCS stops the sinking at this age
    const FloatBatch oldestSinking = FloatBatch::Replicate(90.0f);
    const FloatBatch ridge = FloatBatch::Replicate(static_cast<float>(k_RidgeElevationKm));
    const FloatBatch sink = FloatBatch::Replicate(static_cast<float>(-k_SeaFloorSinkKmPerRootMy));
    const FloatBatch thickestSeaFloor = FloatBatch::Replicate(static_cast<float>(k_SeaBasinThickKm));
    const FloatBatch zero = FloatBatch::Zero();

    for (int32_t first = 0; first < static_cast<int32_t>(thickness.size()); first += k_Lanes)
    {
        const size_t cell = static_cast<size_t>(first);
        const FloatBatch age = LoadComponent(ocean_state, first, 2, 0).Max(zero).Min(oldestSinking);
        const Mask isSeaFloor = FloatBatch::Load(&thickness[cell]).CompareLessOrEqual(thickestSeaFloor);
        const FloatBatch height = age.Sqrt().MultiplyAdd(sink, ridge);
        Select(isSeaFloor, zero, height).Store(&out_heights[cell]);
    }
}

namespace
{
    FloatBatch LoadComponent(std::span<const float> values,
                             int32_t first_cell,
                             int32_t component_count,
                             int32_t component) noexcept
    {
        const size_t cell = static_cast<size_t>(first_cell);

        if (component_count == 1)
        {
            return FloatBatch::Load(&values[cell]);
        }

        if (component_count == 2)
        {
            const math::Interleaved2<k_Lanes> pair = math::LoadInterleaved2<k_Lanes>(&values[cell * 2u]);
            return (component == 0) ? pair.First : pair.Second;
        }

        return GatherComponent(values, IntBatch::Ramp(first_cell), component_count, component);
    }

    FloatBatch GatherComponent(std::span<const float> values,
                               IntBatch cells,
                               int32_t component_count,
                               int32_t component) noexcept
    {
        const IntBatch at = (cells * IntBatch::Replicate(component_count)) + IntBatch::Replicate(component);
        return FloatBatch::Gather(values.data(), at);
    }

    ChildValues LoadChildren(std::span<const float> values, int32_t first_parent) noexcept
    {
        const float* const at = &values[static_cast<size_t>(first_parent) * 4u];
        const math::Interleaved4<k_Lanes> children = math::LoadInterleaved4<k_Lanes>(at);
        return ChildValues{ children.First, children.Second, children.Third, children.Fourth };
    }

    void StoreChildren(const ChildValues& children,
                       int32_t first_parent,
                       int32_t component_count,
                       int32_t component,
                       std::span<float> out_values) noexcept
    {
        if (component_count == 1)
        {
            float* const at = &out_values[static_cast<size_t>(first_parent) * 4u];
            math::StoreInterleaved4(at, children[0], children[1], children[2], children[3]);
            return;
        }

        const IntBatch firstChild = IntBatch::Ramp(first_parent).ShiftLeft(2);
        const IntBatch stride = IntBatch::Replicate(component_count);

        for (int32_t child = 0; child < 4; ++child)
        {
            const IntBatch cells = firstChild + IntBatch::Replicate(child);
            const IntBatch at = (cells * stride) + IntBatch::Replicate(component);
            children[static_cast<size_t>(child)].Scatter(out_values.data(), at);
        }
    }

    std::array<IntBatch, 4> NeighborLanes(const SphereMeshData& mesh, int32_t first_parent) noexcept
    {
        const int32_t* const neighbors = reinterpret_cast<const int32_t*>(mesh.CellNbrs.data());
        const math::InterleavedInts4<k_Lanes> sides =
            math::LoadInterleaved4<k_Lanes>(neighbors + (static_cast<size_t>(first_parent) * 4u));
        return std::array<IntBatch, 4>{ sides.First, sides.Second, sides.Third, sides.Fourth };
    }

    Axis LoadDirection(const SphereMeshData& mesh, int32_t first_cell) noexcept
    {
        const float* const at = &mesh.CellPos[static_cast<size_t>(first_cell) * 4u];
        const math::Interleaved4<k_Lanes> place = math::LoadInterleaved4<k_Lanes>(at);
        return Axis{ place.First, place.Second, place.Third };
    }

    Axis GatherDirection(const SphereMeshData& mesh, IntBatch cells) noexcept
    {
        return Axis
        {
            GatherComponent(mesh.CellPos, cells, 4, 0),
            GatherComponent(mesh.CellPos, cells, 4, 1),
            GatherComponent(mesh.CellPos, cells, 4, 2),
        };
    }

    FloatBatch Dot(const Axis& a, const Axis& b) noexcept
    {
        return a[0].MultiplyAdd(b[0], a[1].MultiplyAdd(b[1], a[2] * b[2]));
    }

    ParentGeometry MeasureParents(const SplitMeshes& meshes,
                                  int32_t first_parent,
                                  const std::array<IntBatch, 4>& neighbors) noexcept
    {
        // Lengths in cells of the parent, so that the products below stay near 1
        const FloatBatch toCells =
            FloatBatch::Replicate(static_cast<float>(meshes.Coarse.RadiusKm / meshes.Coarse.DxKm));
        const FloatBatch quarter = FloatBatch::Replicate(0.25f);
        const Axis parentPlace = LoadDirection(meshes.Coarse, first_parent);
        const IntBatch firstChild = IntBatch::Ramp(first_parent).ShiftLeft(2);
        std::array<Axis, 4> children{};
        std::array<Axis, 4> around{};

        for (int32_t child = 0; child < 4; ++child)
        {
            const size_t c = static_cast<size_t>(child);
            children[c] = GatherDirection(meshes.Fine, firstChild + IntBatch::Replicate(child));
            around[c] = GatherDirection(meshes.Coarse, neighbors[c]);
        }

        Axis alongA{};
        Axis alongB{};

        for (size_t axis = 0u; axis < 3u; ++axis)
        {
            const FloatBatch sum =
                (children[0][axis] + children[1][axis]) + (children[2][axis] + children[3][axis]);
            const FloatBatch middle = sum * quarter;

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
                                     FloatBatch parent,
                                     const NeighborValues& neighbors,
                                     const ChildValues& child_weights) noexcept
    {
        const FloatBatch zero = FloatBatch::Zero();
        const FloatBatch one = FloatBatch::Replicate(1.0f);
        FloatBatch lowest = parent;
        FloatBatch highest = parent;
        FloatBatch sumAA = zero;
        FloatBatch sumAB = zero;
        FloatBatch sumBB = zero;
        FloatBatch riseA = zero;
        FloatBatch riseB = zero;

        // Least squares plane through the parent
        for (size_t k = 0u; k < 4u; ++k)
        {
            const FloatBatch value = Select(neighbors.Counts[k], parent, neighbors.Values[k]);
            const FloatBatch a = Select(neighbors.Counts[k], zero, geometry.NeighborA[k]);
            const FloatBatch b = Select(neighbors.Counts[k], zero, geometry.NeighborB[k]);
            const FloatBatch rise = value - parent;
            lowest = lowest.Min(value);
            highest = highest.Max(value);
            sumAA = a.MultiplyAdd(a, sumAA);
            sumAB = a.MultiplyAdd(b, sumAB);
            sumBB = b.MultiplyAdd(b, sumBB);
            riseA = a.MultiplyAdd(rise, riseA);
            riseB = b.MultiplyAdd(rise, riseB);
        }

        const FloatBatch determinant = (sumAA * sumBB) - (sumAB * sumAB);
        const FloatBatch flattest = sumAA * sumBB * FloatBatch::Replicate(k_FlattestSpread);
        const Mask hasSlope = determinant.CompareGreater(flattest);
        const FloatBatch safeDeterminant = Select(hasSlope, one, determinant);
        const FloatBatch slopeA =
            Select(hasSlope, zero, ((riseA * sumBB) - (riseB * sumAB)) / safeDeterminant);
        const FloatBatch slopeB =
            Select(hasSlope, zero, ((riseB * sumAA) - (riseA * sumAB)) / safeDeterminant);

        ChildValues steps{};
        FloatBatch weightedSteps = zero;
        FloatBatch weightSum = zero;

        for (size_t c = 0u; c < 4u; ++c)
        {
            steps[c] = geometry.ChildA[c].MultiplyAdd(slopeA, geometry.ChildB[c] * slopeB);
            weightedSteps = child_weights[c].MultiplyAdd(steps[c], weightedSteps);
            weightSum = weightSum + child_weights[c];
        }

        const Mask hasWeight = weightSum.CompareGreater(zero);
        const FloatBatch middleStep =
            Select(hasWeight, zero, weightedSteps / Select(hasWeight, one, weightSum));
        FloatBatch kept = one;

        for (size_t c = 0u; c < 4u; ++c)
        {
            steps[c] = steps[c] - middleStep;
            const Mask rises = steps[c].CompareGreater(zero);
            const Mask falls = steps[c].CompareLess(zero);
            const FloatBatch room = Select(rises, lowest - parent, highest - parent);
            const Mask moves = rises | falls;
            const FloatBatch share = room / Select(moves, one, steps[c]);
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
