#pragma once
#ifndef DIAMOND_DOGS_CC_INGEST_HPP
#define DIAMOND_DOGS_CC_INGEST_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ParamsBox.hpp"
#include "RecipeHold.hpp"
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace cc
{
    struct AuthoredGraph;
    class KindRegistry;
    class RecipeTable;

    struct AuthoredNode
    {
        std::string KindName;
        ParamsBox Params;
    };

    struct AuthoredEdge
    {
        uint32_t FromNode{ 0 };
        // Explicit producer output name; required even for single-output kinds.
        std::string FromOutput;
        uint32_t ToNode{ 0 };
        std::string ToSlot;
    };

    struct AuthoredGraph
    {
        std::vector<AuthoredNode> Nodes;
        std::vector<AuthoredEdge> Edges;
    };

    // Keep it while the graph is open, and replace it after each edit. The recipes of a graph that is not open are freed
    // when nothing uses them (Executor::FreeUnusedRecipes), and their ids are invalid then.
    struct IngestResult
    {
        // Parallel to AuthoredGraph::Nodes.
        std::vector<RecipeId> NodeRecipes;
        RecipeHold Hold;
    };

    // Validates the entire graph before interning; rejected graphs never mutate recipes. Requires a frozen registry.
    [[nodiscard]] std::expected<IngestResult, std::vector<Diagnostic>> Ingest(const AuthoredGraph& graph,
                                                                              const KindRegistry& registry,
                                                                              RecipeTable& recipes);
}

#endif // !DIAMOND_DOGS_CC_INGEST_HPP
