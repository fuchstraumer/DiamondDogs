#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_NODE_INSERT_HPP
#define DIAMOND_DOGS_NOISE_LAB_NODE_INSERT_HPP
#include "ContentTypes.hpp"
#include "GraphDocumentTypes.hpp"
#include <cstdint>
#include <optional>

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

/** The fixed end of a wire that has no other end yet. */
struct WireEnd
{
    graphdoc::NodeId Node;
    bool IsOutput{ false };
    // of the slots of the node's kind, or of its outputs
    int32_t Index{ 0 };
};

/** Returns the first pin of a kind that can take the loose end: the index of a slot for a wire from an output, and of an
 * output for a wire from a slot. Null when no pin fits, or when the node of the wire is gone. */
[[nodiscard]] std::optional<int32_t> FindFittingPin(const graphdoc::GraphDocument& document, const WireEnd& wire,
                                                    cc::KindId kind);

/** Adds a node, and connects it to the wire if there is one and a pin fits. This is one undo step. No step can be open. */
graphdoc::NodeId InsertNode(graphdoc::GraphDocument& document, cc::KindId kind, graphdoc::CanvasPosition position,
                            const std::optional<WireEnd>& wire);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_NODE_INSERT_HPP
