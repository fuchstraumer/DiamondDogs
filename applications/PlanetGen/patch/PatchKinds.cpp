#include "PatchKinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "KindRegistry.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include "async/Task.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace
{
    [[nodiscard]] cc::KindResult FailRun(cc::Context& context, std::string message);
    [[nodiscard]] cc::KindResult SucceedRun() noexcept;
    [[nodiscard]] cc::Artifact PackField2D(int32_t width, int32_t height, const std::vector<float>& values);
}

static_assert(cc::Kind<planet::patch::ConnectedOceanPatchKind>);
static_assert(cc::Kind<planet::patch::ExtractContinuumPatchKind>);

namespace planet::patch
{
    foundation::Task<cc::KindResult> ConnectedOceanPatchKind::Run(const Params& params,
                                                                  cc::Inputs inputs,
                                                                  cc::Context& context)
    {
        std::expected<cc::field::FieldSamples, std::string> heightRes = cc::field::ReadFieldArtifact(inputs.Get(0));

        if (!heightRes.has_value())
        {
            co_return FailRun(context, std::format("planet.ConnectedOceanPatch: Height: {}", heightRes.error()));
        }

        const int32_t width = static_cast<int32_t>(heightRes->Width);
        const int32_t height = static_cast<int32_t>(heightRes->Height);
        const size_t count = heightRes->Samples.size();

        std::vector<float> rawOcean(count, 0.0f);

        const math::DoubleVector seaLevel = math::DoubleVector::Replicate(params.SeaLevelM);
        const math::DoubleVector dry = math::DoubleVector::Zero();
        const math::DoubleVector wet = math::DoubleVector::Replicate(1.0);
        size_t sample = 0u;

        for (; sample + 4u <= count; sample += 4u)
        {
            const math::DoubleVector heights = math::DoubleVector::LoadFloat(&heightRes->Samples[sample]);
            math::Select(heights.CompareLessOrEqual(seaLevel), dry, wet).StoreFloat(&rawOcean[sample]);
        }

        for (; sample < count; ++sample)
        {
            rawOcean[sample] = (heightRes->Samples[sample] <= params.SeaLevelM) ? 1.0f : 0.0f;
        }

        std::vector<float> connected;

        if (params.KeepEnclosed)
        {
            connected = rawOcean;
        }
        else
        {
            (void)FloodConnectedOceanPatch(width, height, rawOcean, connected);
        }

        std::vector<float> enclosed(count, 0.0f);

        const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 no = math::FloatVector8::Zero();
        const math::FloatVector8 yes = math::FloatVector8::Replicate(1.0f);
        size_t cell = 0u;

        for (; cell + 8u <= count; cell += 8u)
        {
            const math::VectorMask8 isEnclosed = math::FloatVector8::Load(&rawOcean[cell]).CompareGreater(half) &
                                                 math::FloatVector8::Load(&connected[cell]).CompareLessOrEqual(half);
            math::Select(isEnclosed, no, yes).Store(&enclosed[cell]);
        }

        for (; cell < count; ++cell)
        {
            enclosed[cell] = (rawOcean[cell] > 0.5f && connected[cell] <= 0.5f) ? 1.0f : 0.0f;
        }

        context.SetOutput(0, PackField2D(width, height, connected));
        context.SetOutput(1, PackField2D(width, height, enclosed));
        co_return SucceedRun();
    }

    foundation::Task<cc::KindResult> ExtractContinuumPatchKind::Run(const Params& params,
                                                                    cc::Inputs,
                                                                    cc::Context& context)
    {
        if (params.RunDir.empty())
        {
            co_return FailRun(context, "planet.ExtractContinuumPatch: RunDir is empty");
        }

        PatchGridSpec spec{};
        spec.CenterLatDeg = params.CenterLatDeg;
        spec.CenterLonDeg = params.CenterLonDeg;
        spec.SizeKm = params.SizeKm;
        spec.InnerPx = static_cast<int32_t>(params.InnerPx);
        spec.MarginPx = static_cast<int32_t>(params.MarginPx);
        spec.InflowContext = params.InflowContext;
        spec.UseL0ConnectedOcean = params.UseL0ConnectedOcean;
        spec.KeepEnclosedOcean = params.KeepEnclosedOcean;
        spec.EmitStrata = false;

        PatchResult<PatchGrid2D> patchRes = ExtractPatchPipeline(std::filesystem::path{ params.RunDir },
                                                                 params.FrameIndex,
                                                                 params.TargetTimeMy,
                                                                 spec);

        if (!patchRes.has_value())
        {
            co_return FailRun(context, std::format("planet.ExtractContinuumPatch: failed ({})", ToString(patchRes.error())));
        }

        const PatchGrid2D& patch = *patchRes;
        const size_t count = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
        const std::vector<float> emptyFill(count, 0.0f);

        context.SetOutput(0, PackField2D(patch.Width, patch.Height, patch.StartM));
        context.SetOutput(1, PackField2D(patch.Width, patch.Height, patch.UMPerYr));
        context.SetOutput(2, PackField2D(patch.Width, patch.Height, patch.KMult));
        context.SetOutput(3, PackField2D(patch.Width, patch.Height, patch.Ocean));
        context.SetOutput(4, PackField2D(patch.Width, patch.Height, patch.EdgeInflowM2));
        context.SetOutput(5, PackField2D(patch.Width, patch.Height, patch.BasinFillKm.empty() ? emptyFill : patch.BasinFillKm));
        co_return SucceedRun();
    }

    std::vector<cc::Diagnostic> RegisterPatchKinds(cc::KindRegistry& registry)
    {
        std::vector<cc::Diagnostic> diagnostics;
        std::expected<cc::KindId, cc::Diagnostic> results[]
        {
            registry.Register<ConnectedOceanPatchKind>(),
            registry.Register<ExtractContinuumPatchKind>(),
        };

        for (std::expected<cc::KindId, cc::Diagnostic>& result : results)
        {
            if (!result.has_value())
            {
                diagnostics.push_back(std::move(result.error()));
            }
        }

        return diagnostics;
    }
}

namespace
{
    cc::KindResult FailRun(cc::Context& context, std::string message)
    {
        context.Report(cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Message = std::move(message),
        });
        return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    cc::KindResult SucceedRun() noexcept
    {
        return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    cc::Artifact PackField2D(int32_t width, int32_t height, const std::vector<float>& values)
    {
        cc::field::FieldSamples samples{};
        samples.Width = static_cast<uint32_t>(width);
        samples.Height = static_cast<uint32_t>(height);
        samples.Samples = values;
        return cc::field::MakeFieldArtifact(samples);
    }
}
