#include <gtest/gtest.h>

#include "CellSplit.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace
{
    using continuum::sphere::SphereMeshData;
    using continuum::sphere::SplitMeshes;

    constexpr uint32_t k_CoarseOrder = 5u;
    constexpr double k_RadiusKm = 6371.0;

    class CellSplit : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            coarse = new SphereMeshData{ continuum::sphere::BuildSphereMesh(k_CoarseOrder, k_RadiusKm) };
            fine = new SphereMeshData{ continuum::sphere::BuildSphereMesh(k_CoarseOrder + 1u, k_RadiusKm) };
        }

        static void TearDownTestSuite()
        {
            delete coarse;
            delete fine;
        }

        [[nodiscard]] static SplitMeshes Meshes()
        {
            return SplitMeshes{ *coarse, *fine };
        }

        // Continents with cliffs at the coast, and hills on them
        [[nodiscard]] static std::vector<float> RoughCrust()
        {
            std::vector<float> thickness;
            thickness.reserve(coarse->CellDirs.size());

            for (const math::Double3& dir : coarse->CellDirs)
            {
                const double hills = std::sin(31.0 * dir.x) * std::cos(23.0 * dir.y + 4.0 * dir.z);
                const bool isContinent = std::sin(5.0 * dir.x + 1.0) + std::cos(4.0 * dir.y) > 0.6;
                thickness.push_back(isContinent ? static_cast<float>(36.0 + 9.0 * hills) : 0.0f);
            }

            return thickness;
        }

        [[nodiscard]] static double Sum(std::span<const float> values)
        {
            double sum = 0.0;

            for (const float value : values)
            {
                sum += static_cast<double>(value);
            }

            return sum;
        }

        static void ExpectParentsAreMeans(std::span<const float> parents, std::span<const float> children)
        {
            for (size_t p = 0u; p < parents.size(); ++p)
            {
                const double mean = Sum(children.subspan(p * 4u, 4u)) / 4.0;
                ASSERT_NEAR(mean, static_cast<double>(parents[p]), 1.0e-5) << "parent " << p;
            }
        }

        static void ExpectInRangeOfNeighbors(std::span<const float> parents, std::span<const float> children)
        {
            for (size_t p = 0u; p < parents.size(); ++p)
            {
                float lowest = parents[p];
                float highest = parents[p];

                for (size_t k = 0u; k < 4u; ++k)
                {
                    const float value = parents[coarse->CellNbrs[p * 4u + k]];
                    lowest = std::min(lowest, value);
                    highest = std::max(highest, value);
                }

                for (size_t c = p * 4u; c < p * 4u + 4u; ++c)
                {
                    ASSERT_GE(children[c], lowest) << "parent " << p;
                    ASSERT_LE(children[c], highest) << "parent " << p;
                }
            }
        }

        static inline SphereMeshData* coarse = nullptr;
        static inline SphereMeshData* fine = nullptr;
    };
}

TEST_F(CellSplit, ThicknessKeepsItsSumAndItsRange)
{
    const std::vector<float> parents = RoughCrust();
    std::vector<float> children(fine->CellDirs.size(), -1.0f);
    continuum::sphere::SplitValues(Meshes(), 1, parents, children);
    ExpectParentsAreMeans(parents, children);
    ExpectInRangeOfNeighbors(parents, children);
    EXPECT_NEAR(Sum(children) / (4.0 * Sum(parents)), 1.0, 1.0e-8);
}

TEST_F(CellSplit, AnEvenFieldStaysEven)
{
    const std::vector<float> parents(coarse->CellDirs.size(), 36.7f);
    std::vector<float> children(fine->CellDirs.size(), 0.0f);
    continuum::sphere::SplitValues(Meshes(), 1, parents, children);
    EXPECT_TRUE(std::ranges::all_of(children, [](float value) { return value == 36.7f; }));
}

// A smooth field must come out nearly as if it had been sampled on the fine cells. Copies of the parent miss
// it by about a quarter of the rise across a cell.
TEST_F(CellSplit, ASmoothSlopeHasNoStairs)
{
    const auto slope = [](const math::Double3& dir) { return 10.0 * dir.x + 7.0 * dir.y - 4.0 * dir.z; };
    std::vector<float> parents;

    for (const math::Double3& dir : coarse->CellDirs)
    {
        parents.push_back(static_cast<float>(slope(dir)));
    }

    std::vector<float> children(fine->CellDirs.size(), 0.0f);
    continuum::sphere::SplitValues(Meshes(), 1, parents, children);
    double splitError = 0.0;
    double copyError = 0.0;

    for (size_t c = 0u; c < children.size(); ++c)
    {
        const double truth = slope(fine->CellDirs[c]);
        splitError += std::pow(static_cast<double>(children[c]) - truth, 2.0);
        copyError += std::pow(static_cast<double>(parents[c / 4u]) - truth, 2.0);
    }

    EXPECT_LT(std::sqrt(splitError / copyError), 0.1);
}

