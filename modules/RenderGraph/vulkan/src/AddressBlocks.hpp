#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
#include "FramePlan.hpp"
#include <vulkan/vulkan_core.h>
#include <cstdint>

// AddressBlocks.cpp: the graph's mapped buffer of address blocks (the README, "Device addresses"). Each block of each
// pass has one slice per set instance, so the CPU writes a slice only when the GPU is done with that frame slot.
namespace loom
{

struct GraphImpl;

// Realize: lays out the slices and asks for the buffer. After CreateDescriptors, which gives each pass its Phases.
void CreateAddressBlocks(GraphImpl& graph, int32_t frame_slots);

// Asks for the mapping once the buffer exists, and fills it with zeros. Complete for a graph with no block. A failure
// is permanent, and goes to the sink once.
[[nodiscard]] ResourceReadiness PollAddressBlocks(GraphImpl& graph);

// The descriptor of an AddressBlock slot in one set instance
[[nodiscard]] VkDescriptorBufferInfo AddressBlockInfo(const GraphImpl& graph, int32_t slot_index, int32_t instance);

// Writes a buffer's device address where a Pointer slot stores it
void WriteAddress(GraphImpl& graph, int32_t slot_index, int32_t instance, uint64_t address);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
