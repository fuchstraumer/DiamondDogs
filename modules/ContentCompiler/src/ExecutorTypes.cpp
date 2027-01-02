#include "ExecutorTypes.hpp"
#include "ArtifactTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace cc
{
    std::span<const std::byte> Artifact::ReadBytes() const noexcept
    {
        return MappedOwner != nullptr ? Mapped : std::span<const std::byte>{ Bytes };
    }

    Inputs::Inputs(const ArtifactTable& table, std::span<const ArtifactRef> refs) noexcept
        : table{ &table }, refs{ refs }
    {
    }

    int32_t Inputs::Count() const noexcept
    {
        return static_cast<int32_t>(refs.size());
    }

    bool Inputs::Has(int32_t slot) const noexcept
    {
        assert(slot >= 0 && slot < Count() && "the slot is not a slot of this kind");

        return refs[slot].IsValid();
    }

    const Artifact& Inputs::Get(int32_t slot) const
    {
        assert(Has(slot) && "Get needs a slot with an artifact; check Has for an optional slot");

        return table->Get(refs[slot]);
    }

    Context::Context(int32_t output_count, RecipeId recipe, const RunServices& services)
        : recipe{ recipe }, services{ services }, outputs(output_count)
    {
    }

    RecipeId Context::Recipe() const noexcept
    {
        return recipe;
    }

    GpuBatch* Context::Gpu() const noexcept
    {
        return services.Gpu;
    }

    const SourceTable* Context::Sources() const noexcept
    {
        return services.Sources;
    }

    foundation::WorkerThreads* Context::Workers() const noexcept
    {
        return services.Workers;
    }

    const ToolTable* Context::Tools() const noexcept
    {
        return services.Tools;
    }

    const RunServices& Context::Services() const noexcept
    {
        return services;
    }

    void Context::SetOutput(int32_t output, Artifact artifact)
    {
        assert(output >= 0 && std::cmp_less(output, outputs.size()) && "the output is not an output of this kind");
        assert(outputs[output].Kind == ArtifactKind::Invalid && "each output is set once");
        assert(artifact.Kind != ArtifactKind::Invalid && "an artifact needs a kind");

        outputs[output] = std::move(artifact);
    }

    void Context::Report(Diagnostic diagnostic)
    {
        diagnostics.push_back(std::move(diagnostic));
    }

    // relaxed in all of these: neither value publishes other memory
    bool Context::StopRequested() noexcept
    {
        StopState expected = StopState::Requested;
        const bool sawNow = stop.compare_exchange_strong(expected, StopState::Seen, std::memory_order_relaxed);

        // a failed exchange loads the current state into expected
        return sawNow || expected == StopState::Seen;
    }

    void Context::SetProgress(float value) noexcept
    {
        // NaN fails the comparison
        const float clamped = value > 0.0f ? std::min(value, 1.0f) : 0.0f;
        progress.store(clamped, std::memory_order_relaxed);
    }

    void Context::NoteChildCrash() noexcept
    {
        sawChildCrash = true;
    }

    void Context::NoteRefusal() noexcept
    {
        wasRefused = true;
    }

    bool Context::SawChildCrash() const noexcept
    {
        return sawChildCrash;
    }

    bool Context::WasRefused() const noexcept
    {
        return wasRefused;
    }

    void Context::RequestStop() noexcept
    {
        StopState expected = StopState::NotRequested;
        stop.compare_exchange_strong(expected, StopState::Requested, std::memory_order_relaxed);
    }

    void Context::WithdrawStop() noexcept
    {
        StopState expected = StopState::Requested;
        stop.compare_exchange_strong(expected, StopState::NotRequested, std::memory_order_relaxed);
    }

    float Context::Progress() const noexcept
    {
        return progress.load(std::memory_order_relaxed);
    }

    bool Context::SawStopRequest() const noexcept
    {
        return stop.load(std::memory_order_relaxed) == StopState::Seen;
    }

    std::span<Artifact> Context::Outputs() noexcept
    {
        return outputs;
    }

    std::span<const Diagnostic> Context::Diagnostics() const noexcept
    {
        return diagnostics;
    }

    KindResult FailRun(Context& context, std::string message)
    {
        context.Report(Diagnostic
        {
            .Level = Severity::Error,
            .Message = std::move(message),
        });

        return KindResult{ .Status = KindStatus::Failed };
    }

    KindResult FailRun(Context& context,
                       DiagnosticCode code,
                       std::string field_path,
                       std::string message)
    {
        context.Report(Diagnostic
        {
            .Level = Severity::Error,
            .Code = code,
            .Nodes = {},
            .FieldPath = std::move(field_path),
            .Message = std::move(message),
        });

        return KindResult{ .Status = KindStatus::Failed };
    }
}
