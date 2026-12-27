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

// The plain types between a GPU kind and its GpuBatch. The module README, section "GPU kinds", explains them.
namespace cc
{
    // The extent of one field image. Every field image is R32Float in v0.
    struct GpuImageShape
    {
        uint32_t Width{ 0 };
        uint32_t Height{ 0 };

        friend constexpr bool operator==(const GpuImageShape&, const GpuImageShape&) noexcept = default;
    };

    // The memory of one field image.
    [[nodiscard]] uint64_t ByteSizeOf(GpuImageShape shape) noexcept;

    // Declares the node's ParamsKey on its pass. False when key_name is not a Loom key name.
    using GpuDeclareParamsFunction = bool (*)(loom::DispatchBuilder& pass, loom::GraphBuilder& graph,
                                              std::string_view key_name);
    // Sets the node's ParamsKey on the graph; shader_params points to the kind's ShaderParams.
    using GpuSetParamsFunction = void (*)(loom::Graph& graph, loom::GraphBuilder& builder, std::string_view key_name,
                                          const void* shader_params);

    // What a program needs of a GPU kind to declare its pass.
    struct GpuKindOps
    {
        std::string_view ShaderModule;
        std::string_view EntryPoint;
        // the binding name of each slot, then of each output, in declaration order
        std::span<const std::string_view> SlotBindings;
        std::span<const std::string_view> OutputBindings;
        // null when the kind has no shader params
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
        // the run recorded it; its pass has not run yet
        Recorded,
        // its pass ran in a submit: Image and Ready are set
        Ready,
        // its pass skipped for good (a failed create or pipeline); the batch's diagnostics say why
        Failed,
    };

    struct GpuArtifactFacts
    {
        GpuArtifactState State{ GpuArtifactState::Invalid };
        GpuImageShape Shape;
        // Ready; Failed when the create got that far; null while Recorded
        GraphicsResource Image;
        // Ready only: a submit that reads the image waits on it
        rhi::GpuWait Ready;
    };

    // What GpuRun asks of the batch. The spans and the pointer must stay valid for the call only.
    struct GpuRecordRequest
    {
        RecipeId Recipe;
        // one per slot; an invalid id for a slot with no artifact
        std::span<const GpuArtifactId> Inputs;
        // one per output
        std::span<const GpuImageShape> Outputs;
        // both null when the kind has no shader params
        GpuSetParamsFunction SetParams{ nullptr };
        const void* ShaderParams{ nullptr };
    };

    enum class GpuRecordStatus : uint8_t
    {
        Invalid = 0,
        // the pass is triggered, and Outputs holds one artifact per output
        Recorded,
        // a row it needs is claimed by work that has not run yet: try again next Tick
        Blocked,
        // Message says why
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
