#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_RECORD_PASSES_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_RECORD_PASSES_HPP
#include <cstdint>

namespace rhi
{
    struct CommandBuffer;
}

// Records the passes of a frame in run order: dispatches, draws and Record callbacks.
namespace loom
{

struct GraphImpl;

// `segment` -1: the whole frame. Otherwise only the work of that segment (PlanQueues).
[[nodiscard]] bool RecordFrame(GraphImpl& graph,
                               rhi::CommandBuffer& command_buffer,
                               int32_t frame_slot,
                               uint64_t signal_value,
                               int32_t segment);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_RECORD_PASSES_HPP
