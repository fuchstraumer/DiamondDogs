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
    // A required slot has no wire.
    OpenSlot,
    // A parameter is not a number.
    NaNParameter,
    // The node is complete, but it reads from one that is not.
    InputNotComplete,
};

struct NodeProblem
{
    NodeId Node;
    NodeProblemKind Kind{ NodeProblemKind::Invalid };
    // The slot, or the path of the parameter.
    std::string Where;
    // InputNotComplete: the first node upstream that the author must fix. For the others, the node itself.
    NodeId Cause;
};

/** The part of a document that can run, in the form that cc takes. */
struct RuntimePart
{
    cc::AuthoredGraph Graph;
    // Parallel to Graph.Nodes, in the order of the ids.
    std::vector<NodeId> Nodes;
    // One for each reason. A node with a problem is not in Graph.
    std::vector<NodeProblem> Problems;
};

/** The only transform from the editing domain to the runtime. A pure function of the document. */
[[nodiscard]] RuntimePart ExtractRuntimePart(const GraphDocument& document);

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_RUNTIME_PART_HPP
