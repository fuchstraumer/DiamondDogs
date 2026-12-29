#pragma once
#ifndef DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
#define DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
#include "GraphDocumentTypes.hpp"
#include "ParamsBox.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace graphdoc
{

inline constexpr size_t k_MaxUndoSteps{ 1000 };

/** Editable authored node graph. Incomplete graphs (open required slots, NaN parameters) are allowed, but
 * wires are always valid and acyclic—invalid edits are rejected without mutating the document. Single-threaded;
 * knows nothing of execution or results (LiveGraph projects the complete subgraph into cc). */
class GraphDocument
{
public:
    // registry must be frozen and outlive this document.
    explicit GraphDocument(const cc::KindRegistry& registry);
    // settings.Value and settings.Apply must be set.
    GraphDocument(const cc::KindRegistry& registry, GraphSettings settings);

    /** Adds a node initialized with its kind's default parameters. */
    [[nodiscard]] std::expected<NodeId, EditResult> AddNode(std::string_view kind_name, CanvasPosition position);
    /** Adds a node that has an id already, for a file reader. Later nodes get larger ids. */
    [[nodiscard]] EditResult RestoreNode(NodeId node, std::string_view kind_name, cc::ParamsBox params,
                                         CanvasPosition position);
    /** Removes a node and all incident wires. */
    [[nodiscard]] EditResult RemoveNode(NodeId node);
    [[nodiscard]] EditResult MoveNode(NodeId node, CanvasPosition position);
    [[nodiscard]] EditResult SetParams(NodeId node, cc::ParamsBox params);

    /** Replaces the settings of the graph. This is an undo step like every other edit. */
    [[nodiscard]] EditResult SetSettings(cc::ParamsBox new_settings);
    // Empty for a document without settings.
    [[nodiscard]] const cc::ParamsBox& Settings() const noexcept;
    // GraphSettings::ReplacedField
    [[nodiscard]] std::string_view ReplacedField() const noexcept;
    /** Returns what the runtime gets for this node: its own parameters, with the settings applied. */
    [[nodiscard]] cc::ParamsBox RuntimeParamsOf(const DocumentNode& node) const;

    /** Validates a wire without mutating the document; intended for drag-hover feedback on a canvas. */
    [[nodiscard]] EditResult CheckWire(const Wire& wire) const;
    /** Connects an output to a slot, replacing any existing wire in that slot. */
    [[nodiscard]] EditResult Connect(const Wire& wire);
    [[nodiscard]] EditResult Disconnect(NodeId to, std::string_view slot);

    /** Replaces the whole content with the one of other, for example a loaded file. other must use the same registry.
     * This is not an edit: it clears undo and redo. The revisions continue, and Generation() increments. Do not call it
     * while a step is open. */
    void ReplaceWith(GraphDocument other);

    /** Groups subsequent edits into a single undo step until EndStep() (e.g., slider drag or multi-delete). */
    void BeginStep();
    void EndStep();
    /** Reverts all edits made since BeginStep() and closes the step without clearing the redo stack. */
    void CancelStep();
    [[nodiscard]] bool IsStepOpen() const noexcept;

    // Both return false while a step is open.
    [[nodiscard]] bool CanUndo() const noexcept;
    [[nodiscard]] bool CanRedo() const noexcept;
    // Returns false without mutating the document when no step is available or while a step is open.
    bool Undo();
    bool Redo();

    // Sorted by NodeId. The span is invalidated by the next mutating edit.
    [[nodiscard]] std::span<const DocumentNode> Nodes() const noexcept;
    [[nodiscard]] std::span<const Wire> Wires() const noexcept;
    // Returns null if node is absent. Pointer is invalidated by the next mutating edit.
    [[nodiscard]] const DocumentNode* Find(NodeId node) const noexcept;
    [[nodiscard]] const cc::KindRegistry& Kinds() const noexcept;

    /** Increments on every document change, including moves, undo, and redo. */
    [[nodiscard]] uint64_t Revision() const noexcept;
    /** Increments only on changes that affect evaluation (excludes pure canvas moves and their undo/redo). */
    [[nodiscard]] uint64_t GraphRevision() const noexcept;
    /** Increments when ReplaceWith() changed the whole content. A NodeId of an earlier generation is another node now. */
    [[nodiscard]] uint64_t Generation() const noexcept;

private:
    struct NodeAdded
    {
        NodeId Id;
    };

    struct NodeRemoved
    {
        DocumentNode Node;
        std::vector<Wire> Wires;
    };

    struct NodeMoved
    {
        NodeId Id;
        CanvasPosition Previous;
    };

    struct ParamsChanged
    {
        NodeId Id;
        cc::ParamsBox Previous;
    };

    struct WireChanged
    {
        std::optional<Wire> Previous;
        std::optional<Wire> Current;
    };

    struct SettingsChanged
    {
        cc::ParamsBox Previous;
    };

    using EditDelta = std::variant<NodeAdded, NodeRemoved, NodeMoved, ParamsChanged, WireChanged, SettingsChanged>;

    struct UndoStep
    {
        std::vector<EditDelta> Deltas;
        bool ChangesGraph{ false };
    };

    void recordDelta(EditDelta delta, bool changes_graph);
    void afterChange(bool changes_graph) noexcept;
    void pushUndo(UndoStep step);
    [[nodiscard]] UndoStep applyAndInvert(UndoStep step);
    [[nodiscard]] EditDelta applyAndInvertDelta(EditDelta delta);
    [[nodiscard]] std::optional<size_t> indexOf(NodeId node) const noexcept;
    // Validates the wire and normalizes Output/Slot views to point into the registry.
    [[nodiscard]] std::expected<Wire, EditResult> resolve(const Wire& wire) const;
    [[nodiscard]] bool reads(NodeId reader, NodeId source) const;

    const cc::KindRegistry* registry{ nullptr };
    GraphSettings settings;
    std::vector<DocumentNode> nodes;
    std::vector<Wire> wires;
    std::deque<UndoStep> undoSteps;
    std::deque<UndoStep> redoSteps;
    UndoStep openStep;
    bool isStepOpen{ false };
    uint32_t lastId{ 0 };
    uint64_t revision{ 0 };
    uint64_t graphRevision{ 0 };
    uint64_t generation{ 0 };
};

}

#endif // !DIAMOND_DOGS_GRAPH_DOCUMENT_HPP
