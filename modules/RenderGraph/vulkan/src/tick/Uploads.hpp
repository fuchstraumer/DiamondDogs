#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_TICK_UPLOADS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_TICK_UPLOADS_HPP
#include <cstdint>

// What the CPU writes for one frame slot: the LoomFrame values, the host-written rows and the descriptor sets.
namespace loom
{

struct GraphImpl;

// The LoomFrame values of this Tick
void UpdateFrameConstants(GraphImpl& graph);

// Copies what the frame slot's objects of the host-written rows have not seen yet. The GPU is done with the slot,
// and the submit makes the writes visible to it.
void FlushHostRows(GraphImpl& graph, int32_t frame_slot);

// Rewrites the frame slot's descriptor sets, and the addresses in its address blocks, where a row changed epoch since
// the last write. The GPU must be done with the slot.
void WriteDescriptors(GraphImpl& graph, int32_t frame_slot);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_TICK_UPLOADS_HPP
