#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_TICK_TARGETS_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_TICK_TARGETS_HPP
#include <cstdint>

// Frame targets: the settle rule, resize, swap, acquire, release and present. Also the end of retired objects.
namespace loom
{

struct GraphImpl;

// Step 7: issues the destroys of retired objects that exist, and drops the destroys that finished.
void RetireObjects(GraphImpl& graph);

// Step 7, before the decisions: feeds each frame target's extent to the settle rule (TargetExtents.hpp), makes
// the OfTarget images when an allocation changes, and swaps a target's new images in once all of them exist.
void UpdateTargets(GraphImpl& graph, double delta_seconds);

// Step 4: acquires each frame target that this Tick renders or clears, and starts its row's new epoch. False when
// one could not be acquired (TargetNotReady): the targets acquired so far are released where they can be, and the
// others stay acquired for the next Tick.
[[nodiscard]] bool AcquireTargets(GraphImpl& graph);

// Gives back every acquired target that can give its image back unused (FrameTarget::Release)
void ReleaseTargets(GraphImpl& graph);

// Step 8: hands each acquired target back
void PresentTargets(GraphImpl& graph);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_TICK_TARGETS_HPP
