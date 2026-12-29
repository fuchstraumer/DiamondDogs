#include "GraphDocument.hpp"
#include "ContentTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/BytesSink.hpp"
#include "content/JsonDecode.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <utility>

namespace graphdoc
{

namespace
{
    [[nodiscard]] bool HaveEqualBytes(const cc::ParamsBox& left, const cc::ParamsBox& right);
}

std::string_view ToString(EditResult result) noexcept
{
    switch (result)
    {
    case EditResult::Invalid:
        return "Invalid";
    case EditResult::Success:
        return "Success";
    case EditResult::UnknownKind:
        return "UnknownKind";
    case EditResult::UnknownNode:
        return "UnknownNode";
    case EditResult::UnknownOutput:
        return "UnknownOutput";
    case EditResult::UnknownSlot:
        return "UnknownSlot";
    case EditResult::ArtifactsDiffer:
        return "ArtifactsDiffer";
    case EditResult::PayloadsDiffer:
        return "PayloadsDiffer";
    case EditResult::WouldMakeCycle:
        return "WouldMakeCycle";
    case EditResult::NoSuchWire:
        return "NoSuchWire";
    case EditResult::WrongParamsType:
        return "WrongParamsType";
    case EditResult::IdNotFree:
        return "IdNotFree";
    }

    return "Invalid";
}

EditResult CheckFit(const cc::Output& output, const cc::Slot& slot) noexcept
{
    if (output.Produces != slot.Accepts)
    {
        return EditResult::ArtifactsDiffer;
    }

    return cc::PayloadsFit(output.Payload, slot.Payload) ? EditResult::Success : EditResult::PayloadsDiffer;
}

GraphDocument::GraphDocument(const cc::KindRegistry& registry) :
    registry{ &registry }
{
    assert(registry.IsFrozen() && "freeze the registry before creating a GraphDocument");
}

GraphDocument::GraphDocument(const cc::KindRegistry& registry, GraphSettings settings) :
    registry{ &registry },
    settings{ std::move(settings) }
{
    assert(registry.IsFrozen() && "freeze the registry before creating a GraphDocument");
    assert(!this->settings.Value.IsEmpty() && this->settings.Apply != nullptr && "settings need a value and Apply()");
}

std::expected<NodeId, EditResult> GraphDocument::AddNode(std::string_view kind_name, CanvasPosition position)
{
    const std::optional<cc::KindId> kind = registry->Find(kind_name);

    if (!kind.has_value())
    {
        return std::unexpected(EditResult::UnknownKind);
    }

    // Empty JSON object populates each kind's default parameter values.
    cc::ParamsDecode defaults = registry->Ops(*kind).DecodeParams("{}", foundation::content::DecodeOptions{});

    const NodeId id{ ++lastId };
    nodes.push_back(DocumentNode
    {
        .Id = id,
        .Kind = *kind,
        .Params = std::move(defaults.Params),
        .Position = position,
    });
    recordDelta(NodeAdded{ .Id = id }, true);

    return id;
}

EditResult GraphDocument::RestoreNode(NodeId node, std::string_view kind_name, cc::ParamsBox params,
                                      CanvasPosition position)
{
    const std::optional<cc::KindId> kind = registry->Find(kind_name);

    if (!kind.has_value())
    {
        return EditResult::UnknownKind;
    }

    if (params.TypeIdentity() != registry->Ops(*kind).ParamsType)
    {
        return EditResult::WrongParamsType;
    }

    if (!node.IsValid() || node.Value > k_MaxRestoredId || indexOf(node).has_value())
    {
        return EditResult::IdNotFree;
    }

    const auto insertAt = std::ranges::lower_bound(nodes, node, {}, &DocumentNode::Id);
    nodes.insert(insertAt, DocumentNode{ .Id = node, .Kind = *kind, .Params = std::move(params), .Position = position });
    lastId = std::max(lastId, node.Value);
    recordDelta(NodeAdded{ .Id = node }, true);

    return EditResult::Success;
}

EditResult GraphDocument::RemoveNode(NodeId node)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    DocumentNode removed = std::move(nodes[*index]);
    nodes.erase(nodes.begin() + static_cast<std::ptrdiff_t>(*index));

