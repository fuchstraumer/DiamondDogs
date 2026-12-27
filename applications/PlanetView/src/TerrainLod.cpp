#include "TerrainLod.hpp"
#include "CaptureImport.hpp"
#include "geo/Healpix.hpp"
#include "math/Batch.hpp"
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

        constexpr uint64_t k_EmptySlot = ~uint64_t{ 0 };
        constexpr uint32_t k_InitialSlotBits = 12u;

        constexpr size_t k_Lanes = math::k_FloatLanes;
        using FloatBatch = math::Batch<float, math::k_FloatLanes>;

        // child k of a nested pixel is (2x + (k & 1), 2y + (k >> 1)): the nested index puts x in the even bits
        [[nodiscard]] LodNode ChildOf(const LodNode& parent, uint32_t child) noexcept
        {
            return LodNode
            {
                .Face = parent.Face,
                .Level = parent.Level + 1u,
                .X = 2u * parent.X + (child & 1u),
                .Y = 2u * parent.Y + (child >> 1u),
                .Nested = 4u * parent.Nested + child,
            };
        }

        [[nodiscard]] LodNode RootOf(uint32_t face) noexcept
        {
            return LodNode{ .Face = face, .Level = 0u, .X = 0u, .Y = 0u, .Nested = face };
        }

        [[nodiscard]] math::Double3 Lane(const math::DoubleVector3x4& points, size_t lane) noexcept
        {
            const std::array<double, 4> x{ points.x.x(), points.x.y(), points.x.z(), points.x.w() };
            const std::array<double, 4> y{ points.y.x(), points.y.y(), points.y.z(), points.y.w() };
            const std::array<double, 4> z{ points.z.x(), points.z.y(), points.z.z(), points.z.w() };
            return math::Double3{ x[lane], y[lane], z[lane] };
        }

        [[nodiscard]] math::DoubleVector LanesOf(double l0, double l1, double l2, double l3) noexcept
        {
            return math::DoubleVector{ l0, l1, l2, l3 };
        }
    }

    LodNodeSet::LodNodeSet() :
        slots(size_t{ 1 } << k_InitialSlotBits, k_EmptySlot),
        count{ 0u },
        shift{ 64u - k_InitialSlotBits }
    {
    }

    void LodNodeSet::Clear() noexcept
    {
        std::fill(slots.begin(), slots.end(), k_EmptySlot);
        count = 0u;
    }

    size_t LodNodeSet::slotOf(uint64_t key) const noexcept
    {
        // Fibonacci hashing: the high bits of key * 2^64 / golden ratio
        return static_cast<size_t>((key * 0x9E3779B97F4A7C15ull) >> shift);
    }

    bool LodNodeSet::Insert(uint64_t key)
    {
        // keep the load at or below one half, so probes stay short
        if (2u * (count + 1u) > slots.size())
        {
            grow();
        }

        const size_t mask = slots.size() - 1u;

        for (size_t slot = slotOf(key);; slot = (slot + 1u) & mask)
        {
            if (slots[slot] == key)
            {
                return false;
            }

            if (slots[slot] == k_EmptySlot)
            {
                slots[slot] = key;
                ++count;
                return true;
            }
        }
    }

    bool LodNodeSet::Contains(uint64_t key) const noexcept
    {
        const size_t mask = slots.size() - 1u;

        for (size_t slot = slotOf(key);; slot = (slot + 1u) & mask)
        {
            if (slots[slot] == key)
            {
                return true;
            }

            if (slots[slot] == k_EmptySlot)
            {
                return false;
            }
        }
    }

    void LodNodeSet::grow()
    {
        std::vector<uint64_t> old = std::move(slots);
        slots.assign(old.size() * 2u, k_EmptySlot);
        --shift;
        count = 0u;

        for (const uint64_t key : old)
        {
            if (key != k_EmptySlot)
            {
                (void)Insert(key);
            }
        }
    }

    TerrainLod::TerrainLod(const HeightField& field, double planet_radius) :
        radius{ planet_radius },
        dataOrder{ field.Order },
        maxLevel{ (field.Order >= 2u) ? field.Order - 2u : 0u },
        ranges(geo::k_HealpixFaceCount),
        splitByLevel((field.Order >= 2u) ? field.Order - 1u : 1u)
    {
        const uint32_t side = 1u << dataOrder;
        std::vector<float> layers(field.Elevation_m.size());

        for (uint64_t index = 0u; index < field.Elevation_m.size(); ++index)
        {
            const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(index, dataOrder);
            layers[(uint64_t{ pixel.Face } * side + pixel.Y) * side + pixel.X] = field.Elevation_m[index];
        }

        // one face with a 1 texel border that repeats its edge, so the 3 x 3 stencil needs no clamp
        const size_t stride = size_t{ side } + 2u;
        std::vector<float> padded(stride * stride);

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            std::vector<HeightLevel>& levels = ranges[face];
            levels.resize(dataOrder + 1u);

            // the finest level: a bilinear sample inside a cell mixes that texel and its 8 neighbours (clamped at the
            // face edge, as the sampler does)
            HeightLevel& base = levels[dataOrder];
            base.Min.resize(uint64_t{ side } * side);
            base.Max.resize(uint64_t{ side } * side);
            const float* texels = layers.data() + uint64_t{ face } * side * side;

            for (size_t py = 0u; py < stride; ++py)
            {
                const size_t y = std::min<size_t>((py > 0u) ? py - 1u : py, side - 1u);
                const float* source = texels + y * side;
                float* row = padded.data() + py * stride;
                row[0] = source[0];
                std::copy_n(source, side, row + 1);
                row[side + 1u] = source[side - 1u];
            }

            for (size_t y = 0u; y < side; ++y)
            {
                const float* above = padded.data() + y * stride;
                float* lows = base.Min.data() + y * side;
                float* highs = base.Max.data() + y * side;

                // the side is a power of two, so a face is either whole batches or smaller than one batch
                if (side >= k_Lanes)
                {
                    for (size_t x = 0u; x < side; x += k_Lanes)
                    {
                        FloatBatch low = FloatBatch::Load(above + stride + x + 1u);
                        FloatBatch high = low;

                        for (size_t ny = 0u; ny < 3u; ++ny)
                        {
                            for (size_t nx = 0u; nx < 3u; ++nx)
                            {
                                const FloatBatch value = FloatBatch::Load(above + ny * stride + x + nx);
                                low = low.Min(value);
                                high = high.Max(value);
                            }
                        }

                        low.Store(lows + x);
                        high.Store(highs + x);
                    }

                    continue;
                }

                // policy (c): fewer cells in a row than lanes
                for (size_t x = 0u; x < side; ++x)
                {
                    float low = above[stride + x + 1u];
                    float high = low;

                    for (size_t ny = 0u; ny < 3u; ++ny)
                    {
                        for (size_t nx = 0u; nx < 3u; ++nx)
                        {
                            const float value = above[ny * stride + x + nx];
                            low = std::min(low, value);
                            high = std::max(high, value);
                        }
                    }

                    lows[x] = low;
                    highs[x] = high;
                }
            }

            for (uint32_t level = dataOrder; level > 0u; --level)
            {
                const size_t childSide = size_t{ 1 } << level;
                const size_t parentSide = childSide >> 1u;
                const HeightLevel& children = levels[level];
                HeightLevel& parents = levels[level - 1u];
                parents.Min.resize(parentSide * parentSide);
                parents.Max.resize(parentSide * parentSide);

                for (size_t y = 0u; y < parentSide; ++y)
                {
                    const size_t top = 2u * y * childSide;
                    const size_t bottom = top + childSide;
                    const size_t first = y * parentSide;

                    if (parentSide >= k_Lanes)
                    {
                        for (size_t x = 0u; x < parentSide; x += k_Lanes)
                        {
                            const math::Interleaved2<math::k_FloatLanes> topMin =
                                math::LoadInterleaved2<math::k_FloatLanes>(children.Min.data() + top + 2u * x);
                            const math::Interleaved2<math::k_FloatLanes> bottomMin =
                                math::LoadInterleaved2<math::k_FloatLanes>(children.Min.data() + bottom + 2u * x);
                            const math::Interleaved2<math::k_FloatLanes> topMax =
                                math::LoadInterleaved2<math::k_FloatLanes>(children.Max.data() + top + 2u * x);
                            const math::Interleaved2<math::k_FloatLanes> bottomMax =
                                math::LoadInterleaved2<math::k_FloatLanes>(children.Max.data() + bottom + 2u * x);
                            topMin.First.Min(topMin.Second).Min(bottomMin.First).Min(bottomMin.Second)
                                .Store(parents.Min.data() + first + x);
                            topMax.First.Max(topMax.Second).Max(bottomMax.First).Max(bottomMax.Second)
                                .Store(parents.Max.data() + first + x);
                        }

                        continue;
                    }

                    // policy (c): fewer parents in a row than lanes
                    for (size_t x = 0u; x < parentSide; ++x)
                    {
                        float low = children.Min[top + 2u * x];
                        float high = children.Max[top + 2u * x];

                        for (const size_t child :
                             { top + 2u * x + 1u, bottom + 2u * x, bottom + 2u * x + 1u })
                        {
                            low = std::min(low, children.Min[child]);
                            high = std::max(high, children.Max[child]);
                        }

                        parents.Min[first + x] = low;
                        parents.Max[first + x] = high;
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
        const uint64_t node = uint64_t{ y } * side + x;
        const HeightLevel& nodes = ranges[face][level];
        return HeightRange{ .Min = nodes.Min[node], .Max = nodes.Max[node] };
    }

    TerrainLod::NodeBounds4 TerrainLod::boundsOf(const std::array<LodNode, 4>& nodes, double height_scale) const noexcept
    {
        using math::DoubleVector;

        std::array<double, 4> drawnMin{};
        std::array<double, 4> drawnMax{};
        std::array<double, 4> side{};
        std::array<uint32_t, 4> faces{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const LodNode& node = nodes[lane];
            const HeightRange range = rangeOf(node.Face, node.Level, node.X, node.Y);
            drawnMin[lane] = std::max(static_cast<double>(range.Min), 0.0) * height_scale;
            drawnMax[lane] = std::max(static_cast<double>(range.Max), 0.0) * height_scale;
            side[lane] = 1.0 / static_cast<double>(1u << node.Level);
            faces[lane] = node.Face;
        }

        const DoubleVector sides = LanesOf(side[0], side[1], side[2], side[3]);
        const DoubleVector originX = LanesOf(nodes[0].X, nodes[1].X, nodes[2].X, nodes[3].X);
        const DoubleVector originY = LanesOf(nodes[0].Y, nodes[1].Y, nodes[2].Y, nodes[3].Y);

        // the 9 sample points: corners, edge midpoints and centre; sample 4 is the centre
        std::array<math::DoubleVector3x4, 9> directions{};

        for (uint32_t sample = 0u; sample < 9u; ++sample)
        {
            const DoubleVector x = (originX + DoubleVector::Replicate(0.5 * static_cast<double>(sample % 3u))) * sides;
            const DoubleVector y = (originY + DoubleVector::Replicate(0.5 * static_cast<double>(sample / 3u))) * sides;
            directions[sample] = geo::HealpixFaceToDirection4(faces, x, y);
        }

        NodeBounds4 bounds{};
        bounds.DrawnMin = LanesOf(drawnMin[0], drawnMin[1], drawnMin[2], drawnMin[3]);
        bounds.DrawnMax = LanesOf(drawnMax[0], drawnMax[1], drawnMax[2], drawnMax[3]);

        const DoubleVector radii = DoubleVector::Replicate(radius);
        const DoubleVector lowRadius = radii + bounds.DrawnMin;
        const DoubleVector highRadius = radii + bounds.DrawnMax;
        bounds.Centre = directions[4] * radius;
        bounds.BoundCentre = directions[4] * (radii + (bounds.DrawnMin + bounds.DrawnMax) * 0.5);

        DoubleVector farthest = DoubleVector::Zero();

        for (const math::DoubleVector3x4& direction : directions)
        {
            farthest = farthest.Max((direction * lowRadius - bounds.BoundCentre).Length());
            farthest = farthest.Max((direction * highRadius - bounds.BoundCentre).Length());
        }

        bounds.BoundRadius = farthest * k_BoundMargin;
        return bounds;
    }

    uint32_t TerrainLod::hiddenLanes(const NodeBounds4& bounds, const math::Double3& eye) const noexcept
    {
        using math::DoubleVector;

        const double eyeDistance = eye.Length();

        if (eyeDistance <= radius)
        {
            return 0u;
        }

        // The sea sphere occludes: drawn heights never go below sea level. A node is hidden when the angle from the eye
        // to its centre is more than S = E + P + A: E the eye's horizon angle, P the horizon angle of the node's highest
        // point, A the node's angular radius. Cosines and sines only, no acos (README.md, "Terrain LOD").
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector zero = DoubleVector::Zero();
        const double cosE = radius / eyeDistance;
        const double sinE = std::sqrt(1.0 - cosE * cosE);
        const DoubleVector cosP = DoubleVector::Replicate(radius) / (DoubleVector::Replicate(radius) + bounds.DrawnMax);
        const DoubleVector sinP = (one - cosP * cosP).Max(zero).Sqrt();
        const DoubleVector sinA = (bounds.BoundRadius / radius).Min(one);
        const DoubleVector cosA = (one - sinA * sinA).Max(zero).Sqrt();
        const DoubleVector cosU = cosP * cosE - sinP * sinE;
        const DoubleVector sinU = cosP * sinE + sinP * cosE;
        const DoubleVector cosS = cosU * cosA - sinU * sinA;
        const DoubleVector sinS = sinU * cosA + cosU * sinA;

        // sin S < 0 means S > pi: nothing hides the node
        const DoubleVector cosAngle = (math::DoubleVector3x4::Replicate(eye).Dot(bounds.Centre) / (eyeDistance * radius)).Clamp(-one, one);
        const math::VectorMaskD hidden = sinS.CompareGreaterOrEqual(zero) & cosAngle.CompareLess(cosS);
        return hidden.LaneBits();
    }

    uint32_t TerrainLod::splitLanes(const std::array<LodNode, 4>& nodes, const NodeBounds4& bounds, const LodView& view) const noexcept
    {
        using math::DoubleVector;

        std::array<double, 4> sag{};
        uint32_t splittable = 0u;

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            // the sag of one flat quad on the sphere: length^2 / 8R
            const double quadLength = radius * k_FaceAngle / static_cast<double>(1u << nodes[lane].Level) /
                                      static_cast<double>(k_LodPatchQuads);
            sag[lane] = quadLength * quadLength / (8.0 * radius);

            if (nodes[lane].Level < maxLevel)
            {
                splittable |= 1u << lane;
            }
        }

        // the error of one quad: the height range spread over the patch, plus the sag
        const DoubleVector heightError = (bounds.DrawnMax - bounds.DrawnMin) / static_cast<double>(k_LodPatchQuads);
        const DoubleVector error = heightError + LanesOf(sag[0], sag[1], sag[2], sag[3]);
        const DoubleVector distance = ((math::DoubleVector3x4::Replicate(view.EyePlanet) - bounds.BoundCentre).Length() - bounds.BoundRadius)
                                          .Max(DoubleVector::Replicate(k_MinErrorDistance));
        const DoubleVector projected = error * view.ProjectionScale / distance;
        const uint32_t overThreshold = projected.CompareGreater(DoubleVector::Replicate(view.PixelThreshold)).LaneBits();

        // a hidden or off-screen node does not split; the balance pass splits it where a neighbour needs it
        const uint32_t outside = frustum.SpheresOutside<5u>(bounds.BoundCentre, bounds.BoundRadius).LaneBits();
        const uint32_t hidden = hiddenLanes(bounds, view.EyePlanet);
        return overThreshold & splittable & ~outside & ~hidden & 0xFu;
    }

    void TerrainLod::insertSplit(const LodNode& node)
    {
        if (splitNodes.Insert(NodeKey(node.Level, node.Nested)))
        {
            splitByLevel[node.Level].push_back(node.Nested);
        }
    }

    uint32_t TerrainLod::forceSplit(uint32_t level, uint64_t nested)
    {
        uint32_t added = 0u;

        // an ancestor already in the set means every node above it is in the set too
        while (splitNodes.Insert(NodeKey(level, nested)))
        {
            splitByLevel[level].push_back(nested);
            ++added;

            if (level == 0u)
            {
                break;
            }

            --level;
            nested >>= 2u;
        }

        return added;
    }

    uint32_t TerrainLod::balance()
    {
        // The tree is restricted when every split node's edge neighbours exist, that is when each neighbour's parent is
        // split. Finest level first: a forced split lands one level up, and its own neighbours are checked when the
        // loop reaches that level.
        uint32_t added = 0u;

        for (uint32_t level = static_cast<uint32_t>(splitByLevel.size()) - 1u; level > 0u; --level)
        {
            const std::vector<uint64_t>& nodes = splitByLevel[level];

            for (size_t index = 0u; index < nodes.size(); ++index)
            {
                const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(nodes[index], level);

                for (const size_t slot : k_EdgeNeighbourSlots)
                {
                    added += forceSplit(level - 1u, geo::HealpixParent(static_cast<uint64_t>(neighbours[slot])));
                }
            }
        }

        return added;
    }

    uint32_t TerrainLod::coarserEdgesOf(const LodNode& node) const
    {
        if (node.Level == 0u)
        {
            return 0u;
        }

        const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(node.Nested, node.Level);
        uint32_t mask = 0u;

        for (size_t bit = 0u; bit < k_EdgeNeighbourSlots.size(); ++bit)
        {
            const uint64_t neighbour = static_cast<uint64_t>(neighbours[k_EdgeNeighbourSlots[bit]]);

            // the neighbour node exists only when its parent was split; otherwise the parent is the leaf there
            if (!splitNodes.Contains(NodeKey(node.Level - 1u, geo::HealpixParent(neighbour))))
            {
                mask |= 1u << bit;
            }
        }

        return mask;
    }

    void TerrainLod::emitLeaves(const LodView& view, std::vector<LodPatch>& leaves)
    {
        leafNodes.clear();
        pending.clear();

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            pending.push_back(RootOf(face));
        }

        while (!pending.empty())
        {
            const LodNode node = pending.back();
            pending.pop_back();

            if (!splitNodes.Contains(NodeKey(node.Level, node.Nested)))
            {
                leafNodes.push_back(node);
                continue;
            }

            for (uint32_t child = 0u; child < 4u; ++child)
            {
                pending.push_back(ChildOf(node, child));
            }
        }

        // bounds and the horizon in batches of 4; a short last batch repeats its last node
        for (size_t first = 0u; first < leafNodes.size(); first += 4u)
        {
            const size_t count = std::min<size_t>(4u, leafNodes.size() - first);
            std::array<LodNode, 4> batch{};

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                batch[lane] = leafNodes[first + std::min(lane, count - 1u)];
            }

            const NodeBounds4 bounds = boundsOf(batch, view.HeightScale);
            const uint32_t hidden = hiddenLanes(bounds, view.EyePlanet);
            const std::array<double, 4> boundRadius{ bounds.BoundRadius.x(), bounds.BoundRadius.y(), bounds.BoundRadius.z(),
                                                     bounds.BoundRadius.w() };

            for (size_t lane = 0u; lane < count; ++lane)
            {
                const LodNode& node = batch[lane];
                leaves.push_back(LodPatch
                {
                    .Face = node.Face,
                    .Level = node.Level,
                    .X = node.X,
                    .Y = node.Y,
                    .CoarserEdges = coarserEdgesOf(node),
                    .Hidden = ((hidden >> lane) & 1u) != 0u,
                    .CentrePlanet = Lane(bounds.Centre, lane),
                    .BoundCentrePlanet = Lane(bounds.BoundCentre, lane),
                    .BoundRadius = boundRadius[lane],
                });
            }
        }
    }

    LodStats TerrainLod::Select(const LodView& view, std::vector<LodPatch>& leaves)
    {
        splitNodes.Clear();
        leaves.clear();
        pending.clear();

        for (std::vector<uint64_t>& nodes : splitByLevel)
        {
            nodes.clear();
        }

        // the 6th plane is always inside: the projection has no far plane
        std::array<math::Double4, 6> planes{};

        for (size_t plane = 0u; plane < view.Frustum.size(); ++plane)
        {
            planes[plane] = math::Double4{ view.Frustum[plane].Normal, view.Frustum[plane].Offset };
        }

        planes[5] = math::Double4{ 0.0, 0.0, 0.0, 1.0 };
        frustum = math::DoubleFrustumSoA::FromPlanes(planes);

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            pending.push_back(RootOf(face));
        }

        // Split test in batches of 4: the children of one node arrive together, so a batch is mostly 4 siblings
        while (!pending.empty())
        {
            const size_t count = std::min<size_t>(4u, pending.size());
            std::array<LodNode, 4> batch{};

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                batch[lane] = pending[pending.size() - 1u - std::min(lane, count - 1u)];
            }

            pending.resize(pending.size() - count);

            const uint32_t split = splitLanes(batch, boundsOf(batch, view.HeightScale), view);

            for (size_t lane = 0u; lane < count; ++lane)
            {
                if (((split >> lane) & 1u) == 0u)
                {
                    continue;
                }

                insertSplit(batch[lane]);

                for (uint32_t child = 0u; child < 4u; ++child)
                {
                    pending.push_back(ChildOf(batch[lane], child));
                }
            }
        }

        LodStats stats{};
        stats.BalanceSplits = balance();
        emitLeaves(view, leaves);

        for (const LodPatch& leaf : leaves)
        {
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
