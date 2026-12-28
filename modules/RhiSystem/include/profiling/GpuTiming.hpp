#pragma once
#ifndef DIAMOND_DOGS_RHI_GPU_TIMING_HPP
#define DIAMOND_DOGS_RHI_GPU_TIMING_HPP
#include <cstdint>
#include <string_view>
#include <vector>

// What a GPU timer reports, in no API's vocabulary: rhi::GpuTimers fills it on Vulkan, and loom_webgpu on WebGPU
namespace rhi
{
    /** @brief 64-bit FNV-1a. Scope names are only hashed: the hash is the key for every record, result and lookup */
    [[nodiscard]] constexpr uint64_t HashGpuTimerName(std::string_view name) noexcept
    {
        uint64_t hash = 0xCBF29CE484222325ull;

        for (const char c : name)
        {
            hash ^= static_cast<uint8_t>(c);
            hash *= 0x100000001B3ull;
        }

        return hash;
    }

    struct GpuTiming
    {
        uint64_t Hash{ 0u };
        /** @brief 0 for a scope opened directly in the block, 1 inside one of those, and so on */
        uint32_t Depth{ 0u };
        double Nanoseconds{ 0.0 };
    };

    struct GpuTimingBlock
    {
        /** @brief The submission value the block was given: a frame number or a timeline value */
        uint64_t Submission{ 0u };
        /** @brief In record order. Record order and depth give the scope tree */
        std::vector<GpuTiming> Timings;
        /** @brief The sum of the depth 0 scopes: how long the queue was busy with this block's scoped work */
        double TopLevelNanoseconds{ 0.0 };
        uint32_t DroppedScopes{ 0u };
    };
}

#endif // !DIAMOND_DOGS_RHI_GPU_TIMING_HPP
