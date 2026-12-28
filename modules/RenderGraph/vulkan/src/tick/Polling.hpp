#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_TICK_POLLING_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_TICK_POLLING_HPP
#include <cstdint>

// Readiness: polls each row and each pipeline, makes the image views, and checks what the app supplied.
namespace loom
{

struct GraphImpl;

// Step 2: polls each row's future into graph.States. Reports LM701 and LM702 once per epoch.
void PollRows(GraphImpl& graph);

// Step 2: copies the compile thread's pipeline states into graph.PipelineStates. Reports LM705 once per pipeline.
void PollPipelines(GraphImpl& graph);

// Reports LM709 once if the context refused the graph's timeline (every k_MaxConsumerTimelines slot is in use).
void PollTimelineRegistration(GraphImpl& graph);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_TICK_POLLING_HPP
