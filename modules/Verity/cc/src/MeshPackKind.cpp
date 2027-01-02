#include "verity/cook/MeshPackKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "meshoptimizer.h"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::MeshPackKind>);
static_assert(vy::cook::k_MeshoptimizerVersionPin == MESHOPTIMIZER_VERSION,
              "Update k_MeshoptimizerVersionPin in MeshCookKinds.hpp when upgrading meshoptimizer");

namespace
{
constexpr uint64_t k_MeshPackBaseRamBytes = 64ull * 1024ull * 1024ull;
constexpr uint64_t k_MeshPackMaxRamBytes = 2048ull * 1024ull * 1024ull;

struct PackWorkerOutcome
{
    std::vector<std::byte> Bytes;
    std::vector<std::string> Warnings;
    cc::DiagnosticCode ErrorCode{ cc::DiagnosticCode::Invalid };
    std::string FieldPath;
    std::string ErrorMessage;
};

[[nodiscard]] cc::KindResult FinishPackOutcome(PackWorkerOutcome&& outcome, cc::Context& context);
} // namespace

namespace vy::cook
{
uint64_t MeshPackKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_MeshPackBaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
    return std::min(k_MeshPackBaseRamBytes + (sourceBytes * 4ull), k_MeshPackMaxRamBytes);
}

foundation::Task<cc::KindResult> MeshPackKind::Run(const Params& params,
                                                   cc::Inputs inputs,
                                                   cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.DrawPath == MeshDrawPath::Invalid ||
        params.MaxPositionStep < 1.0e-6f ||
        params.MaxPositionStep > 1.0f ||
        params.StepOverride < 0.0f ||
        params.StepOverride > 1.0f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              {},
                              "MeshPackKind parameters are out of valid range");
    }

    if (params.StepOverride > 0.0f && !IsPowerOfTwoPositive(params.StepOverride))
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              "StepOverride",
                              "MeshPackKind StepOverride must be 0 or a positive power of two");
    }

    const std::span<const std::byte> inputBytes = inputs.Get(0).ReadBytes();
    const auto work = [params, inputBytes]() -> PackWorkerOutcome
    {
        const std::expected<CookedMesh, CookedMeshError> parsed = ReadCookedMesh(inputBytes);

        if (!parsed.has_value())
        {
            return PackWorkerOutcome
            {
                .Bytes = {},
                .Warnings = {},
                .ErrorCode = cc::DiagnosticCode::InvalidParams,
                .FieldPath = "Cooked",
                .ErrorMessage = "MeshPackKind input is not a valid DDMK mesh: " +
                                std::string{ ToString(parsed.error()) },
            };
        }

        const RuntimeMeshPackOptions options
        {
            .DrawPath = params.DrawPath,
            .MaxPositionStep = params.MaxPositionStep,
            .StepOverride = params.StepOverride,
        };
        std::expected<RuntimeMeshPackResult, RuntimeMeshError> packed =
            PackRuntimeMesh(*parsed, options);

        if (!packed.has_value())
        {
            return PackWorkerOutcome
            {
                .Bytes = {},
                .Warnings = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = {},
                .ErrorMessage = "MeshPackKind failed to pack DDMR v1 mesh: " +
                                std::string{ ToString(packed.error()) },
            };
        }

        return PackWorkerOutcome
        {
            .Bytes = std::move(packed->Bytes),
            .Warnings = std::move(packed->Warnings),
        };
    };

    PackWorkerOutcome outcome =
        (context.Workers() != nullptr) ? (co_await context.Workers()->Run(work)) : work();
    co_return FinishPackOutcome(std::move(outcome), context);
}
} // namespace vy::cook

namespace
{
cc::KindResult FinishPackOutcome(PackWorkerOutcome&& outcome, cc::Context& context)
{
    if (!outcome.ErrorMessage.empty())
    {
        return cc::FailRun(context,
                           outcome.ErrorCode,
                           std::move(outcome.FieldPath),
                           std::move(outcome.ErrorMessage));
    }

    for (std::string& warning : outcome.Warnings)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Warning,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "Indices",
                           .Message = std::move(warning),
                       });
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    return cc::SucceedRun();
}
} // namespace
