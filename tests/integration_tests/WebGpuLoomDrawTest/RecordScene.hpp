#pragma once
#ifndef DIAMOND_DOGS_WEBGPU_LOOM_RECORD_SCENE_HPP
#define DIAMOND_DOGS_WEBGPU_LOOM_RECORD_SCENE_HPP
#include "LoomKeys.hpp"
#include <webgpu/webgpu_cpp.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace loom
{
    class GraphBuilder;
    class RecordContext;
}

// Record passes on WebGPU. CullCS writes indirect arguments, a transfer pass copies them, and CullCS writes a second set.
// Paint draws green and a depth of 0.5 from the copied arguments. Overpaint keeps both: it tests against that depth, reads it
// in the shader, and adds it as red. Show copies the image into the frame target. The graph runs at half render scale, so
// the two draws cover a quarter of the images at most.
namespace loom_record
{
    inline constexpr loom::FrameTargetKey k_RecordScreen{ "LoomRecord.Screen" };

    struct RecordScene
    {
        wgpu::Device Device;
        wgpu::RenderPipeline PaintPipeline;
        wgpu::RenderPipeline OverpaintPipeline;
        // The first RecordContext call that returned the wrong thing; empty when each one was right
        std::string Failure;

        void CopyArguments(loom::RecordContext& context);
        void Paint(loom::RecordContext& context);
        void Overpaint(loom::RecordContext& context);
        void Show(loom::RecordContext& context);
        void Expect(bool condition, const char* what);
    };

    // Copies a frame target into Destination, when there is one. A row of it has RowBytes bytes.
    struct TargetCapture
    {
        loom::FrameTargetKey Target;
        wgpu::Buffer Destination;
        uint32_t RowBytes{ 0u };

        void Record(loom::RecordContext& context);
    };

    // The callbacks' own pipelines
    void CreatePipelines(RecordScene& scene, const wgpu::Device& device);
    // `scene` must outlive the compiled graph
    void BuildRecordGraph(loom::GraphBuilder& graph, RecordScene& scene);
    // Adds a pass that reads the target after its writers. `capture` must outlive the compiled graph
    void AddCapture(loom::GraphBuilder& graph, TargetCapture& capture);
    // One Record pass with color targets of two sizes, which WebGPU does not have
    void BuildMixedSizes(loom::GraphBuilder& graph);
    // One Record pass with two imported color targets of unknown extent, whose sizes can differ
    void BuildUnknownSizes(loom::GraphBuilder& graph);
    // One Record pass that reads a predicate, which WebGPU does not have
    void BuildPredicateUse(loom::GraphBuilder& graph);

    [[nodiscard]] std::optional<std::array<int32_t, 4u>> ExpectedRecord(int32_t x, int32_t y, int32_t size) noexcept;
}

#endif // !DIAMOND_DOGS_WEBGPU_LOOM_RECORD_SCENE_HPP
