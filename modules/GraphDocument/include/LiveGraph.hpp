#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_LIVE_GRAPH_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_LIVE_GRAPH_HPP
#include "ContentDiagnostic.hpp"
#include "Executor.hpp"
#include "GraphDocumentTypes.hpp"
#include "Ingest.hpp"
#include "RuntimePart.hpp"
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace cc
{
    class KindRegistry;
    class RecipeTable;
}

namespace graphdoc
{

class GraphDocument;

/** Prepares a graph for the GPU side before cc runs it. GpuGraphBinder is the one for cc::GpuBatch. */
class GraphBinder
{
public:
    virtual ~GraphBinder() = default;
    /** Called after each ingestion, before a root wants a recipe of it. An empty return means success. */
    [[nodiscard]] virtual std::vector<cc::Diagnostic> Open(const cc::AuthoredGraph& graph,
                                                           const cc::IngestResult& ingest) = 0;
};

/** Runs one document in cc, with a root on every node that is complete. Data goes one way, from the document to cc. */
class LiveGraph
{
public:
    // All must outlive the live graph. binder is null when no kind uses the GPU.
    LiveGraph(cc::Executor& executor, cc::RecipeTable& recipes, GraphBinder* binder);

    /** Gives the document to cc if it changed since the last call. Call it once per frame, before the scheduler
     * ticks. Use Transient while a value is dragged, and Committed when the edit is done.
     * A returned diagnostic is a defect or a limit of the GPU side, not a mistake of the author: Problems() has those.
     * The nodes then keep what they showed. */
    [[nodiscard]] std::vector<cc::Diagnostic> Update(const GraphDocument& document, cc::Transience transience);

    [[nodiscard]] std::span<const NodeProblem> Problems() const noexcept;
    /** Returns null for a node that is not complete. Valid until the next Update(). */
    [[nodiscard]] const cc::Root* RootOf(NodeId node) const;

private:
    cc::Executor* executor{ nullptr };
    cc::RecipeTable* recipes{ nullptr };
    GraphBinder* binder{ nullptr };
    std::vector<NodeProblem> problems;
    // Keeps the recipes of the graph that runs now, so it goes after the roots.
    cc::IngestResult open;
    std::map<NodeId, std::unique_ptr<cc::Root>> roots;
    uint64_t lastRevision{ 0 };
    cc::Transience lastTransience{ cc::Transience::Invalid };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_LIVE_GRAPH_HPP
