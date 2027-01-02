#include "verity/cook/FbxMeshExtractKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "ToolRun.hpp"
#include "async/Task.hpp"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::FbxMeshExtractKind>);

namespace
{
constexpr uint64_t k_BaseRamBytes = 192ull * 1024ull * 1024ull;
// binary FBX is zlib-compressed and expands roughly 10-12x across ufbx + welded DDMC + output buffer
constexpr uint64_t k_SourceRamMultiplier = 16ull;
constexpr uint64_t k_MaxRamEstimateBytes = 4096ull * 1024ull * 1024ull;

[[nodiscard]] std::string FormatFloatArg(float value);
} // namespace

namespace vy::cook
{
uint64_t FbxMeshExtractKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(1))
    {
        return k_BaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(1).ReadBytes().size());
    return std::min(k_BaseRamBytes + (sourceBytes * k_SourceRamMultiplier), k_MaxRamEstimateBytes);
}

foundation::Task<cc::KindResult> FbxMeshExtractKind::Run(const Params& params,
                                                         cc::Inputs inputs,
                                                         cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.UnitScaleMeters < 1.0e-4f ||
        params.UnitScaleMeters > 1.0e4f)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "UnitScaleMeters",
                           .Message = "FbxMeshExtractKind UnitScaleMeters must be finite and in [1e-4, 1e4]",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    const std::span<const std::byte> sourceBytes = inputs.Get(1).ReadBytes();

    if (sourceBytes.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "Source",
                           .Message = "FbxMeshExtractKind received empty source FBX bytes",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

#ifdef _WIN32
    cc::ToolRun run;
    run.Arguments = { "in.fbx", "out.ddmc", "--scale=" + FormatFloatArg(params.UnitScaleMeters) };

    if (!params.SourceNodeFilter.empty())
    {
        run.Arguments.push_back("--node-filter=" + params.SourceNodeFilter);
    }

    if (!params.KeepTangents)
    {
        run.Arguments.emplace_back("--no-tangents");
    }

    if (params.SimulateCrash)
    {
        run.Arguments.emplace_back("--crash");
    }

    run.InputFiles.push_back(cc::ToolInputFile
                             {
                                 .Name = "in.fbx",
                                 .Bytes = sourceBytes,
                             });
    run.OutputFiles.emplace_back("out.ddmc");

    cc::ToolResult result = co_await cc::RunTool(context, inputs.Get(0), std::move(run));

    if (result.Status != cc::KindStatus::Succeeded)
    {
        co_return cc::KindResult{ .Status = result.Status };
    }

    if (result.Outputs.size() != 1u)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::ToolFailed,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "VerityMeshImporter did not return the expected DDMC output file",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    const std::expected<CanonicalMesh, CanonicalMeshError> parsed =
        ReadCanonicalMesh(result.Outputs[0].ReadBytes());

    if (!parsed.has_value())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::ToolFailed,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "VerityMeshImporter output failed DDMC validation: " +
                                      std::string{ ToString(parsed.error()) },
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (!result.Stdout.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Note,
                           .Code = cc::DiagnosticCode::Invalid,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = result.Stdout,
                       });
    }

    context.SetOutput(0, std::move(result.Outputs[0]));
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
#else
    (void)context;
    co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
#endif
}
} // namespace vy::cook

namespace
{
std::string FormatFloatArg(float value)
{
    char buffer[32]{};
    const std::to_chars_result res =
        std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 9);

    if (res.ec != std::errc{})
    {
        return "1";
    }

    return std::string{ buffer, res.ptr };
}
} // namespace
