#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
#include "GraphDocumentTypes.hpp"
#include "ParamsBox.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace graphdoc
{

inline constexpr size_t k_MaxUndoSteps{ 1000 };

/** The graph as its author edits it. It can be unfinished: slots can be open. Its wires are always valid, because an
 * edit that would break one is refused and changes nothing. Single-threaded. It knows nothing of runs and results:
 * LiveGraph gives its complete part to cc. */
class GraphDocument
{
public:
    // The registry must be frozen, and must outlive the document.
    explicit GraphDocument(const cc::KindRegistry& registry);

    /** Adds a node with the default parameters of its kind. */
    [[nodiscard]] std::expected<NodeId, EditResult> AddNode(std::string_view kind_name, CanvasPosition position);
    /** Removes a node and its wires. */
    [[nodiscard]] EditResult RemoveNode(NodeId node);
    [[nodiscard]] EditResult MoveNode(NodeId node, CanvasPosition position);
    [[nodiscard]] EditResult SetParams(NodeId node, cc::ParamsBox params);

    /** Returns what Connect() would return, and changes nothing. A canvas calls this while a wire is dragged. */
    [[nodiscard]] EditResult CheckWire(const Wire& wire) const;
    /** Connects an output to a slot. It replaces the wire that the slot has. */
    [[nodiscard]] EditResult Connect(const Wire& wire);
    [[nodiscard]] EditResult Disconnect(NodeId to, std::string_view slot);

    /** Makes one undo step of all edits until EndStep(): the drag of a slider, or the removal of a selection. */
    void BeginStep();
    void EndStep();
    /** Takes back every edit since BeginStep(), and ends the step. */
    void CancelStep();
    [[nodiscard]] bool IsStepOpen() const noexcept;

    // Both are false while a step is open.
    [[nodiscard]] bool CanUndo() const noexcept;
    [[nodiscard]] bool CanRedo() const noexcept;
    // Return false, and change nothing, if there is no such step or while a step is open.
    bool Undo();
    bool Redo();

    // In the order of their ids. The span is valid until the next edit.
    [[nodiscard]] std::span<const std::shared_ptr<const DocumentNode>> Nodes() const noexcept;
    [[nodiscard]] std::span<const Wire> Wires() const noexcept;
    // Null for a node that is not in the document now. Valid until the next edit.
    [[nodiscard]] const DocumentNode* Find(NodeId node) const noexcept;
    [[nodiscard]] const cc::KindRegistry& Kinds() const noexcept;

    /** Grows with every change, also an undo. An autosave compares it. */
    [[nodiscard]] uint64_t Revision() const noexcept;
    /** Grows with every change that cc must hear of. The move of a node does not count. */
    [[nodiscard]] uint64_t GraphRevision() const noexcept;

private:
    // A copy shares the nodes, so an undo step of a large graph is small.
    struct State
    {
        std::vector<std::shared_ptr<const DocumentNode>> Nodes;
        std::vector<Wire> Wires;
    };

    void beforeChange();
    void afterChange(bool changes_graph) noexcept;
    void pushUndo(State before);
    [[nodiscard]] std::optional<size_t> indexOf(NodeId node) const noexcept;
    // Returns the wire with the names of the registry.
    [[nodiscard]] std::expected<Wire, EditResult> resolve(const Wire& wire) const;
    [[nodiscard]] bool reads(NodeId reader, NodeId source) const;

    const cc::KindRegistry* registry{ nullptr };
    State state;
    std::vector<State> undoSteps;
    std::vector<State> redoSteps;
    // The state before the first change of the open step.
    std::optional<State> stepStart;
    bool isStepOpen{ false };
    uint32_t lastId{ 0 };
    uint64_t revision{ 0 };
    uint64_t graphRevision{ 0 };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
