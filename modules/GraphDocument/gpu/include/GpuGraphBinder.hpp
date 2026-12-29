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

/** Binds each ingested graph from a LiveGraph to a cc::GpuBatch program and retains the GpuProgramHold. */
class GpuGraphBinder final : public GraphBinder
{
public:
    // Both dependencies must outlive this binder.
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
