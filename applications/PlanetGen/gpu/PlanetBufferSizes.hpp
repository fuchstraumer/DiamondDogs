#pragma once
#ifndef DIAMOND_DOGS_PLANET_BUFFER_SIZES_HPP
#define DIAMOND_DOGS_PLANET_BUFFER_SIZES_HPP
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace planet
{
    inline constexpr uint32_t k_LiveGroupSize = 256u;
    inline constexpr uint32_t k_LiveGroupCells = k_LiveGroupSize * 4u;
    inline constexpr uint32_t k_SortGroupSize = 256u;

    struct StepSize
    {
        uint32_t PointCount{ 0u };
        uint32_t PlateCount{ 0u };
    };

    enum class BufferExtent : uint8_t
    {
        Invalid = 0,
        Points,
        PointsTimes2,
        PointsTimes4,
        Plates,
        PlatesPlusOne,
        PlatesSquared,
        PlatesTimes3,
        PlatesTimes4,
        PlatesTimes12,
        Cells,
        CellsTimes2,
        LiveGroups,
        IndirectDispatch,
        HalfPoints,
        EighthPoints,
        JfaTiles,
        CollideJob,
        CollideDispatch,
        CollideCounters,
        SignedVec3,
        EscapeHistogram,
        ShardPlateTotals,
        ShardJob,
        PassiveMarginStats,
        LiveDispatch,
        ShardDispatch,
    };

    struct StepBufferSpec
    {
        std::string_view Name;
        BufferExtent Extent{ BufferExtent::Invalid };
    };

    [[nodiscard]] inline uint32_t LiveGroupCount(StepSize size) noexcept
    {
        return size.PlateCount * ((size.PointCount + k_LiveGroupCells - 1u) / k_LiveGroupCells);
    }

    [[nodiscard]] inline size_t StepBufferWordCount(BufferExtent extent, StepSize size) noexcept
    {
        const size_t points = static_cast<size_t>(size.PointCount);
        const size_t plates = static_cast<size_t>(size.PlateCount);

        switch (extent)
        {
        case BufferExtent::Points:
            return points;
        case BufferExtent::PointsTimes2:
            return points * 2u;
        case BufferExtent::PointsTimes4:
            return points * 4u;
        case BufferExtent::Plates:
            return plates;
        case BufferExtent::PlatesPlusOne:
            return plates + 1u;
        case BufferExtent::PlatesSquared:
            return plates * plates;
        case BufferExtent::PlatesTimes3:
            return plates * 3u;
        case BufferExtent::PlatesTimes4:
            return plates * 4u;
        case BufferExtent::PlatesTimes12:
            return plates * 12u;
        case BufferExtent::Cells:
            return plates * points;
        case BufferExtent::CellsTimes2:
            return plates * points * 2u;
        case BufferExtent::LiveGroups:
            return static_cast<size_t>(LiveGroupCount(size));
        case BufferExtent::IndirectDispatch:
            return 3u;
        case BufferExtent::HalfPoints:
            return points / 2u;
        case BufferExtent::EighthPoints:
            return points / 8u;
        case BufferExtent::JfaTiles:
            return std::max<size_t>(1u, (points + 255u) / 256u);
        case BufferExtent::CollideJob:
            return 16u;
        case BufferExtent::CollideDispatch:
            return 12u;
        case BufferExtent::CollideCounters:
            return 8u;
        case BufferExtent::SignedVec3:
            return 3u;
        case BufferExtent::EscapeHistogram:
            return 64u;
        case BufferExtent::ShardPlateTotals:
            return 64u;
        case BufferExtent::ShardJob:
            return 16u;
        case BufferExtent::PassiveMarginStats:
            return 1152u;
        case BufferExtent::LiveDispatch:
            return 8u;
        case BufferExtent::ShardDispatch:
            return 16u;
        default:
            return 0u;
        }
    }
}

#endif // !DIAMOND_DOGS_PLANET_BUFFER_SIZES_HPP
