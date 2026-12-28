#pragma once
#ifndef DIAMOND_DOGS_LOOM_WEBGPU_DRAW_RECORDING_HPP
#define DIAMOND_DOGS_LOOM_WEBGPU_DRAW_RECORDING_HPP
#include <webgpu/webgpu_cpp.h>
#include <cstdint>

// DrawRecording.cpp: one render pass for each Draw pass, for each Record pass that declared targets, and for each frame
// target that clears to its fallback.
namespace loom
{
    struct GraphImpl;

    // Clears each frame target in plan.Clears to its Output's fallback color
    void RecordTargetClears(const GraphImpl& graph, const wgpu::CommandEncoder& encoder);

    void RecordDraw(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index);

    // Runs a Record pass's callback, inside a render pass when it declared targets. No compute pass may be open.
    void RecordCallback(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index);

}

#endif // !DIAMOND_DOGS_LOOM_WEBGPU_DRAW_RECORDING_HPP
