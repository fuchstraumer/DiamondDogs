#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_RUNTIME_PART_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_RUNTIME_PART_HPP
#include "GraphDocumentTypes.hpp"
#include "Ingest.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace graphdoc
{

class GraphDocument;

enum class NodeProblemKind : uint8_t
{
    Invalid = 0,
    // A required input slot has no wire.
    OpenSlot,
    // A float parameter is NaN.
    NaNParameter,
    // The node itself is valid, but an upstream input is incomplete.
    InputNotComplete,
};

struct NodeProblem
{
    NodeId Node;
    NodeProblemKind Kind{ NodeProblemKind::Invalid };
    // Slot name for OpenSlot/InputNotComplete, or field path for NaNParameter.
    std::string Where;
    // Root upstream node to fix for InputNotComplete; otherwise the node itself.
    NodeId Cause;
};

/** Complete, executable subset of a GraphDocument projected into cc's AuthoredGraph form. */
struct RuntimePart
{
    cc::AuthoredGraph Graph;
    // Parallel to Graph.Nodes, sorted by NodeId.
    std::vector<NodeId> Nodes;
    // One entry per problem; any node with a problem is excluded from Graph.
    std::vector<NodeProblem> Problems;
};

/** Projects a GraphDocument into its executable RuntimePart. Pure function of the document. */
[[nodiscard]] RuntimePart ExtractRuntimePart(const GraphDocument& document);

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_RUNTIME_PART_HPP