    std::vector<Wire> removedWires;
    const auto touchesNode = [node, &removedWires](const Wire& wire)
    {
        const bool touches = wire.From == node || wire.To == node;

        if (touches)
        {
            removedWires.push_back(wire);
        }

        return touches;
    };
    std::erase_if(wires, touchesNode);

    recordDelta(NodeRemoved{ .Node = std::move(removed), .Wires = std::move(removedWires) }, true);

    return EditResult::Success;
}

EditResult GraphDocument::MoveNode(NodeId node, CanvasPosition position)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    DocumentNode& current = nodes[*index];

    if (current.Position == position)
    {
        return EditResult::Success;
    }

    const CanvasPosition previous = std::exchange(current.Position, position);
    recordDelta(NodeMoved{ .Id = node, .Previous = previous }, false);

    return EditResult::Success;
}

EditResult GraphDocument::SetParams(NodeId node, cc::ParamsBox params)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    DocumentNode& current = nodes[*index];

    if (params.TypeIdentity() != current.Params.TypeIdentity())
    {
        return EditResult::WrongParamsType;
    }

    if (HaveEqualBytes(params, current.Params))
    {
        return EditResult::Success;
    }

    cc::ParamsBox previous = std::exchange(current.Params, std::move(params));
    recordDelta(ParamsChanged{ .Id = node, .Previous = std::move(previous) }, true);

    return EditResult::Success;
}

EditResult GraphDocument::SetSettings(cc::ParamsBox new_settings)
{
    if (settings.Value.IsEmpty() || new_settings.TypeIdentity() != settings.Value.TypeIdentity())
    {
        return EditResult::WrongParamsType;
    }

    if (HaveEqualBytes(new_settings, settings.Value))
    {
        return EditResult::Success;
    }

    cc::ParamsBox previous = std::exchange(settings.Value, std::move(new_settings));
    recordDelta(SettingsChanged{ .Previous = std::move(previous) }, true);

    return EditResult::Success;
}

const cc::ParamsBox& GraphDocument::Settings() const noexcept
{
    return settings.Value;
}

std::string_view GraphDocument::ReplacedField() const noexcept
{
    return settings.ReplacedField;
}

cc::ParamsBox GraphDocument::RuntimeParamsOf(const DocumentNode& node) const
{
    return settings.Apply != nullptr ? settings.Apply(node.Params, settings.Value) : node.Params;
}

EditResult GraphDocument::CheckWire(const Wire& wire) const
{
    const std::expected<Wire, EditResult> resolved = resolve(wire);

    return resolved.has_value() ? EditResult::Success : resolved.error();
}

EditResult GraphDocument::Connect(const Wire& wire)
{
    const std::expected<Wire, EditResult> resolved = resolve(wire);

    if (!resolved.has_value())
    {
        return resolved.error();
    }

    if (std::ranges::contains(wires, *resolved))
    {
        return EditResult::Success;
    }

    const auto isInSlot = [&resolved](const Wire& other)
    {
        return other.To == resolved->To && other.Slot == resolved->Slot;
    };
    const auto existing = std::ranges::find_if(wires, isInSlot);

    std::optional<Wire> previous;

    if (existing != wires.end())
    {
        previous = *existing;
        *existing = *resolved;
    }
    else
    {
        wires.push_back(*resolved);
    }

    recordDelta(WireChanged{ .Previous = previous, .Current = *resolved }, true);

    return EditResult::Success;
}

EditResult GraphDocument::Disconnect(NodeId to, std::string_view slot)
{
    const auto isInSlot = [to, slot](const Wire& wire)
    {
        return wire.To == to && wire.Slot == slot;
    };
    const auto existing = std::ranges::find_if(wires, isInSlot);

    if (existing == wires.end())
    {
        return EditResult::NoSuchWire;
    }

    const Wire removed = *existing;
    wires.erase(existing);
    recordDelta(WireChanged{ .Previous = removed, .Current = std::nullopt }, true);

    return EditResult::Success;
}

void GraphDocument::ReplaceWith(GraphDocument other)
{
    assert(!isStepOpen && "close the current step before calling ReplaceWith()");
    assert(other.registry == registry && "both documents must use the same registry");
    assert(other.settings.Value.TypeIdentity() == settings.Value.TypeIdentity() && "both documents need the same settings type");

    nodes = std::move(other.nodes);
    wires = std::move(other.wires);
    settings.Value = std::move(other.settings.Value);
    lastId = other.lastId;
    undoSteps.clear();
    redoSteps.clear();
    ++generation;
    afterChange(true);
}

