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

// What a GPU kind adds to a cc::Kind, and the run that every GPU kind shares. The module README, section "GPU kinds",
// explains the record path.
namespace cc
{
    // The ShaderParams of a kind whose entry point has no uniform params.
    struct NoShaderParams
    {
    };

    // A Kind whose Run records a dispatch into a GpuBatch. Every slot and output is a GpuImage, and Run is
    // `return GpuRun<K>(params, inputs, context);`.
    template<typename K>
    concept GpuKind = Kind<K> && requires(const typename K::Params& params, std::span<const GpuImageShape> inputs)
    {
        { K::ShaderModule } -> std::convertible_to<std::string_view>;
        { K::EntryPoint } -> std::convertible_to<std::string_view>;
        requires K::SlotBindings.size() == K::Slots.size();
        requires K::OutputBindings.size() == K::Outputs.size();
        typename K::ShaderParams;
        { K::ToShaderParams(params) } -> std::same_as<typename K::ShaderParams>;
        // a message when the params or the inputs give no valid output
        { K::OutputShapes(params, inputs) }
            -> std::same_as<std::expected<std::array<GpuImageShape, K::Outputs.size()>, std::string>>;
    };

    namespace detail
    {
        // Reports one error to the run, with the kind's name first, and returns the result that fails it.
        [[nodiscard]] KindResult FailGpuRun(Context& _context, std::string_view kind_name, std::string_view _message);

        template<typename K>
        bool DeclareKindParams(loom::DispatchBuilder& pass, loom::GraphBuilder& graph, std::string_view key_name)
        {
            using ShaderParams = typename K::ShaderParams;
            const std::optional<loom::ParamsKey<ShaderParams>> key = loom::ParamsKey<ShaderParams>::FromName(graph,
                                                                                                           key_name);

            if (!key.has_value())
            {
                return false;
            }

            pass.Params(*key);

            return true;
        }

        template<typename K>
        void SetKindParams(loom::Graph& graph, loom::GraphBuilder& builder, std::string_view key_name,
                           const void* shader_params)
        {
            using ShaderParams = typename K::ShaderParams;
            // the program declared this name, so the builder finds it again
            const std::optional<loom::ParamsKey<ShaderParams>> key = loom::ParamsKey<ShaderParams>::FromName(builder,
                                                                                                           key_name);
            assert(key.has_value() && "the program declared the params key of each node");

            graph.Set(*key, *static_cast<const ShaderParams*>(shader_params));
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

    // Registers the kind with the registry, and its GPU ops with the batch. Call it before the registry freezes.
    template<GpuKind K>
    [[nodiscard]] std::expected<KindId, Diagnostic> RegisterGpuKind(GpuBatch& _batch, KindRegistry& _registry)
    {
        std::expected<KindId, Diagnostic> registered = _registry.Register<K>();

        if (registered.has_value())
        {
            _batch.AddKindOps(*registered, MakeGpuKindOps<K>());
        }

        return registered;
    }

    // The Run of every GPU kind. It computes the output shapes, then asks the batch to record; while a row it needs
    // is claimed, it yields one Tick and asks again. It never waits for the GPU.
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
                    context.SetOutput(static_cast<int32_t>(output), std::move(artifact));
                }

                co_return KindResult{ .Status = KindStatus::Succeeded };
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
