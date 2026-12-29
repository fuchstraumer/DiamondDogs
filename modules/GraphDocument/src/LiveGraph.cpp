#include "LiveGraph.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "RuntimePart.hpp"
#include <expected>
#include <utility>

namespace graphdoc
{

LiveGraph::LiveGraph(cc::Executor& executor, cc::RecipeTable& recipes, GraphBinder* binder) :
    executor{ &executor },
    recipes{ &recipes },
    binder{ binder }
{
}

std::vector<cc::Diagnostic> LiveGraph::Update(const GraphDocument& document, cc::Transience transience)
{
    const bool isCommit = transience == cc::Transience::Committed && lastTransience != transience;

    if (document.GraphRevision() == lastRevision && !isCommit)
    {
        return {};
    }

    // Also after a refusal: the same graph would be refused again in each frame.
    lastRevision = document.GraphRevision();
    lastTransience = transience;

    RuntimePart part = ExtractRuntimePart(document);
    std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
        cc::Ingest(part.Graph, document.Kinds(), *recipes);

    if (!ingest.has_value())
    {
        return std::move(ingest.error());
    }

    if (binder != nullptr && !part.Nodes.empty())
    {
        std::vector<cc::Diagnostic> refused = binder->Open(part.Graph, *ingest);

        if (!refused.empty())
        {
            return refused;
        }
    }

    problems = std::move(part.Problems);
    std::map<NodeId, std::unique_ptr<cc::Root>> nextRoots;

    for (size_t index = 0; index < part.Nodes.size(); ++index)
    {
        const NodeId node = part.Nodes[index];
        const auto existing = roots.find(node);
        std::unique_ptr<cc::Root> root = existing != roots.end() ? std::move(existing->second) :
                                                                   std::make_unique<cc::Root>(*executor);
        root->Retarget(ingest->NodeRecipes[index], transience);
        nextRoots.emplace(node, std::move(root));
    }

    // The old roots and recipes go last, so that work which both graphs need is not cancelled.
    roots = std::move(nextRoots);
    open = std::move(*ingest);

    return {};
}

std::span<const NodeProblem> LiveGraph::Problems() const noexcept
{
    return problems;
}

const cc::Root* LiveGraph::RootOf(NodeId node) const
{
    const auto found = roots.find(node);

    return found != roots.end() ? found->second.get() : nullptr;
}

}