void GraphDocument::BeginStep()
{
    assert(!isStepOpen && "close the current step before calling BeginStep()");

    isStepOpen = true;
}

void GraphDocument::EndStep()
{
    assert(isStepOpen && "no step is open");

    isStepOpen = false;

    if (!openStep.Deltas.empty())
    {
        pushUndo(std::move(openStep));
        openStep = UndoStep{};
    }
}

void GraphDocument::CancelStep()
{
    assert(isStepOpen && "no step is open");

    isStepOpen = false;

    if (!openStep.Deltas.empty())
    {
        const bool changesGraph = openStep.ChangesGraph;
        [[maybe_unused]] UndoStep discarded = applyAndInvert(std::move(openStep));
        openStep = UndoStep{};
        afterChange(changesGraph);
    }
}

bool GraphDocument::IsStepOpen() const noexcept
{
    return isStepOpen;
}

bool GraphDocument::CanUndo() const noexcept
{
    return !isStepOpen && !undoSteps.empty();
}

bool GraphDocument::CanRedo() const noexcept
{
    return !isStepOpen && !redoSteps.empty();
}

bool GraphDocument::Undo()
{
    if (!CanUndo())
    {
        return false;
    }

    UndoStep step = std::move(undoSteps.back());
    undoSteps.pop_back();
    const bool changesGraph = step.ChangesGraph;
    redoSteps.push_back(applyAndInvert(std::move(step)));
    afterChange(changesGraph);

    return true;
}

bool GraphDocument::Redo()
{
    if (!CanRedo())
    {
        return false;
    }

    UndoStep step = std::move(redoSteps.back());
    redoSteps.pop_back();
    const bool changesGraph = step.ChangesGraph;
    undoSteps.push_back(applyAndInvert(std::move(step)));
    afterChange(changesGraph);

    return true;
}

std::span<const DocumentNode> GraphDocument::Nodes() const noexcept
{
    return nodes;
}

std::span<const Wire> GraphDocument::Wires() const noexcept
{
    return wires;
}

const DocumentNode* GraphDocument::Find(NodeId node) const noexcept
{
    const std::optional<size_t> index = indexOf(node);

    return index.has_value() ? &nodes[*index] : nullptr;
}

const cc::KindRegistry& GraphDocument::Kinds() const noexcept
{
    return *registry;
}

uint64_t GraphDocument::Revision() const noexcept
{
    return revision;
}

uint64_t GraphDocument::GraphRevision() const noexcept
{
    return graphRevision;
}

uint64_t GraphDocument::Generation() const noexcept
{
    return generation;
}

void GraphDocument::recordDelta(EditDelta delta, bool changes_graph)
{
    if (isStepOpen)
    {
        openStep.ChangesGraph = openStep.ChangesGraph || changes_graph;

        // Coalesce consecutive moves or parameter drags on the same node so interactive drags stay O(1) in memory.
        if (!openStep.Deltas.empty())
        {
            if (const NodeMoved* const moved = std::get_if<NodeMoved>(&delta))
            {
                const NodeMoved* const lastMoved = std::get_if<NodeMoved>(&openStep.Deltas.back());

                if (lastMoved != nullptr && lastMoved->Id == moved->Id)
                {
                    afterChange(changes_graph);

                    return;
                }
            }
            else if (const ParamsChanged* const changed = std::get_if<ParamsChanged>(&delta))
            {
                const ParamsChanged* const lastChanged = std::get_if<ParamsChanged>(&openStep.Deltas.back());

                if (lastChanged != nullptr && lastChanged->Id == changed->Id)
                {
                    afterChange(changes_graph);

                    return;
                }
            }
            else if (std::holds_alternative<SettingsChanged>(delta) &&
                     std::holds_alternative<SettingsChanged>(openStep.Deltas.back()))
            {
                afterChange(changes_graph);

                return;
            }
        }

        openStep.Deltas.push_back(std::move(delta));
    }
    else
    {
        UndoStep step;
        step.Deltas.push_back(std::move(delta));
        step.ChangesGraph = changes_graph;
        pushUndo(std::move(step));
    }

    afterChange(changes_graph);
}

