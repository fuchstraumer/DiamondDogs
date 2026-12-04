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

    inline constexpr uint32_t k_PlateStatCellCount = 3u;
    inline constexpr uint32_t k_PlateStatStepStride = 27u;
    inline constexpr uint32_t k_PassiveMarginStatsWords = 1152u;
    inline constexpr uint32_t k_LiveOffsetHeaderWords = 64u;
    inline constexpr uint32_t k_PairStatStride = 5u;
    inline constexpr uint32_t k_CollisionStateWords = 91u;
    inline constexpr uint32_t k_BkeSlotStride = 3u;
    inline constexpr uint32_t k_ShardCellStride = 4u;
    inline constexpr uint32_t k_ShardStateWords = 80u;
    inline constexpr uint32_t k_RiftJobWords = 15u;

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
        PlatesTimes4,
        PlateMotion,
        PlateStats,
        PairStats,
        Cells,
        CellsTimes2,
        LiveGroups,
        IndirectDispatch,
        EighthPoints,
        JfaTiles,
        CollisionState,
        CollideDispatch,
        BkeState,
        ShardState,
        RiftJob,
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
        case BufferExtent::PlatesTimes4:
            return plates * 4u;
        case BufferExtent::PlateMotion:
            return plates * 20u;
        case BufferExtent::PlateStats:
            return plates * (k_PlateStatStepStride + 2u) + k_PassiveMarginStatsWords;
        case BufferExtent::PairStats:
            return plates * plates * k_PairStatStride;
        case BufferExtent::Cells:
            return plates * points;
        case BufferExtent::CellsTimes2:
            return plates * points * 2u;
        case BufferExtent::LiveGroups:
            return static_cast<size_t>(LiveGroupCount(size));
        case BufferExtent::IndirectDispatch:
            return 3u;
        case BufferExtent::EighthPoints:
            return points / 8u;
        case BufferExtent::JfaTiles:
            return std::max<size_t>(1u, (points + 255u) / 256u);
        case BufferExtent::CollisionState:
            return k_CollisionStateWords;
        case BufferExtent::CollideDispatch:
            return 12u;
        case BufferExtent::BkeState:
            return (points / 2u) * k_BkeSlotStride;
        case BufferExtent::ShardState:
            return k_ShardStateWords;
        case BufferExtent::RiftJob:
            return k_RiftJobWords;
        case BufferExtent::LiveDispatch:
            return 6u;
        case BufferExtent::ShardDispatch:
            return 12u;
        default:
            return 0u;
        }
    }
}

#endif // !DIAMOND_DOGS_PLANET_BUFFER_SIZES_HPP
