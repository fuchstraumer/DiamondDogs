#pragma once
#ifndef DIAMOND_DOGS_WEBGPU_LOOM_TIMER_SCENE_HPP
#define DIAMOND_DOGS_WEBGPU_LOOM_TIMER_SCENE_HPP
#include "GpuTiming.hpp"
#include "LoomKeys.hpp"
#include <webgpu/webgpu_cpp.h>
#include <string>

namespace loom
{
    class GraphBuilder;
    class RecordContext;
}

// Five passes in one sequence, for PassTimestamps::On: a heavy dispatch, a light one with an eighth of its work, a Record
// pass that only copies, a draw, and a Record pass with a target that reads what the draw wrote. Each takes longer than
// the browser's rounding, so a time that lands on the wrong pass shows. The read matters: with no barrier
// between them, the GPU runs both draws at once, and the second one has about 0 time.
namespace loom_timer
{
    inline constexpr loom::FrameTargetKey k_TimerScreen{ "LoomTimer.Screen" };

    struct TimerScene
    {
        wgpu::Device Device;
        wgpu::RenderPipeline PaintPipeline;

        void Copy(loom::RecordContext& context);
        void Paint(loom::RecordContext& context);
    };

    void CreatePipeline(TimerScene& scene, const wgpu::Device& device);
    // `scene` must outlive the compiled graph
    void BuildTimerGraph(loom::GraphBuilder& graph, TimerScene& scene);
    // What is wrong with a frame's times, or empty. Prints them. A PowerVR GPU must have one time, for the whole frame.
    [[nodiscard]] std::string CheckTimings(const rhi::GpuTimingBlock& block, const wgpu::Device& device);
}

#endif // !DIAMOND_DOGS_WEBGPU_LOOM_TIMER_SCENE_HPP
