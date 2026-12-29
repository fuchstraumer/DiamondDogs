#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_KIND_HPP
#define DIAMOND_DOGS_CC_GPU_KIND_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "GpuBatch.hpp"
#include "GpuKindTypes.hpp"
#include "KindRegistry.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "async/Task.hpp"
#include "async/Yield.hpp"
#include <array>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace cc
{
    struct NoShaderParams
    {
    };

    template<typename K>
    concept GpuKind = Kind<K> && detail::StatesGpuMemory<K> && detail::GpuInputUseOf<K>() == GpuInputUse::Recorded &&
                      requires(const typename K::Params& params, std::span<const GpuImageShape> inputs)
    {
        { K::ShaderModule } -> std::convertible_to<std::string_view>;
        { K::EntryPoint } -> std::convertible_to<std::string_view>;
        requires K::SlotBindings.size() == K::Slots.size();
        requires K::OutputBindings.size() == K::Outputs.size();
        typename K::ShaderParams;
        { K::ToShaderParams(params) } -> std::same_as<typename K::ShaderParams>;
        { K::OutputShapes(params, inputs) }
            -> std::same_as<std::expected<std::array<GpuImageShape, K::Outputs.size()>, std::string>>;
    };

    namespace detail
    {
        [[nodiscard]] KindResult FailGpuRun(Context& context, std::string_view kind_name, std::string_view message);

        template<typename K>
        bool DeclareKindParams(loom::DispatchBuilder& pass, loom::GraphBuilder& graph, std::string_view key_name)
        {
            using ShaderParams = typename K::ShaderParams;
            pass.Params(loom::ParamsKey<ShaderParams>::FromName(graph, key_name));
            return true;
        }

        template<typename K>
        void SetKindParams(loom::Graph& graph, loom::GraphBuilder& builder, std::string_view key_name,
                           const void* shader_params)
        {
            using ShaderParams = typename K::ShaderParams;
            const loom::ParamsKey<ShaderParams> key = loom::ParamsKey<ShaderParams>::FromName(builder, key_name);
            graph.Set(key, *static_cast<const ShaderParams*>(shader_params));
        }

        template<typename K>
        constexpr bool HasShaderParams() noexcept
        {
            return !std::is_same_v<typename K::ShaderParams, NoShaderParams>;
        }
    }

    template<GpuKind K>
    [[nodiscard]] GpuKindOps MakeGpuKindOps()
    {
        GpuKindOps ops;
        ops.KindName = K::Name;
        ops.ShaderModule = K::ShaderModule;
        ops.EntryPoint = K::EntryPoint;
        ops.SlotBindings = K::SlotBindings;
        ops.OutputBindings = K::OutputBindings;

        if constexpr (detail::HasShaderParams<K>())
        {
            ops.DeclareParams = &detail::DeclareKindParams<K>;
        }

        return ops;
    }

    // Registers K in both registry and batch; call before registry.Freeze().
    template<GpuKind K>
    [[nodiscard]] std::expected<KindId, Diagnostic> RegisterGpuKind(GpuBatch& batch, KindRegistry& registry)
    {
        std::expected<KindId, Diagnostic> registered = registry.Register<K>();

        if (registered.has_value())
        {
            batch.AddKindOps(*registered, MakeGpuKindOps<K>());
            registry.SetGpuIdentity(batch.Identity());
        }

        return registered;
    }

    // Shared Run() body for GPU kinds: records into GpuBatch (yielding on import-row claims) without waiting for GPU.
    template<GpuKind K>
    foundation::Task<KindResult> GpuRun(const typename K::Params& params, Inputs inputs, Context& context)
    {
        GpuBatch* batch = context.Gpu();

        if (batch == nullptr)
        {
            co_return detail::FailGpuRun(context, K::Name, "the executor has no GPU seam");
        }

        std::array<GpuArtifactId, K::Slots.size()> inputIds{};
        std::array<GpuImageShape, K::Slots.size()> inputShapes{};

        for (size_t slot = 0; slot < K::Slots.size(); ++slot)
        {
            const int32_t index = static_cast<int32_t>(slot);
            if (inputs.Has(index))
            {
                inputIds[slot] = inputs.Get(index).Gpu;
                inputShapes[slot] = batch->FactsOf(inputIds[slot]).Shape;
            }
        }

        const std::expected<std::array<GpuImageShape, K::Outputs.size()>, std::string> outputShapes =
            K::OutputShapes(params, inputShapes);

        if (!outputShapes.has_value())
        {
            co_return detail::FailGpuRun(context, K::Name, outputShapes.error());
        }

        const typename K::ShaderParams shaderParams = K::ToShaderParams(params);

        GpuRecordRequest request;
        request.Recipe = context.Recipe();
        request.Inputs = inputIds;
        request.Outputs = *outputShapes;

        if constexpr (detail::HasShaderParams<K>())
        {
            request.SetParams = &detail::SetKindParams<K>;
            request.ShaderParams = &shaderParams;
        }

        while (true)
        {
            const GpuRecordResult result = batch->Record(request);

            if (result.Status == GpuRecordStatus::Recorded)
            {
                for (size_t output = 0; output < result.Outputs.size(); ++output)
                {
                    Artifact artifact;
                    artifact.Kind = ArtifactKind::GpuImage;
                    artifact.Gpu = result.Outputs[output];
                    artifact.GpuByteSize = ByteSizeOf((*outputShapes)[output]);
                    context.SetOutput(static_cast<int32_t>(output), std::move(artifact));
                }

                co_return KindResult{ .Status = KindStatus::Recorded };
            }

            if (result.Status != GpuRecordStatus::Blocked)
            {
                co_return detail::FailGpuRun(context, K::Name, result.Message);
            }

            co_await foundation::Yield();
        }
    }
}

#endif // !DIAMOND_DOGS_CC_GPU_KIND_HPP
