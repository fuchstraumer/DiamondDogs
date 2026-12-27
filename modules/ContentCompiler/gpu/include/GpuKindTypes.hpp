#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_KIND_TYPES_HPP
#define DIAMOND_DOGS_CC_GPU_KIND_TYPES_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loom
{
    class DispatchBuilder;
    class Graph;
    class GraphBuilder;
}

namespace cc
{
    // v0 field images are always 2D R32Float.
    struct GpuImageShape
    {
        uint32_t Width{ 0 };
        uint32_t Height{ 0 };

        friend constexpr bool operator==(const GpuImageShape&, const GpuImageShape&) noexcept = default;
    };

    [[nodiscard]] uint64_t ByteSizeOf(GpuImageShape shape) noexcept;

    using GpuDeclareParamsFunction = bool (*)(loom::DispatchBuilder& pass, loom::GraphBuilder& graph,
                                              std::string_view key_name);
    using GpuSetParamsFunction = void (*)(loom::Graph& graph, loom::GraphBuilder& builder, std::string_view key_name,
                                          const void* shader_params);

    struct GpuKindOps
    {
        std::string_view ShaderModule;
        std::string_view EntryPoint;
        std::span<const std::string_view> SlotBindings;
        std::span<const std::string_view> OutputBindings;
        GpuDeclareParamsFunction DeclareParams{ nullptr };
    };

    struct GpuProgramId
    {
        uint32_t Value{ 0 };

        friend constexpr bool operator==(const GpuProgramId&, const GpuProgramId&) noexcept = default;
    };

    enum class GpuArtifactState : uint8_t
    {
        Invalid = 0,
        Recorded,
        Ready,
        Failed,
    };

    struct GpuArtifactFacts
    {
        GpuArtifactState State{ GpuArtifactState::Invalid };
        GpuImageShape Shape;
        // Populated once Ready (or Failed after creation); null while Recorded.
        GraphicsResource Image;
        // Populated when Ready; downstream submits wait on this semaphore value.
        rhi::GpuWait Ready;
    };

    struct GpuRecordRequest
    {
        RecipeId Recipe;
        // Indexed by slot; invalid ID for disconnected optional slots.
        std::span<const GpuArtifactId> Inputs;
        std::span<const GpuImageShape> Outputs;
        GpuSetParamsFunction SetParams{ nullptr };
        const void* ShaderParams{ nullptr };
    };

    enum class GpuRecordStatus : uint8_t
    {
        Invalid = 0,
        Recorded,
        // Required import row is claimed by an unsubmitted pass; caller yields and retries next Tick.
        Blocked,
        Failed,
    };

    struct GpuRecordResult
    {
        GpuRecordStatus Status{ GpuRecordStatus::Invalid };
        std::vector<GpuArtifactId> Outputs;
        std::string Message;
    };
}

#endif // !DIAMOND_DOGS_CC_GPU_KIND_TYPES_HPP