TEST_F(CellSplit, ComponentsDoNotMix)
{
    const std::vector<float> first = RoughCrust();
    std::vector<float> pairs;

    for (const float value : first)
    {
        pairs.push_back(value);
        pairs.push_back(-3.0f);
    }

    std::vector<float> alone(fine->CellDirs.size(), 0.0f);
    std::vector<float> together(fine->CellDirs.size() * 2u, 0.0f);
    continuum::sphere::SplitValues(Meshes(), 1, first, alone);
    continuum::sphere::SplitValues(Meshes(), 2, pairs, together);

    for (size_t c = 0u; c < alone.size(); ++c)
    {
        ASSERT_EQ(together[c * 2u], alone[c]);
        ASSERT_EQ(together[c * 2u + 1u], -3.0f);
    }
}

TEST_F(CellSplit, SharesKeepTheirSumAndStayPossible)
{
    const std::vector<float> thickness = RoughCrust();
    std::vector<float> childThickness(fine->CellDirs.size(), 0.0f);
    continuum::sphere::SplitValues(Meshes(), 1, thickness, childThickness);
    std::vector<float> stiffness;

    for (size_t p = 0u; p < thickness.size(); ++p)
    {
        const double share = std::sin(19.0 * coarse->CellDirs[p].y + 3.0 * coarse->CellDirs[p].x);
        stiffness.push_back(thickness[p] * static_cast<float>(share));
    }

    std::vector<float> children(fine->CellDirs.size(), 0.0f);
    continuum::sphere::SplitShares(Meshes(), thickness, childThickness, stiffness, children);

    for (size_t p = 0u; p < stiffness.size(); ++p)
    {
        ASSERT_NEAR(Sum(std::span{ children }.subspan(p * 4u, 4u)),
                    4.0 * static_cast<double>(stiffness[p]),
                    5.0e-5);
    }

    for (size_t c = 0u; c < children.size(); ++c)
    {
        ASSERT_LE(std::abs(children[c]), childThickness[c] * 1.00001f);
    }
}

TEST_F(CellSplit, NewSeaFloorHasAnAgeAndNotASpeed)
{
    // a continental margin of 21 km beside sea floor: some of its children are thin enough to be sea floor
    std::vector<float> thickness;
    std::vector<float> state;

    for (const math::Double3& dir : coarse->CellDirs)
    {
        const float km = static_cast<float>(std::clamp(21.0 + 400.0 * dir.z, 0.0, 36.0));
        const bool isSeaFloor = km <= 20.0f;
        thickness.push_back(km);
        state.push_back(isSeaFloor ? 80.0f : 33.0f);
        state.push_back(isSeaFloor ? 2.0f : 1.0f);
    }

    std::vector<float> childThickness(fine->CellDirs.size(), 0.0f);
    std::vector<float> children(fine->CellDirs.size() * 2u, -1.0f);
    std::vector<float> heights(fine->CellDirs.size(), 9.0f);
    continuum::sphere::SplitValues(Meshes(), 1, thickness, childThickness);
    continuum::sphere::SplitOceanState(Meshes(), thickness, childThickness, state, children);
    continuum::sphere::SeaFloorHeights(childThickness, children, heights);
    int32_t changedKind = 0;

    for (size_t c = 0u; c < childThickness.size(); ++c)
    {
        const bool isSeaFloor = childThickness[c] <= 20.0f;
        const bool parentWasSeaFloor = thickness[c / 4u] <= 20.0f;
        changedKind += (isSeaFloor != parentWasSeaFloor) ? 1 : 0;
        const float speedOrAge = children[c * 2u];

        if (isSeaFloor)
        {
            ASSERT_TRUE(speedOrAge == 80.0f || speedOrAge == 0.0f) << speedOrAge;
            ASSERT_NEAR(heights[c], -2.5 - 0.35 * std::sqrt(static_cast<double>(speedOrAge)), 1.0e-5);
        }
        else
        {
            ASSERT_EQ(speedOrAge, parentWasSeaFloor ? 0.0f : 33.0f);
            ASSERT_EQ(heights[c], 0.0f);
        }
    }

    EXPECT_GT(changedKind, 0);
}

TEST_F(CellSplit, VelocitiesOfATurningPlanetStayOnTheGround)
{
    const math::Double3 axis{ 0.01, -0.02, 0.015 };
    std::vector<float> parents;

    for (const math::Double3& dir : coarse->CellDirs)
    {
        const math::Double3 velocity = axis.Cross(dir * k_RadiusKm);
        parents.insert(parents.end(),
                       { static_cast<float>(velocity.x),
                         static_cast<float>(velocity.y),
                         static_cast<float>(velocity.z),
                         0.0f });
    }

    std::vector<float> children(fine->CellDirs.size() * 4u, 0.0f);
    continuum::sphere::SplitValues(Meshes(), 4, parents, children);
    continuum::sphere::ProjectVelocitiesToGround(*fine, children);

    for (size_t c = 0u; c < fine->CellDirs.size(); ++c)
    {
        const math::Double3 velocity{ children[c * 4u], children[c * 4u + 1u], children[c * 4u + 2u] };
        ASSERT_NEAR(velocity.Dot(fine->CellDirs[c]), 0.0, 1.0e-3);
        ASSERT_LT((velocity - axis.Cross(fine->CellDirs[c] * k_RadiusKm)).Length(), 1.5);
    }
}
