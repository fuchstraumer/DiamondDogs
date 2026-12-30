#include "GpuFieldKinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "GpuKind.hpp"
#include "GpuKindTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

static_assert(cc::GpuKind<cc::gpufield::ConstKind>);
static_assert(cc::GpuKind<cc::gpufield::ScaleBiasKind>);
static_assert(cc::GpuKind<cc::gpufield::AddKind>);

// the layout of the uniforms in ContentFields.slang; Loom checks the size and alignment again at Set (LM704)
static_assert(sizeof(cc::gpufield::ConstShaderParams) == 4 && alignof(cc::gpufield::ConstShaderParams) == 4);
static_assert(sizeof(cc::gpufield::ScaleBiasShaderParams) == 8 && alignof(cc::gpufield::ScaleBiasShaderParams) == 4);

namespace cc::gpufield
{
    ConstKind::ShaderParams ConstKind::ToShaderParams(const Params& params) noexcept
    {
        return ShaderParams{ .Value = params.Value };
    }

    std::expected<std::array<GpuImageShape, 1>, std::string> ConstKind::OutputShapes(const Params& params,
                                                                                     std::span<const GpuImageShape>)
    {
        const uint64_t sampleCount = static_cast<uint64_t>(params.Width) * params.Height;

        if (sampleCount == 0 || sampleCount > field::k_MaxSampleCount)
        {
            return std::unexpected(std::format("{} x {} is not a size; each side must be at least 1, and the field at "
                                               "most {} samples", params.Width, params.Height,
                                               field::k_MaxSampleCount));
        }

        return std::array{ GpuImageShape{ .Width = params.Width, .Height = params.Height } };
    }

    uint64_t ConstKind::GpuMemoryBytes(const Params& params, const Inputs&)
    {
        const uint64_t sampleCount = static_cast<uint64_t>(params.Width) * params.Height;

        // OutputShapes() refuses a larger field, and the byte size of one could wrap
        return sampleCount > field::k_MaxSampleCount ? 0 : sampleCount * sizeof(float);
    }

    foundation::Task<KindResult> ConstKind::Run(const Params& params, Inputs inputs, Context& context)
    {
        return GpuRun<ConstKind>(params, inputs, context);
    }

    ScaleBiasKind::ShaderParams ScaleBiasKind::ToShaderParams(const Params& params) noexcept
    {
        return ShaderParams{ .Scale = params.Scale, .Bias = params.Bias };
    }

    std::expected<std::array<GpuImageShape, 1>, std::string> ScaleBiasKind::OutputShapes(
        const Params&, std::span<const GpuImageShape> inputs)
    {
        return std::array{ inputs[0] };
    }

    uint64_t ScaleBiasKind::GpuMemoryBytes(const Params&, const Inputs& inputs)
    {
        return inputs.Get(0).GpuByteSize;
    }

    foundation::Task<KindResult> ScaleBiasKind::Run(const Params& params, Inputs inputs, Context& context)
    {
        return GpuRun<ScaleBiasKind>(params, inputs, context);
    }

    AddKind::ShaderParams AddKind::ToShaderParams(const Params&) noexcept
    {
        return ShaderParams{};
    }

    std::expected<std::array<GpuImageShape, 1>, std::string> AddKind::OutputShapes(
        const Params&, std::span<const GpuImageShape> inputs)
    {
        const GpuImageShape left = inputs[0];
        const GpuImageShape right = inputs[1];

        if (left != right)
        {
            return std::unexpected(std::format("Left is {} x {} and Right is {} x {}; the sizes must be equal",
                                               left.Width, left.Height, right.Width, right.Height));
        }

        return std::array{ left };
    }

    uint64_t AddKind::GpuMemoryBytes(const Params&, const Inputs& inputs)
    {
        return inputs.Get(0).GpuByteSize;
    }

    foundation::Task<KindResult> AddKind::Run(const Params& params, Inputs inputs, Context& context)
    {
        return GpuRun<AddKind>(params, inputs, context);
    }

    std::vector<Diagnostic> RegisterGpuFieldKinds(GpuBatch& batch, KindRegistry& registry)
    {
        std::vector<Diagnostic> diagnostics;

        std::expected<KindId, Diagnostic> results[]
        {
            RegisterGpuKind<ConstKind>(batch, registry),
            RegisterGpuKind<ScaleBiasKind>(batch, registry),
            RegisterGpuKind<AddKind>(batch, registry),
        };

        for (std::expected<KindId, Diagnostic>& result : results)
        {
            if (!result.has_value())
            {
                diagnostics.push_back(std::move(result.error()));
            }
        }

        return diagnostics;
    }
}
