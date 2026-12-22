#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_TICK_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_TICK_HPP
#include <cstdint>

// Tick.cpp: the backend's steps of one Tick (spec 5.1). Graph::Tick (LoomGraph.cpp) runs them in this order, around
// the core's DecideRuns and PlanBarriers.
namespace loom
{
    struct GraphImpl;

    // Realize: fills graph.CopyAspects, the aspects each copy's image barriers name, so that RecordBatch does not look
    // up the format again
    void PrepareBarrierAspects(GraphImpl& graph);

    // Step 7: issues the destroys of retired objects that exist, and drops the destroys that finished.
    void RetireObjects(GraphImpl& graph);

    // Step 7, before the decisions: feeds each frame target's extent to the settle rule (TargetExtents.hpp), makes
    // the OfTarget images when an allocation changes, and swaps a target's new images in once all of them exist.
    void UpdateTargets(GraphImpl& graph, double delta_seconds);

    // Step 2: polls each row's future into graph.States. Reports LM701 and LM702 once per epoch.
    void PollRows(GraphImpl& graph);

    // Step 2: copies the compile thread's pipeline states into graph.PipelineStates. Reports LM705 once per pipeline.
    void PollPipelines(GraphImpl& graph);

    // Step 4: acquires each frame target that this Tick renders or clears, and starts its row's new epoch. False when
    // one could not be acquired (TargetNotReady): the targets acquired so far are released where they can be, and the
    // others stay acquired for the next Tick.
    [[nodiscard]] bool AcquireTargets(GraphImpl& graph);

    // Gives back every acquired target that can give its image back unused (FrameTarget::Release)
    void ReleaseTargets(GraphImpl& graph);

    // Step 8: hands each acquired target back
    void PresentTargets(GraphImpl& graph);

    // The LoomFrame values of this Tick
    void UpdateFrameConstants(GraphImpl& graph);
    // Copies what the frame slot's objects of the host-written rows have not seen yet. The GPU is done with the slot,
    // and the submit makes the writes visible to it.
    void FlushHostRows(GraphImpl& graph, int32_t frame_slot);

    // Rewrites the frame slot's descriptor sets where a row changed epoch since the last write. The GPU must be done
    // with the slot.
    void WriteDescriptors(GraphImpl& graph, int32_t frame_slot);

    // LoomDebugModes::Poison: picks the copies that this frame fills with the poison word, into PoisonCopies and
    // PoisonImages. A color image that starts its epoch here moves to General in the fill, so its sync entry starts in
    // General. Call it before PlanBarriers.
    void PlanPoison(GraphImpl& graph);

    // Steps 6 and 7: records the plan's barrier batches and passes into the slot's command buffer, and submits it
    // with the waits (CC-R2, and each acquired target) and the signals (`signal_value` on the timeline, and each
    // acquired swapchain image's render-done semaphore). False when the recording or the submit failed.
    [[nodiscard]] bool SubmitFrame(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value);

    // Async compute: as SubmitFrame, for a plan that PlanQueues cut into segments. Records one command buffer per
    // segment, and submits each lane's segments as the batches of one vkQueueSubmit2 per queue. A batch with no command
    // buffer ends the graphics submit: it waits for the compute lane's last segment and signals `signal_value` on the
    // graph's timeline.
    [[nodiscard]] bool SubmitSegments(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value);

    // Collects the timer blocks of the frames before `completed` + 1. With async compute, also merges the scopes of
    // the latest frame's segments (both lanes) into MergedTimings.
    void CollectTimings(GraphImpl& graph, uint64_t completed);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_TICK_HPP
