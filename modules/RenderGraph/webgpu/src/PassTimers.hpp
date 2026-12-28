#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_PASS_TIMERS_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_PASS_TIMERS_HPP
#include "GpuTiming.hpp"
#include <webgpu/webgpu_cpp.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

// The GPU time of each pass, for PassTimestamps::On. WebGPU writes a timestamp only where a pass encoder begins or ends, so
// each dispatch gets a compute pass of its own while the timers exist. A GPU that cannot time its passes gets one time for
// the whole frame instead, and its dispatches share their compute passes.
namespace loom
{
    struct CompiledData;

    class PassTimers
    {
    public:
        PassTimers(const wgpu::Device& device, const CompiledData& data);
        ~PassTimers();
        PassTimers(const PassTimers&) = delete;
        PassTimers& operator=(const PassTimers&) = delete;

        // false on a GPU whose timestamps are right for a whole frame only. Timings is then empty, and TopLevelNanoseconds
        // is the frame.
        [[nodiscard]] bool TimesPasses() const noexcept;
        // Before the first command of a frame
        void BeginFrame(const wgpu::CommandEncoder& encoder) const;
        // The timestamps of a pass that has one encoder, or nothing for a pass that gets no time
        [[nodiscard]] std::optional<wgpu::PassTimestampWrites> WritesOf(int32_t pass_index) const noexcept;
        // A Record pass that has no encoder of its own: an empty compute pass before the callback and one after it
        void MarkBegin(const wgpu::CommandEncoder& encoder, int32_t pass_index) const;
        void MarkEnd(const wgpu::CommandEncoder& encoder, int32_t pass_index) const;

        // After the last pass of a frame: copies its timestamps out. A frame that finds no free readback has no timings.
        void Resolve(const wgpu::CommandEncoder& encoder, int64_t frame_index, std::span<const int32_t> runs);
        // After the submit
        void MapResults();
        // Reads the frames that arrived. Never waits.
        void Collect();
        [[nodiscard]] const std::optional<rhi::GpuTimingBlock>& Latest() const noexcept;

    private:
        enum class ReadbackState : uint8_t
        {
            Invalid = 0,
            Free = 1,
            Mapping = 2,
            Mapped = 3
        };

        struct Readback
        {
            wgpu::Buffer Buffer;
            // the map callback has a share, so one that comes after the graph is gone writes to live memory
            std::shared_ptr<ReadbackState> State;
            uint64_t Submission{ 0u };
            std::vector<int32_t> Runs;
        };

        // The most frames whose timestamps can be on their way back at once
        constexpr static size_t k_ReadbackCount = 4u;

        void read(Readback& readback);
        void readPasses(std::span<const uint64_t> stamps, std::span<const int32_t> runs, rhi::GpuTimingBlock& block) const;
        void writeEmptyPass(const wgpu::CommandEncoder& encoder, int32_t first_query) const;

        wgpu::QuerySet queries;
        wgpu::Buffer resolved;
        uint32_t queryCount{ 0u };
        bool timesPasses{ true };
        std::vector<int32_t> firstQueries;      // [pass]: -1 for a pass that gets no time
        std::vector<int32_t> lastQueries;       // [pass]
        std::vector<uint64_t> hashes;           // [pass]: the hash of the pass's key name
        std::array<Readback, k_ReadbackCount> readbacks;
        Readback* recorded{ nullptr };          // what Resolve filled, until MapResults
        std::optional<rhi::GpuTimingBlock> latest;
    };

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_PASS_TIMERS_HPP
