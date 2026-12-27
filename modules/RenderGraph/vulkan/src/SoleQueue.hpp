#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_SOLE_QUEUE_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_SOLE_QUEUE_HPP
#include "RhiHandle.hpp"
#include <cstdint>
#include <optional>

namespace rhi
{
    class Device;
}

// RealizeInputs::SoleQueue: a graph that runs on one compute queue, and never on the device's general queue.
namespace loom
{

struct CompiledData;
struct GraphImpl;
struct RealizeInputs;
enum class RealizeError : uint8_t;

// The family of a queue that the device gives out as a compute queue or a graphics queue. Nothing for another queue.
[[nodiscard]] std::optional<uint32_t> ComputeFamilyOf(const rhi::Device& device, rhi::QueueHandle queue);

// Invalid when the inputs give no SoleQueue, or when the graph can run on it. Reports LM710 for each pass and frame
// target that needs a graphics queue.
[[nodiscard]] RealizeError CheckSoleQueue(const CompiledData& data, const RealizeInputs& inputs);

// Puts the graph's one lane on the SoleQueue, if the inputs give one. After CheckSoleQueue accepted it, and before the
// command pools and the timers.
void PrepareSoleQueue(GraphImpl& graph, const RealizeInputs& inputs);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_SOLE_QUEUE_HPP
