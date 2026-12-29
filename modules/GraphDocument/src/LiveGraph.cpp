#include "LiveGraph.hpp"
#include "ContentDiagnostic.hpp"
#include "Executor.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "RecipeTable.hpp"
#include "RuntimePart.hpp"
#include <cstddef>
#include <expected>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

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
    // Do not re-fire a refused revision when transitioning from Transient to Committed.
    const bool isCommit =
        transience == cc::Transience::Committed && lastTransience != transience && lastRefusal.empty();

    if (document.GraphRevision() == lastRevision && !isCommit)
    {
        return {};
    }

    // Record the revision even on refusal so subsequent frames do not repeatedly fail the same graph.
    lastRevision = document.GraphRevision();
    lastTransience = transience;
    const bool isNewContent = std::exchange(lastGeneration, document.Generation()) != document.Generation();

    RuntimePart part = ExtractRuntimePart(document);
    std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
        cc::Ingest(part.Graph, document.Kinds(), *recipes);

    if (!ingest.has_value())
    {
        return refuse(std::move(ingest.error()), isNewContent);
    }

    // Always notify the binder—even for an empty runtime part—so it releases any previously held GPU program.
    if (binder != nullptr)
    {
        std::vector<cc::Diagnostic> refused = binder->Open(part.Graph, *ingest);

        if (!refused.empty())
        {
            return refuse(std::move(refused), isNewContent);
        }
    }

    lastRefusal.clear();
    problems = std::move(part.Problems);
    std::map<NodeId, std::unique_ptr<cc::Root>> nextRoots;

    for (size_t index = 0; index < part.Nodes.size(); ++index)
    {
        const NodeId node = part.Nodes[index];
        const auto existing = isNewContent ? roots.end() : roots.find(node);
        std::unique_ptr<cc::Root> root = existing != roots.end() ? std::move(existing->second) :
                                                                   std::make_unique<cc::Root>(*executor);
        root->Retarget(ingest->NodeRecipes[index], transience);
        nextRoots.emplace(node, std::move(root));
    }

    // Replace old roots and recipe hold after retargeting so work shared with the next graph is not cancelled.
    roots = std::move(nextRoots);
    open = std::move(*ingest);

    return {};
}

std::vector<cc::Diagnostic> LiveGraph::refuse(std::vector<cc::Diagnostic> diagnostics, bool is_new_content)
{
    lastRefusal = std::move(diagnostics);

    if (is_new_content)
    {
        roots.clear();
        open = cc::IngestResult{};
        problems.clear();

        if (binder != nullptr)
        {
            // Release any GPU program held for the previous document generation.
            [[maybe_unused]] const std::vector<cc::Diagnostic> ignored =
                binder->Open(cc::AuthoredGraph{}, cc::IngestResult{});
        }
    }

    return lastRefusal;
}

std::span<const NodeProblem> LiveGraph::Problems() const noexcept
{
    return problems;
}

std::span<const cc::Diagnostic> LiveGraph::Refusal() const noexcept
{
    return lastRefusal;
}

const cc::Root* LiveGraph::RootOf(NodeId node) const
{
    const auto found = roots.find(node);

    return found != roots.end() ? found->second.get() : nullptr;
}

}
