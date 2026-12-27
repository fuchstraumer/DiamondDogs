#pragma once
#ifndef DIAMOND_DOGS_CC_INGEST_VALIDATION_HPP
#define DIAMOND_DOGS_CC_INGEST_VALIDATION_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cc
{
    struct AuthoredGraph;
    class KindRegistry;
    struct PreparedRecipe;
}

namespace cc::detail
{
    inline constexpr int32_t k_NoNode = -1;
    inline constexpr int32_t k_NoOutput = -1;

    // Phase-1 output consumed by Phase-2 Ingest; complete only when ValidateGraph returns empty.
    struct ValidatedGraph
    {
        std::vector<KindId> NodeKinds;
        // [node][slot] -> producer node index, or k_NoNode if unconnected.
        std::vector<std::vector<int32_t>> SlotProducers;
        // [node][slot] -> producer output index, or k_NoOutput if unconnected.
        std::vector<std::vector<int32_t>> SlotOutputs;
        // Kahn topological order with lowest authored index first.
        std::vector<int32_t> TopologicalOrder;
    };

    struct BatchCollision
    {
        size_t Node{ 0 };
        size_t Earlier{ 0 };
    };

    // Detects intra-graph hash collisions where keys match but canonical bytes differ.
    std::vector<BatchCollision> FindBatchCollisions(std::span<const PreparedRecipe> prepared);

    std::vector<Diagnostic> ValidateGraph(const AuthoredGraph& graph,
                                          const KindRegistry& registry,
                                          ValidatedGraph& validated);
}

#endif // !DIAMOND_DOGS_CC_INGEST_VALIDATION_HPP
