#include "TerrainLod.hpp"
#include "CaptureImport.hpp"
#include "geo/Healpix.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace planet_view
{
    namespace
    {
        // the angular side of a level-0 face: sqrt(4 pi / 12) rad
        const double k_FaceAngle = std::sqrt(std::numbers::pi / 3.0);
        // the bound sphere margin: the face map bends between the 9 sample points
        constexpr double k_BoundMargin = 1.02;
        // the nearest distance used in the projected error, so a node around the eye always splits
        constexpr double k_MinErrorDistance = 1.0;

        // neighbour slots in geo::HealpixNeighbors8 (W, NW, N, NE, E, SE, S, SW), in CoarserEdges bit order
        constexpr std::array<size_t, 4> k_EdgeNeighbourSlots{ 0u, 4u, 6u, 2u };

        [[nodiscard]] uint64_t NodeKey(uint32_t level, uint64_t nested) noexcept
        {
            return (uint64_t{ level } << 48u) | nested;
        }

        [[nodiscard]] uint64_t NestedOf(uint32_t face, uint32_t level, uint32_t x, uint32_t y) noexcept
        {
            return geo::HealpixFromFacePixel(geo::HealpixFacePixel{ .Face = face, .X = x, .Y = y }, level);
        }
    }

    TerrainLod::TerrainLod(const HeightField& field, double planet_radius) :
        radius{ planet_radius },
        dataOrder{ field.Order },
        maxLevel{ (field.Order >= 2u) ? field.Order - 2u : 0u },
        ranges(geo::k_HealpixFaceCount)
    {
        const uint32_t side = 1u << dataOrder;
        std::vector<float> layers(field.Elevation_m.size());

        for (uint64_t index = 0u; index < field.Elevation_m.size(); ++index)
        {
            const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(index, dataOrder);
            layers[(uint64_t{ pixel.Face } * side + pixel.Y) * side + pixel.X] = field.Elevation_m[index];
        }

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            std::vector<std::vector<HeightRange>>& levels = ranges[face];
            levels.resize(dataOrder + 1u);

            // the finest level: a bilinear sample inside a cell mixes that texel and its 8 neighbours (clamped at the
            // face edge, as the sampler does)
            std::vector<HeightRange>& base = levels[dataOrder];
            base.resize(uint64_t{ side } * side);
            const float* texels = layers.data() + uint64_t{ face } * side * side;

            for (uint32_t y = 0u; y < side; ++y)
            {
                for (uint32_t x = 0u; x < side; ++x)
                {
                    HeightRange range{ .Min = texels[uint64_t{ y } * side + x], .Max = texels[uint64_t{ y } * side + x] };
                    const uint32_t x0 = (x > 0u) ? x - 1u : x;
                    const uint32_t x1 = std::min(x + 1u, side - 1u);
                    const uint32_t y0 = (y > 0u) ? y - 1u : y;
                    const uint32_t y1 = std::min(y + 1u, side - 1u);

                    for (uint32_t ny = y0; ny <= y1; ++ny)
                    {
                        for (uint32_t nx = x0; nx <= x1; ++nx)
                        {
                            const float value = texels[uint64_t{ ny } * side + nx];
                            range.Min = std::min(range.Min, value);
                            range.Max = std::max(range.Max, value);
                        }
                    }

                    base[uint64_t{ y } * side + x] = range;
                }
            }

            for (uint32_t level = dataOrder; level > 0u; --level)
            {
                const uint32_t childSide = 1u << level;
                const uint32_t parentSide = childSide >> 1u;
                const std::vector<HeightRange>& children = levels[level];
                std::vector<HeightRange>& parents = levels[level - 1u];
                parents.resize(uint64_t{ parentSide } * parentSide);

                for (uint32_t y = 0u; y < parentSide; ++y)
                {
                    for (uint32_t x = 0u; x < parentSide; ++x)
                    {
                        HeightRange range = children[uint64_t{ 2u * y } * childSide + 2u * x];

                        for (uint32_t corner = 1u; corner < 4u; ++corner)
                        {
                            const uint32_t cx = 2u * x + (corner & 1u);
                            const uint32_t cy = 2u * y + (corner >> 1u);
                            const HeightRange& child = children[uint64_t{ cy } * childSide + cx];
                            range.Min = std::min(range.Min, child.Min);
                            range.Max = std::max(range.Max, child.Max);
                        }

                        parents[uint64_t{ y } * parentSide + x] = range;
                    }
                }
            }
        }
    }

    uint32_t TerrainLod::MaxLevel() const noexcept
    {
        return maxLevel;
    }

    TerrainLod::HeightRange TerrainLod::rangeOf(uint32_t face, uint32_t level, uint32_t x, uint32_t y) const noexcept
    {
        // below the data order a node lies inside one cell of the finest level
        if (level > dataOrder)
        {
            const uint32_t shift = level - dataOrder;
            x >>= shift;
            y >>= shift;
            level = dataOrder;
        }

        const uint32_t side = 1u << level;
        return ranges[face][level][uint64_t{ y } * side + x];
    }

    TerrainLod::NodeBounds TerrainLod::boundsOf(uint32_t face, uint32_t level, uint32_t x, uint32_t y,
                                                double height_scale) const
    {
        const HeightRange range = rangeOf(face, level, x, y);
        const double drawnMin = std::max(static_cast<double>(range.Min), 0.0) * height_scale;
        const double drawnMax = std::max(static_cast<double>(range.Max), 0.0) * height_scale;
        const double side = 1.0 / static_cast<double>(1u << level);

        std::array<math::Double3, 9> directions{};

        for (uint32_t sample = 0u; sample < 9u; ++sample)
        {
            const geo::HealpixFacePoint point
            {
                .Face = face,
                .X = (static_cast<double>(x) + 0.5 * static_cast<double>(sample % 3u)) * side,
                .Y = (static_cast<double>(y) + 0.5 * static_cast<double>(sample / 3u)) * side,
            };
            directions[sample] = geo::HealpixFaceToDirection(point);
        }

        // sample 4 is the patch centre
        NodeBounds bounds{};
        bounds.Centre = directions[4] * radius;
        bounds.BoundCentre = directions[4] * (radius + 0.5 * (drawnMin + drawnMax));
        bounds.DrawnMin = drawnMin;
        bounds.DrawnMax = drawnMax;

        double farthest = 0.0;

        for (const math::Double3& direction : directions)
        {
            farthest = std::max(farthest, (direction * (radius + drawnMin) - bounds.BoundCentre).Length());
            farthest = std::max(farthest, (direction * (radius + drawnMax) - bounds.BoundCentre).Length());
        }

        bounds.BoundRadius = farthest * k_BoundMargin;
        return bounds;
    }

    bool TerrainLod::belowHorizon(const NodeBounds& bounds, const math::Double3& eye) const noexcept
    {
        const double eyeDistance = eye.Length();

        if (eyeDistance <= radius)
        {
            return false;
        }

        // the sea sphere occludes: drawn heights never go below sea level
        const double cosAngle = std::clamp(eye.Dot(bounds.Centre) / (eyeDistance * radius), -1.0, 1.0);
        const double angle = std::acos(cosAngle);
        const double patchAngle = std::asin(std::min(bounds.BoundRadius / radius, 1.0));
        const double eyeHorizon = std::acos(radius / eyeDistance);
        const double patchHorizon = std::acos(radius / (radius + bounds.DrawnMax));
        return angle - patchAngle > eyeHorizon + patchHorizon;
    }

    bool TerrainLod::insideFrustum(const NodeBounds& bounds, const LodView& view) const noexcept
    {
        for (const LodPlane& plane : view.Frustum)
        {
            if (plane.Normal.Dot(bounds.BoundCentre) + plane.Offset < -bounds.BoundRadius)
            {
                return false;
            }
        }

        return true;
    }

    bool TerrainLod::shouldSplit(uint32_t level, const NodeBounds& bounds, const LodView& view) const noexcept
    {
        if (level >= maxLevel)
        {
            return false;
        }

        // the error of one quad: the height range spread over the patch, plus the sag of a flat quad on the sphere
        const double quadLength = radius * k_FaceAngle / static_cast<double>(1u << level) / static_cast<double>(k_LodPatchQuads);
        const double sag = quadLength * quadLength / (8.0 * radius);
        const double heightError = (bounds.DrawnMax - bounds.DrawnMin) / static_cast<double>(k_LodPatchQuads);
        const double distance = std::max((view.EyePlanet - bounds.BoundCentre).Length() - bounds.BoundRadius,
                                         k_MinErrorDistance);
        const double projected = (heightError + sag) * view.ProjectionScale / distance;
        return projected > view.PixelThreshold;
    }

    LodPatch TerrainLod::makeLeaf(uint32_t face, uint32_t level, uint32_t x, uint32_t y, const LodView& view) const
    {
        const NodeBounds bounds = boundsOf(face, level, x, y, view.HeightScale);

        return LodPatch
        {
            .Face = face,
            .Level = level,
            .X = x,
            .Y = y,
            .CoarserEdges = 0u,
            .Hidden = belowHorizon(bounds, view.EyePlanet),
            .CentrePlanet = bounds.Centre,
            .BoundCentrePlanet = bounds.BoundCentre,
            .BoundRadius = bounds.BoundRadius,
        };
    }

    void TerrainLod::addChildren(uint32_t face, uint32_t level, uint32_t x, uint32_t y, const LodView& view,
                                 std::vector<LodPatch>& out) const
    {
        for (uint32_t child = 0u; child < 4u; ++child)
        {
            out.push_back(makeLeaf(face, level + 1u, 2u * x + (child & 1u), 2u * y + (child >> 1u), view));
        }
    }

    bool TerrainLod::needsBalanceSplit(const LodPatch& leaf) const
    {
        if (leaf.Level + 2u > maxLevel)
        {
            return false;
        }

        const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(NestedOf(leaf.Face, leaf.Level, leaf.X, leaf.Y), leaf.Level);

        for (const size_t slot : k_EdgeNeighbourSlots)
        {
            const uint64_t neighbour = static_cast<uint64_t>(neighbours[slot]);

            if (!splitNodes.contains(NodeKey(leaf.Level, neighbour)))
            {
                continue;
            }

            // a split child of the neighbour means leaves two levels finer than this one may touch it
            const uint64_t firstChild = geo::HealpixFirstChild(neighbour);

            for (uint64_t child = 0u; child < 4u; ++child)
            {
                if (splitNodes.contains(NodeKey(leaf.Level + 1u, firstChild + child)))
                {
                    return true;
                }
            }
        }

        return false;
    }

    uint32_t TerrainLod::coarserEdgesOf(const LodPatch& leaf) const
    {
        if (leaf.Level == 0u)
        {
            return 0u;
        }

        const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(NestedOf(leaf.Face, leaf.Level, leaf.X, leaf.Y), leaf.Level);
        uint32_t mask = 0u;

        for (size_t bit = 0u; bit < k_EdgeNeighbourSlots.size(); ++bit)
        {
            const uint64_t neighbour = static_cast<uint64_t>(neighbours[k_EdgeNeighbourSlots[bit]]);

            // the neighbour node exists only when its parent was split; otherwise the parent is the leaf there
            if (!splitNodes.contains(NodeKey(leaf.Level - 1u, geo::HealpixParent(neighbour))))
            {
                mask |= 1u << bit;
            }
        }

        return mask;
    }

    LodStats TerrainLod::Select(const LodView& view, std::vector<LodPatch>& leaves)
    {
        splitNodes.clear();
        leaves.clear();

        LodStats stats{};
        std::vector<std::array<uint32_t, 4>> pending;

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            pending.push_back({ face, 0u, 0u, 0u });
        }

        while (!pending.empty())
        {
            const auto [face, level, x, y] = pending.back();
            pending.pop_back();

            const NodeBounds bounds = boundsOf(face, level, x, y, view.HeightScale);
            const bool hidden = belowHorizon(bounds, view.EyePlanet);

            // a hidden or off-screen node does not split; the balance pass below splits it where a neighbour needs it
            if (!hidden && insideFrustum(bounds, view) && shouldSplit(level, bounds, view))
            {
                splitNodes.insert(NodeKey(level, NestedOf(face, level, x, y)));

                for (uint32_t child = 0u; child < 4u; ++child)
                {
                    pending.push_back({ face, level + 1u, 2u * x + (child & 1u), 2u * y + (child >> 1u) });
                }

                continue;
            }

            leaves.push_back(makeLeaf(face, level, x, y, view));
        }

        // restrict the tree: neighbouring leaves differ by at most one level, so one crack mask per edge is enough
        bool changed = true;

        while (changed)
        {
            changed = false;
            scratch.clear();

            for (const LodPatch& leaf : leaves)
            {
                if (!needsBalanceSplit(leaf))
                {
                    scratch.push_back(leaf);
                    continue;
                }

                splitNodes.insert(NodeKey(leaf.Level, NestedOf(leaf.Face, leaf.Level, leaf.X, leaf.Y)));
                addChildren(leaf.Face, leaf.Level, leaf.X, leaf.Y, view, scratch);
                ++stats.BalanceSplits;
                changed = true;
            }

            leaves.swap(scratch);
        }

        for (LodPatch& leaf : leaves)
        {
            leaf.CoarserEdges = coarserEdgesOf(leaf);
            stats.DeepestLevel = std::max(stats.DeepestLevel, leaf.Level);

            if (leaf.Hidden)
            {
                ++stats.HorizonCulled;
            }
            else
            {
                ++stats.Drawn;
            }
        }

        stats.Leaves = static_cast<uint32_t>(leaves.size());
        return stats;
    }
}
