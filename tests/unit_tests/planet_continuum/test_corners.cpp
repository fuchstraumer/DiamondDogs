#include <gtest/gtest.h>

#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace
{
    using continuum::sphere::SphereMeshData;

    constexpr double k_RadiusKm = 6371.0;

    [[nodiscard]] bool ShareASide(const SphereMeshData& mesh, uint32_t cell, uint32_t other)
    {
        const std::span<const uint32_t> sides{ &mesh.CellNbrs[size_t{ cell } * 4u], 4u };
        return std::ranges::find(sides, other) != sides.end();
    }

    TEST(CornersTests, EveryCellIsInFourCornersAndEachKnowsTheOther)
    {
        const SphereMeshData mesh = continuum::sphere::BuildSphereMesh(4u, k_RadiusKm);
        const size_t cellCount = static_cast<size_t>(mesh.CellCount);
        // Euler: corners = sides - cells + 2, and there are two sides per cell
        ASSERT_EQ(mesh.CornerCells.size(), (cellCount + 2u) * 4u);
        ASSERT_EQ(mesh.CellCorners.size(), cellCount * 4u);

        for (uint32_t cell = 0; cell < cellCount; ++cell)
        {
            std::array<uint32_t, 4> corners{};

            for (size_t k = 0; k < 4u; ++k)
            {
                const uint32_t packed = mesh.CellCorners[(size_t{ cell } * 4u) + k];
                corners[k] = packed & continuum::sphere::k_CornerIndexMask;
                ASSERT_LT(corners[k], cellCount + 2u);
                EXPECT_EQ(mesh.CornerCells[(size_t{ corners[k] } * 4u) + (packed >> continuum::sphere::k_CornerSlotShift)], cell);
            }

            std::ranges::sort(corners);
            EXPECT_EQ(std::ranges::adjacent_find(corners), corners.end());
        }
    }

    // An element treats two cells one after the other as joined, and two across as not.
    TEST(CornersTests, CellsStandInOrderRoundACorner)
    {
        const SphereMeshData mesh = continuum::sphere::BuildSphereMesh(4u, k_RadiusKm);
        int32_t ofThree = 0;

        for (size_t corner = 0; corner < mesh.CornerCells.size() / 4u; ++corner)
        {
            const std::span<const uint32_t> cells{ &mesh.CornerCells[corner * 4u], 4u };

            if (std::ranges::find(cells, continuum::sphere::k_NoCell) != cells.end())
            {
                // self, side, none, side: all three share sides
                ++ofThree;
                EXPECT_TRUE(ShareASide(mesh, cells[0], cells[1]));
                EXPECT_TRUE(ShareASide(mesh, cells[1], cells[3]));
                EXPECT_TRUE(ShareASide(mesh, cells[3], cells[0]));
                continue;
            }

            for (size_t slot = 0; slot < 4u; ++slot)
            {
                EXPECT_TRUE(ShareASide(mesh, cells[slot], cells[(slot + 1u) % 4u]));
            }

            EXPECT_FALSE(ShareASide(mesh, cells[0], cells[2]));
            EXPECT_FALSE(ShareASide(mesh, cells[1], cells[3]));
        }

        EXPECT_EQ(ofThree, 8);
    }
}