void GraphDocument::afterChange(bool changes_graph) noexcept
{
    // here and not in indexOf(), which runs for each wire of a cycle check
    assert(std::ranges::is_sorted(nodes, {}, &DocumentNode::Id) && "nodes must remain sorted by NodeId");

    ++revision;

    if (changes_graph)
    {
        ++graphRevision;
    }
}

void GraphDocument::pushUndo(UndoStep step)
{
    redoSteps.clear();
    undoSteps.push_back(std::move(step));

    if (undoSteps.size() > k_MaxUndoSteps)
    {
        undoSteps.pop_front();
    }
}

GraphDocument::UndoStep GraphDocument::applyAndInvert(UndoStep step)
{
    UndoStep inverted;
    inverted.Deltas.reserve(step.Deltas.size());
    inverted.ChangesGraph = step.ChangesGraph;

    for (size_t index = step.Deltas.size(); index-- > 0;)
    {
        inverted.Deltas.push_back(applyAndInvertDelta(std::move(step.Deltas[index])));
    }

    return inverted;
}

GraphDocument::EditDelta GraphDocument::applyAndInvertDelta(EditDelta delta)
{
    if (const NodeAdded* const added = std::get_if<NodeAdded>(&delta))
    {
        const std::optional<size_t> index = indexOf(added->Id);
        assert(index.has_value() && "undo target node must exist");

        DocumentNode removed = std::move(nodes[*index]);
        nodes.erase(nodes.begin() + static_cast<std::ptrdiff_t>(*index));

        const NodeId id = removed.Id;
        std::vector<Wire> removedWires;
        const auto touchesNode = [id, &removedWires](const Wire& wire)
        {
            const bool touches = wire.From == id || wire.To == id;

            if (touches)
            {
                removedWires.push_back(wire);
            }

            return touches;
        };
        std::erase_if(wires, touchesNode);

        return NodeRemoved{ .Node = std::move(removed), .Wires = std::move(removedWires) };
    }

    if (NodeRemoved* const removed = std::get_if<NodeRemoved>(&delta))
    {
        const NodeId id = removed->Node.Id;
        const auto insertAt = std::ranges::lower_bound(nodes, id, {}, &DocumentNode::Id);
        assert((insertAt == nodes.end() || insertAt->Id != id) && "restored node ID must not already exist");

        nodes.insert(insertAt, std::move(removed->Node));
        wires.insert(wires.end(), removed->Wires.begin(), removed->Wires.end());

        return NodeAdded{ .Id = id };
    }

    if (NodeMoved* const moved = std::get_if<NodeMoved>(&delta))
    {
        const std::optional<size_t> index = indexOf(moved->Id);
        assert(index.has_value() && "moved node must exist");

        std::swap(nodes[*index].Position, moved->Previous);

        return *moved;
    }

    if (ParamsChanged* const changed = std::get_if<ParamsChanged>(&delta))
    {
        const std::optional<size_t> index = indexOf(changed->Id);
        assert(index.has_value() && "parameter target node must exist");

        std::swap(nodes[*index].Params, changed->Previous);

        return std::move(*changed);
    }

    if (SettingsChanged* const changed = std::get_if<SettingsChanged>(&delta))
    {
        std::swap(settings.Value, changed->Previous);

        return std::move(*changed);
    }

    WireChanged& wireChanged = std::get<WireChanged>(delta);

    if (wireChanged.Current.has_value())
    {
        const auto isCurrent = [&wireChanged](const Wire& wire)
        {
            return wire.To == wireChanged.Current->To && wire.Slot == wireChanged.Current->Slot;
        };
        [[maybe_unused]] const auto erased = std::erase_if(wires, isCurrent);
        assert(erased == 1 && "expected current wire to exist before reverting");
    }

    if (wireChanged.Previous.has_value())
    {
        wires.push_back(*wireChanged.Previous);
    }

    std::swap(wireChanged.Previous, wireChanged.Current);

    return wireChanged;
}

std::optional<size_t> GraphDocument::indexOf(NodeId node) const noexcept
{
    const auto found = std::ranges::lower_bound(nodes, node, {}, &DocumentNode::Id);

    if (found == nodes.end() || found->Id != node)
    {
        return std::nullopt;
    }

    return static_cast<size_t>(found - nodes.begin());
}

