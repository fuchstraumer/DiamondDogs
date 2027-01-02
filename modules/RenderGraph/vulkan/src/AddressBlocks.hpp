#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
#include "FramePlan.hpp"
#include <vulkan/vulkan_core.h>
#include <cstdint>

struct GraphicsResource;

// AddressBlocks.cpp: the graph's mapped buffer of address blocks, which store device addresses and descriptor handles (the
// README, "Device addresses" and "Descriptor handles"). Passes with compatible blocks share a slice
// (runtime/AddressSlices.hpp).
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

// Writes the value that the shader reads for `object` where a Pointer or a Handle slot stores it: a device address, or a
// descriptor handle
void WriteStoredValue(GraphImpl& graph, int32_t slot_index, int32_t instance, const GraphicsResource& object);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_ADDRESS_BLOCKS_HPP
