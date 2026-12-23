#include "ExecutorTypes.hpp"
#include "ArtifactTable.hpp"
#include "ContentDiagnostic.hpp"
#include <cassert>
#include <cstdint>
#include <span>
#include <utility>

namespace cc
{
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

    Context::Context(Quality level, int32_t output_count, RecipeId recipe, GpuBatch* gpu)
        : level{ level }, recipe{ recipe }, gpu{ gpu }, outputs(output_count)
    {
    }

    Quality Context::Level() const noexcept
    {
        return level;
    }

    RecipeId Context::Recipe() const noexcept
    {
        return recipe;
    }

    GpuBatch* Context::Gpu() const noexcept
    {
        return gpu;
    }

    void Context::SetOutput(int32_t output, Artifact artifact)
    {
        assert(output >= 0 && output < static_cast<int32_t>(outputs.size()) && "the output is not an output of this kind");
        assert(outputs[output].Kind == ArtifactKind::Invalid && "each output is set once");
        assert(artifact.Kind != ArtifactKind::Invalid && "an artifact needs a kind");

        outputs[output] = std::move(artifact);
    }

    void Context::Report(Diagnostic diagnostic)
    {
        diagnostics.push_back(std::move(diagnostic));
    }

    std::span<Artifact> Context::Outputs() noexcept
    {
        return outputs;
    }

    std::span<const Diagnostic> Context::Diagnostics() const noexcept
    {
        return diagnostics;
    }
}
