#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_GPU_GRAPH_BINDER_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_GPU_GRAPH_BINDER_HPP
#include "ContentDiagnostic.hpp"
#include "GpuKindTypes.hpp"
#include "LiveGraph.hpp"
#include <vector>

namespace cc
{
    class GpuBatch;
    class KindRegistry;
}

namespace graphdoc
{

/** Gives each graph of one LiveGraph its program in a cc::GpuBatch, and keeps the program while the graph is open. */
class GpuGraphBinder final : public GraphBinder
{
public:
    // Both must outlive the binder.
    GpuGraphBinder(cc::GpuBatch& batch, const cc::KindRegistry& registry);

    [[nodiscard]] std::vector<cc::Diagnostic> Open(const cc::AuthoredGraph& graph,
                                                   const cc::IngestResult& ingest) override;

private:
    cc::GpuBatch* batch{ nullptr };
    const cc::KindRegistry* registry{ nullptr };
    cc::GpuProgramHold program;
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_GPU_GRAPH_BINDER_HPP
