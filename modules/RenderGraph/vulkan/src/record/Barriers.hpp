#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_RECORD_BARRIERS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_RECORD_BARRIERS_HPP
#include "RhiFlags.hpp"
#include <cstdint>

namespace rhi
{
    struct CommandBuffer;
}

// Records the barrier batches, and the clears and poison fills that need them.
namespace loom
{

struct GraphImpl;
struct BarrierBatch;
struct CompiledData;
enum class QueueLane : uint8_t;

// Realize: fills graph.CopyAspects, the aspects each copy's image barriers name, so that RecordBatch does not look
// up the format again
void PrepareBarrierAspects(GraphImpl& graph);

// The aspects of an image row: depth (and stencil) for a depth format, color for the rest and for frame targets
[[nodiscard]] rhi::ImageAspect AspectOfRow(const CompiledData& data, int32_t row);

// The lane of a segment; for -1 (the whole frame on one queue), the graphics lane, or the
// compute lane with a SoleQueue
[[nodiscard]] QueueLane LaneOfSegment(const GraphImpl& graph, int32_t segment);

// True when the segment records this barrier: always for -1, else when PlanQueues gave it to the segment
[[nodiscard]] bool SegmentRecords(const GraphImpl& graph, int32_t barrier, int32_t segment);

// One batch, one vkCmdPipelineBarrier2 with one global barrier (plan decision B5). Every buffer uses concurrent
// sharing, so a memory barrier over the union of the rows' scopes orders the same work as one barrier per row.
// Images (step 6) need their own barriers for layout changes. ExplainLastTick still lists each row.
// `segment` -1: every barrier of the batch. Otherwise only the barriers that PlanQueues gave to that segment.
void RecordBatch(GraphImpl& graph, rhi::CommandBuffer& command_buffer, const BarrierBatch& batch, int32_t segment);

// Zeroes each copy in plan.Clears: the whole buffer, or every mip and layer of an image (in General).
void RecordClears(const GraphImpl& graph, rhi::CommandBuffer& command_buffer);

// LoomDebugModes::Poison: picks the copies that this frame fills with the poison word, into PoisonCopies and
// PoisonImages. A color image that starts its epoch here moves to General in the fill, so its sync entry starts in
// General. Call it before PlanBarriers.
void PlanPoison(GraphImpl& graph);

// LoomDebugModes::Poison: the copies that PlanPoison chose. Every earlier command goes before the fills, and the
// fills go before every later command, so the planned barriers need not know about them.
void RecordPoison(const GraphImpl& graph, rhi::CommandBuffer& command_buffer);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_RECORD_BARRIERS_HPP
