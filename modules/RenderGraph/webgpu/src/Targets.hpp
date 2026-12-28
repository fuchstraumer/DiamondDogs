#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_TARGETS_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_TARGETS_HPP
#include "FrameTarget.hpp"
#include <span>

// Targets.cpp: the frame targets, and the OfTarget images that follow their extents. Graph::Tick (LoomGraph.cpp) calls
// Update before it polls the rows, Acquire after the core decided, and Present after the submit.
namespace loom
{
    struct GraphImpl;

    // Connects each imported frame target to its object. CheckSupported found every binding.
    void BindTargets(GraphImpl& graph, std::span<const FrameTargetBinding> bindings);

    // Reads each target's extent, and makes its OfTarget images again when the settle rule says so
    void UpdateTargets(GraphImpl& graph, double delta_seconds);

    // Acquires each target that this Tick renders to or clears. False when one gave nothing: all are given back.
    [[nodiscard]] bool AcquireTargets(GraphImpl& graph);
    void ReleaseTargets(GraphImpl& graph);
    void PresentTargets(GraphImpl& graph);

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_TARGETS_HPP
