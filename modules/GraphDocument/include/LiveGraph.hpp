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

/** Prepares an ingested graph for GPU execution before cc evaluates it (implemented by GpuGraphBinder). */
class GraphBinder
{
public:
    virtual ~GraphBinder() = default;
    /** Called after each ingestion, before roots retarget to its recipes. An empty return indicates success. */
    [[nodiscard]] virtual std::vector<cc::Diagnostic> Open(const cc::AuthoredGraph& graph,
                                                           const cc::IngestResult& ingest) = 0;
};

/** Synchronizes a GraphDocument one-way into cc, maintaining a cc::Root for every complete node. */
class LiveGraph
{
public:
    // All dependencies must outlive this LiveGraph. Pass null for binder when no GPU kinds are used.
    LiveGraph(cc::Executor& executor, cc::RecipeTable& recipes, GraphBinder* binder);

    /** Projects and submits the document to cc if GraphRevision changed or a drag was committed. Call once per
     * frame before ticking the scheduler. Use Transient while dragging and Committed on release.
     * Returned diagnostics indicate an ingestion or GPU-backend refusal (not authoring problems, which live in
     * Problems()); on refusal, existing roots keep showing their previous outputs and Refusal() retains the error.
     * After GraphDocument::ReplaceWith() no root is reused, so a node never shows a result of the old content. */
    [[nodiscard]] std::vector<cc::Diagnostic> Update(const GraphDocument& document, cc::Transience transience);

    [[nodiscard]] std::span<const NodeProblem> Problems() const noexcept;
    /** Returns the active refusal diagnostics from the most recent failed Update(), or empty if the current graph is active. */
    [[nodiscard]] std::span<const cc::Diagnostic> Refusal() const noexcept;
    /** Returns null for incomplete nodes. Pointer is invalidated by the next Update(). */
    [[nodiscard]] const cc::Root* RootOf(NodeId node) const;

private:
    // Returns and stores the refusal. The roots of an earlier generation go, because their ids are other nodes now.
    [[nodiscard]] std::vector<cc::Diagnostic> refuse(std::vector<cc::Diagnostic> diagnostics, bool is_new_content);

    cc::Executor* executor{ nullptr };
    cc::RecipeTable* recipes{ nullptr };
    GraphBinder* binder{ nullptr };
    std::vector<NodeProblem> problems;
    std::vector<cc::Diagnostic> lastRefusal;
    // Keeps ingested recipes alive while the active graph runs; must be declared before roots so roots destroy first.
    cc::IngestResult open;
    std::map<NodeId, std::unique_ptr<cc::Root>> roots;
    uint64_t lastRevision{ 0 };
    uint64_t lastGeneration{ 0 };
    cc::Transience lastTransience{ cc::Transience::Invalid };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_LIVE_GRAPH_HPP
