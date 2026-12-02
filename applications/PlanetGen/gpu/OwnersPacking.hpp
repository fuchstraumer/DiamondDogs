#pragma once
#include "math/MathStorage.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace planet
{
    // The GPU stores Owners as two 32-bit words per world point (best, then second), not as an int4: the passes
    // that read Owners are bound by memory bandwidth, so half the bytes is most of their time. One word is
    // (plate + 1) in the top 6 bits and the cell in the low 26 bits; 0 means "no plate" (plate -1, cell -1).
    // 26 bits hold every cell up to HEALPix order 11; 6 bits hold plate ids up to 62. The shader side is
    // PackOwner/UnpackOwner in Core/Types.slang and must match this.
    inline constexpr uint32_t k_OwnerCellBits = 26u;
    inline constexpr uint32_t k_OwnerCellMask = (1u << k_OwnerCellBits) - 1u;
    inline constexpr size_t k_OwnerWordsPerPoint = 2u;

    [[nodiscard]] constexpr uint32_t PackOwner(int32_t plate, int32_t cell) noexcept
    {
        if (plate < 0)
        {
            return 0u;
        }

        return (static_cast<uint32_t>(plate + 1) << k_OwnerCellBits) | (static_cast<uint32_t>(cell) & k_OwnerCellMask);
    }

    [[nodiscard]] constexpr int32_t OwnerPlate(uint32_t word) noexcept
    {
        return static_cast<int32_t>(word >> k_OwnerCellBits) - 1;
    }

    [[nodiscard]] constexpr int32_t OwnerCell(uint32_t word) noexcept
    {
        return (OwnerPlate(word) < 0) ? -1 : static_cast<int32_t>(word & k_OwnerCellMask);
    }

    /** Packs int4 owners (best plate, best cell, second plate, second cell) into the GPU layout. */
    [[nodiscard]] inline std::vector<uint32_t> PackOwners(std::span<const math::Int4> owners)
    {
        std::vector<uint32_t> packed(owners.size() * k_OwnerWordsPerPoint);

        for (size_t point = 0u; point < owners.size(); ++point)
        {
            packed[point * 2u] = PackOwner(owners[point].x, owners[point].y);
            packed[point * 2u + 1u] = PackOwner(owners[point].z, owners[point].w);
        }

        return packed;
    }

    /** Unpacks GPU Owners bytes into int4 owners (best plate, best cell, second plate, second cell). */
    [[nodiscard]] inline std::vector<math::Int4> UnpackOwners(std::span<const std::byte> bytes)
    {
        const size_t points = bytes.size() / (k_OwnerWordsPerPoint * sizeof(uint32_t));
        std::vector<math::Int4> owners(points);

        for (size_t point = 0u; point < points; ++point)
        {
            uint32_t words[2];
            std::memcpy(words, bytes.data() + point * sizeof(words), sizeof(words));
            owners[point] = math::Int4{ OwnerPlate(words[0]), OwnerCell(words[0]), OwnerPlate(words[1]), OwnerCell(words[1]) };
        }

        return owners;
    }
}
