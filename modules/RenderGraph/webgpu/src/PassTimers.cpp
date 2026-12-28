#include "PassTimers.hpp"
#include "Records.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <webgpu/webgpu_cpp.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace loom
{

namespace
{

    // The most queries that WebGPU allows in one set
    constexpr int32_t k_MaxQueries = 4096;
    constexpr int32_t k_EncoderQueries = 2;
    // two empty compute passes. Each writes both of its timestamps, because the Emscripten binding does not pass on
    // an index that is left undefined
    constexpr int32_t k_MarkedQueries = 4;
    // a whole frame has the marks of a Record pass: one before its first command and one after its last
    constexpr int32_t k_FrameBeginQuery = 0;
    constexpr int32_t k_FrameEndQuery = 2;
    constexpr int32_t k_FrameLastQuery = 3;

    // WebGPU gives nanoseconds
    double NanosecondsBetween(uint64_t begin, uint64_t end) noexcept;
    // PowerVR (the Pixel 10) writes the timestamps of a pass after the work that is queued behind it
    bool CanTimePasses(const wgpu::Device& device);

}

    PassTimers::PassTimers(const wgpu::Device& device, const CompiledData& data) :
        timesPasses{ CanTimePasses(device) }
    {
        int32_t nextQuery = timesPasses ? 0 : k_MarkedQueries;

        for (size_t passIndex = 0u; passIndex < data.Passes.size(); ++passIndex)
        {
            const CompiledPass& pass = data.Passes[passIndex];
            const bool hasEncoder = pass.Kind != PassKind::Record || pass.AttachmentCount > 0;
            const int32_t count = hasEncoder ? k_EncoderQueries : k_MarkedQueries;
            const bool fits = timesPasses && nextQuery + count <= k_MaxQueries;
            firstQueries.push_back(fits ? nextQuery : -1);
            lastQueries.push_back(fits ? nextQuery + count - 1 : -1);
            hashes.push_back(rhi::HashGpuTimerName(data.Frozen.Passes[passIndex].Key.Name));
            nextQuery += fits ? count : 0;
        }

        queryCount = static_cast<uint32_t>(std::max(nextQuery, k_EncoderQueries));

        wgpu::QuerySetDescriptor queryInfo{};
        queryInfo.label = "loom pass timers";
        queryInfo.type = wgpu::QueryType::Timestamp;
        queryInfo.count = queryCount;
        queries = device.CreateQuerySet(&queryInfo);

        wgpu::BufferDescriptor bufferInfo{};
        bufferInfo.label = "loom resolved timers";
        bufferInfo.usage = wgpu::BufferUsage::QueryResolve | wgpu::BufferUsage::CopySrc;
        bufferInfo.size = uint64_t{ queryCount } * sizeof(uint64_t);
        resolved = device.CreateBuffer(&bufferInfo);

        bufferInfo.label = "loom timer readback";
        bufferInfo.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;

        for (Readback& readback : readbacks)
        {
            readback.Buffer = device.CreateBuffer(&bufferInfo);
            readback.State = std::make_shared<ReadbackState>(ReadbackState::Free);
            readback.Runs.reserve(data.Passes.size());
        }
    }

    PassTimers::~PassTimers()
    {
        for (const Readback& readback : readbacks)
        {
            readback.Buffer.Destroy();
        }

        resolved.Destroy();
        queries.Destroy();
    }

    bool PassTimers::TimesPasses() const noexcept
    {
        return timesPasses;
    }

    void PassTimers::BeginFrame(const wgpu::CommandEncoder& encoder) const
    {
        if (!timesPasses)
        {
            writeEmptyPass(encoder, k_FrameBeginQuery);
        }
    }

    std::optional<wgpu::PassTimestampWrites> PassTimers::WritesOf(int32_t pass_index) const noexcept
    {
        if (firstQueries[pass_index] < 0)
        {
            return std::nullopt;
        }

        wgpu::PassTimestampWrites writes{};
        writes.querySet = queries;
        writes.beginningOfPassWriteIndex = static_cast<uint32_t>(firstQueries[pass_index]);
        writes.endOfPassWriteIndex = static_cast<uint32_t>(lastQueries[pass_index]);
        return writes;
    }

    void PassTimers::MarkBegin(const wgpu::CommandEncoder& encoder, int32_t pass_index) const
    {
        writeEmptyPass(encoder, firstQueries[pass_index]);
    }

    void PassTimers::MarkEnd(const wgpu::CommandEncoder& encoder, int32_t pass_index) const
    {
        writeEmptyPass(encoder, lastQueries[pass_index] < 0 ? -1 : lastQueries[pass_index] - 1);
    }

    void PassTimers::Resolve(const wgpu::CommandEncoder& encoder, int64_t frame_index, std::span<const int32_t> runs)
    {
        const auto isFree = [](const Readback& readback)
        {
            return *readback.State == ReadbackState::Free;
        };

        const auto readback = std::ranges::find_if(readbacks, isFree);
        recorded = readback == readbacks.end() ? nullptr : &*readback;

        if (recorded == nullptr)
        {
            return;
        }

        if (!timesPasses)
        {
            writeEmptyPass(encoder, k_FrameEndQuery);
        }

        recorded->Submission = static_cast<uint64_t>(frame_index);
        recorded->Runs.assign(runs.begin(), runs.end());
        encoder.ResolveQuerySet(queries, 0u, queryCount, resolved, 0u);
        encoder.CopyBufferToBuffer(resolved, 0u, recorded->Buffer, 0u, resolved.GetSize());
    }

    void PassTimers::MapResults()
    {
        if (recorded == nullptr)
        {
            return;
        }

        const std::shared_ptr<ReadbackState> state = recorded->State;
        *state = ReadbackState::Mapping;

        const auto onMapped = [state](wgpu::MapAsyncStatus status, wgpu::StringView)
        {
            *state = status == wgpu::MapAsyncStatus::Success ? ReadbackState::Mapped : ReadbackState::Free;
        };

        recorded->Buffer.MapAsync(wgpu::MapMode::Read, 0u, resolved.GetSize(), wgpu::CallbackMode::AllowSpontaneous, onMapped);
        recorded = nullptr;
    }

    void PassTimers::Collect()
    {
        for (Readback& readback : readbacks)
        {
            if (*readback.State != ReadbackState::Mapped)
            {
                continue;
            }

            // the maps can arrive out of order, and only the newest frame counts
            if (!latest.has_value() || readback.Submission >= latest->Submission)
            {
                read(readback);
            }

            readback.Buffer.Unmap();
            *readback.State = ReadbackState::Free;
        }
    }

    const std::optional<rhi::GpuTimingBlock>& PassTimers::Latest() const noexcept
    {
        return latest;
    }

    void PassTimers::read(Readback& readback)
    {
        const void* const mapped = readback.Buffer.GetConstMappedRange(0u, resolved.GetSize());

        if (mapped == nullptr)
        {
            return;
        }

        const std::span<const uint64_t> stamps{ static_cast<const uint64_t*>(mapped), queryCount };
        rhi::GpuTimingBlock& block = latest.has_value() ? *latest : latest.emplace();
        block.Submission = readback.Submission;
        block.Timings.clear();
        block.TopLevelNanoseconds = 0.0;
        block.DroppedScopes = 0u;

        if (timesPasses)
        {
            readPasses(stamps, readback.Runs, block);
        }
        else
        {
            block.TopLevelNanoseconds = NanosecondsBetween(stamps[k_FrameBeginQuery], stamps[k_FrameLastQuery]);
        }
    }

    void PassTimers::readPasses(std::span<const uint64_t> stamps, std::span<const int32_t> runs, rhi::GpuTimingBlock& block) const
    {
        for (const int32_t passIndex : runs)
        {
            if (firstQueries[passIndex] < 0)
            {
                ++block.DroppedScopes;
                continue;
            }

            const double nanoseconds = NanosecondsBetween(stamps[firstQueries[passIndex]], stamps[lastQueries[passIndex]]);
            block.Timings.push_back(rhi::GpuTiming{ .Hash = hashes[passIndex], .Depth = 0u, .Nanoseconds = nanoseconds });
            block.TopLevelNanoseconds += nanoseconds;
        }
    }

    void PassTimers::writeEmptyPass(const wgpu::CommandEncoder& encoder, int32_t first_query) const
    {
        if (first_query < 0)
        {
            return;
        }

        wgpu::PassTimestampWrites writes{};
        writes.querySet = queries;
        writes.beginningOfPassWriteIndex = static_cast<uint32_t>(first_query);
        writes.endOfPassWriteIndex = static_cast<uint32_t>(first_query) + 1u;
        wgpu::ComputePassDescriptor info{};
        info.timestampWrites = &writes;
        encoder.BeginComputePass(&info).End();
    }

namespace
{

    double NanosecondsBetween(uint64_t begin, uint64_t end) noexcept
    {
        // WebGPU does not promise that timestamps rise
        return end > begin ? static_cast<double>(end - begin) : 0.0;
    }

    bool CanTimePasses(const wgpu::Device& device)
    {
        wgpu::AdapterInfo info{};
        const bool hasInfo = device.GetAdapterInfo(&info) == wgpu::Status::Success;
        return !hasInfo || std::string_view{ info.vendor } != "img-tec";
    }

}

}
