#include "GpuGraphBinder.hpp"
#include "GpuBatch.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include <expected>
#include <utility>

namespace graphdoc
{

GpuGraphBinder::GpuGraphBinder(cc::GpuBatch& batch, const cc::KindRegistry& registry) :
    batch{ &batch },
    registry{ &registry }
{
}

std::vector<cc::Diagnostic> GpuGraphBinder::Open(const cc::AuthoredGraph& graph, const cc::IngestResult& ingest)
{
    std::expected<cc::GpuProgramHold, std::vector<cc::Diagnostic>> opened = batch->OpenGraph(graph, *registry, ingest);

    if (!opened.has_value())
    {
        return std::move(opened.error());
    }

    // Only GpuBatch::Tick() removes programs, so the old one stays until the roots have the new recipes.
    program = std::move(*opened);

    return {};
}

}