std::expected<Wire, EditResult> GraphDocument::resolve(const Wire& wire) const
{
    const DocumentNode* const from = Find(wire.From);
    const DocumentNode* const to = Find(wire.To);

    if (from == nullptr || to == nullptr)
    {
        return std::unexpected(EditResult::UnknownNode);
    }

    const std::span<const cc::Output> outputs = registry->Ops(from->Kind).Outputs;
    const std::span<const cc::Slot> slots = registry->Ops(to->Kind).Slots;
    const auto output = std::ranges::find(outputs, wire.Output, &cc::Output::Name);
    const auto slot = std::ranges::find(slots, wire.Slot, &cc::Slot::Name);

    if (output == outputs.end())
    {
        return std::unexpected(EditResult::UnknownOutput);
    }

    if (slot == slots.end())
    {
        return std::unexpected(EditResult::UnknownSlot);
    }

    if (const EditResult fit = CheckFit(*output, *slot); fit != EditResult::Success)
    {
        return std::unexpected(fit);
    }

    // A loop needs a wire out of To. Most wires of a file, and every wire into a new node, end the check here.
    const bool canLoop = wire.From == wire.To || std::ranges::contains(wires, wire.To, &Wire::From);

    if (canLoop && reads(wire.From, wire.To))
    {
        return std::unexpected(EditResult::WouldMakeCycle);
    }

    return Wire{ .From = wire.From, .Output = output->Name, .To = wire.To, .Slot = slot->Name };
}

// Returns true if reader equals source or depends on source transitively.
bool GraphDocument::reads(NodeId reader, NodeId source) const
{
    if (reader == source)
    {
        return true;
    }

    if (wires.empty())
    {
        return false;
    }

    const int32_t nodeCount = static_cast<int32_t>(nodes.size());
    const int32_t startIndex = static_cast<int32_t>(*indexOf(reader));
    const int32_t targetIndex = static_cast<int32_t>(*indexOf(source));

    // Build a flat CSR of incoming edges so traversal stays O(V + E) instead of scanning wires per node.
    std::vector<int32_t> offsets(static_cast<size_t>(nodeCount) + 1, 0);

    for (const Wire& wire : wires)
    {
        ++offsets[*indexOf(wire.To) + 1];
    }

    for (int32_t index = 1; index <= nodeCount; ++index)
    {
        offsets[static_cast<size_t>(index)] += offsets[static_cast<size_t>(index - 1)];
    }

    std::vector<int32_t> writeCursor = offsets;
    std::vector<int32_t> incoming(wires.size(), 0);

    for (const Wire& wire : wires)
    {
        const size_t toIndex = *indexOf(wire.To);
        const int32_t fromIndex = static_cast<int32_t>(*indexOf(wire.From));
        incoming[static_cast<size_t>(writeCursor[toIndex]++)] = fromIndex;
    }

    std::vector<int32_t> pending{ startIndex };
    std::vector<uint8_t> visited(static_cast<size_t>(nodeCount), 0);
    visited[static_cast<size_t>(startIndex)] = 1;

    while (!pending.empty())
    {
        const int32_t current = pending.back();
        pending.pop_back();

        const int32_t begin = offsets[static_cast<size_t>(current)];
        const int32_t end = offsets[static_cast<size_t>(current) + 1];

        for (int32_t edge = begin; edge < end; ++edge)
        {
            const int32_t upstream = incoming[static_cast<size_t>(edge)];

            if (upstream == targetIndex)
            {
                return true;
            }

            if (visited[static_cast<size_t>(upstream)] == 0)
            {
                visited[static_cast<size_t>(upstream)] = 1;
                pending.push_back(upstream);
            }
        }
    }

    return false;
}

namespace
{
    // Used to skip pushing an undo step when a parameter edit is a no-op.
    bool HaveEqualBytes(const cc::ParamsBox& left, const cc::ParamsBox& right)
    {
        // NaN values have no canonical byte representation.
        if (left.FindNaN().has_value() || right.FindNaN().has_value())
        {
            return false;
        }

        foundation::content::BytesSink leftBytes;
        foundation::content::BytesSink rightBytes;
        left.Encode(leftBytes);
        right.Encode(rightBytes);

        return std::ranges::equal(leftBytes.Bytes(), rightBytes.Bytes());
    }
}

}
