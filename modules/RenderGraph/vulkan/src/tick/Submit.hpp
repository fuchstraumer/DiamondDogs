#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_TICK_SUBMIT_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_TICK_SUBMIT_HPP
#include <cstdint>

// Submits the recorded frame, on one queue or cut into segments, and collects the GPU timings.
namespace loom
{

struct GraphImpl;

// Steps 6 and 7: records the plan's barrier batches and passes into the slot's command buffer, and submits it
// with the waits (CC-R2, and each acquired target) and the signals (`signal_value` on the timeline, and each
// acquired swapchain image's render-done semaphore). False when the recording or the submit failed.
[[nodiscard]] bool SubmitFrame(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value);

// Async compute: as SubmitFrame, for a plan that PlanQueues cut into segments. Records one command buffer per
// segment, and submits each lane's segments as the batches of one vkQueueSubmit2 per queue. A batch with no command
// buffer ends the graphics submit: it waits for the compute lane's last segment and signals `signal_value` on the
// graph's timeline.
[[nodiscard]] bool SubmitSegments(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value);

// After a submit that succeeded: each supplier wait that it had is done for its lane.
void DropSubmittedWaits(GraphImpl& graph);

// Collects the timer blocks of the frames before `completed` + 1. With async compute, also merges the scopes of
// the latest frame's segments (both lanes) into MergedTimings.
void CollectTimings(GraphImpl& graph, uint64_t completed);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_TICK_SUBMIT_HPP
