#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOD_HPP
#define DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOD_HPP
#include "math/MathDouble.hpp"
#include <array>
#include <cstdint>
#include <vector>

// The T1 terrain LOD on the CPU (README.md, "Terrain LOD"; terrain plan section 4): a restricted quadtree over the 12
// HEALPix faces. A node at level L is the HEALPix pixel (face, x, y) at order L, drawn as one patch of 16 x 16 quads.
namespace planet_view
{
    struct HeightField;

    inline constexpr uint32_t k_LodPatchQuads = 16u;

    // A plane in the planet frame: a point p is inside when Normal . p + Offset >= 0
    struct LodPlane
    {
        math::Double3 Normal;
        double Offset;
    };

    // What one selection needs from the camera and the panel
    struct LodView
    {
        // the eye in the planet frame (m)
        math::Double3 EyePlanet;
        // left, right, bottom, top and near planes, normalized; no far plane (reverse-Z, infinite)
        std::array<LodPlane, 5> Frustum;
        // viewport height in pixels / (2 tan(vertical field of view / 2))
        double ProjectionScale;
        // split a node when its projected error is above this many pixels
        double PixelThreshold;
        // the drawn height scale (vertical exaggeration)
        double HeightScale;
    };

    // One leaf of the selection
    struct LodPatch
    {
        uint32_t Face;
        uint32_t Level;
        uint32_t X;
        uint32_t Y;
        // bit 0: the -x neighbour is one level coarser, bit 1: +x, bit 2: -y, bit 3: +y
        uint32_t CoarserEdges;
        // below the horizon of the sea sphere: not drawn, kept so the leaves cover the sphere
        bool Hidden;
        // the patch centre at sea level, in the planet frame (m)
        math::Double3 CentrePlanet;
        // a sphere around the displaced patch, in the planet frame (m)
        math::Double3 BoundCentrePlanet;
        double BoundRadius;
    };

    struct LodStats
    {
        uint32_t Leaves;
        uint32_t Drawn;
        uint32_t HorizonCulled;
        uint32_t BalanceSplits;
        uint32_t DeepestLevel;
    };

    // One quadtree node: the HEALPix pixel (Face, X, Y) at order Level, and its nested index at that order
    struct LodNode
    {
        uint32_t Face;
        uint32_t Level;
        uint32_t X;
        uint32_t Y;
        uint64_t Nested;
    };

    // An open-addressing set of node keys (linear probing). Clear keeps the memory, so a selection allocates nothing
    // once the set has grown to the largest tree.
    class LodNodeSet
    {
    public:
        LodNodeSet();

        void Clear() noexcept;
        // Returns true when the key was not in the set
        bool Insert(uint64_t key);
        [[nodiscard]] bool Contains(uint64_t key) const noexcept;

    private:
        [[nodiscard]] size_t slotOf(uint64_t key) const noexcept;
        void grow();

        std::vector<uint64_t> slots;
        size_t count;
        uint32_t shift;
    };

    class TerrainLod
    {
    public:
        TerrainLod(const HeightField& field, double planet_radius);

        // Fills leaves (every leaf, hidden ones included) and returns the counts
        LodStats Select(const LodView& view, std::vector<LodPatch>& leaves);

        // The finest level a node splits to: 4 vertices per data cell (README.md, "Terrain LOD")
        [[nodiscard]] uint32_t MaxLevel() const noexcept;

    private:
        struct HeightRange
        {
            float Min;
            float Max;
        };

        // the nodes of one face at one level, row by row
        struct HeightLevel
        {
            std::vector<float> Min;
            std::vector<float> Max;
        };

        // the bounds of 4 nodes, one per lane
        struct NodeBounds4
        {
            math::DoubleVector3x4 Centre;
            math::DoubleVector3x4 BoundCentre;
            math::DoubleVector BoundRadius;
            math::DoubleVector DrawnMin;
            math::DoubleVector DrawnMax;
        };

        [[nodiscard]] HeightRange rangeOf(uint32_t face, uint32_t level, uint32_t x, uint32_t y) const noexcept;
        [[nodiscard]] NodeBounds4 boundsOf(const std::array<LodNode, 4>& nodes, double height_scale) const noexcept;
        [[nodiscard]] uint32_t hiddenLanes(const NodeBounds4& bounds, const math::Double3& eye) const noexcept;
        [[nodiscard]] uint32_t splitLanes(const std::array<LodNode, 4>& nodes, const NodeBounds4& bounds,
                                          const LodView& view) const noexcept;
        void insertSplit(const LodNode& node);
        // Splits a node and every ancestor that is not split yet; returns the count of new splits
        uint32_t forceSplit(uint32_t level, uint64_t nested);
        [[nodiscard]] uint32_t balance();
        void emitLeaves(const LodView& view, std::vector<LodPatch>& leaves);
        [[nodiscard]] uint32_t coarserEdgesOf(const LodNode& node) const;

        double radius;
        uint32_t dataOrder;
        uint32_t maxLevel;
        // per face, per level 0..dataOrder: the min and max elevation (m) a bilinear sample can take in each node
        std::vector<std::vector<HeightLevel>> ranges;
        // the split nodes of the current selection, key = (level << 48) | nested index, and the same nodes per level
        LodNodeSet splitNodes;
        std::vector<std::vector<uint64_t>> splitByLevel;
        math::DoubleFrustumSoA frustum{};
        std::vector<LodNode> pending;
        std::vector<LodNode> leafNodes;
    };
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOD_HPP
