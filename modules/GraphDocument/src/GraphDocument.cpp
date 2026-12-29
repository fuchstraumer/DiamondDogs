#include "GraphDocument.hpp"
#include "ContentTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/BytesSink.hpp"
#include "content/JsonDecode.hpp"
#include <algorithm>
#include <cassert>
#include <unordered_set>
#include <utility>

namespace graphdoc
{

namespace
{
    [[nodiscard]] bool HaveEqualBytes(const cc::ParamsBox& left, const cc::ParamsBox& right);
    [[nodiscard]] NodeId IdOf(const std::shared_ptr<const DocumentNode>& node) noexcept;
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
    }

    return "Invalid";
}

GraphDocument::GraphDocument(const cc::KindRegistry& registry) :
    registry{ &registry }
{
    assert(registry.IsFrozen() && "freeze the registry before a document uses it");
}

std::expected<NodeId, EditResult> GraphDocument::AddNode(std::string_view kind_name, CanvasPosition position)
{
    const std::optional<cc::KindId> kind = registry->Find(kind_name);

    if (!kind.has_value())
    {
        return std::unexpected(EditResult::UnknownKind);
    }

    // An empty object gives every parameter its default.
    cc::ParamsDecode defaults = registry->Ops(*kind).DecodeParams("{}", foundation::content::DecodeOptions{});

    beforeChange();
    const NodeId id{ ++lastId };
    state.Nodes.push_back(std::make_shared<const DocumentNode>(DocumentNode
    {
        .Id = id,
        .Kind = *kind,
        .Params = std::move(defaults.Params),
        .Position = position,
    }));
    afterChange(true);

    return id;
}

EditResult GraphDocument::RemoveNode(NodeId node)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    const auto touchesNode = [node](const Wire& wire)
    {
        return wire.From == node || wire.To == node;
    };

    beforeChange();
    state.Nodes.erase(state.Nodes.begin() + static_cast<std::ptrdiff_t>(*index));
    std::erase_if(state.Wires, touchesNode);
    afterChange(true);

    return EditResult::Success;
}

EditResult GraphDocument::MoveNode(NodeId node, CanvasPosition position)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    if (state.Nodes[*index]->Position == position)
    {
        return EditResult::Success;
    }

    beforeChange();
    DocumentNode moved = *state.Nodes[*index];
    moved.Position = position;
    state.Nodes[*index] = std::make_shared<const DocumentNode>(std::move(moved));
    afterChange(false);

    return EditResult::Success;
}

EditResult GraphDocument::SetParams(NodeId node, cc::ParamsBox params)
{
    const std::optional<size_t> index = indexOf(node);

    if (!index.has_value())
    {
        return EditResult::UnknownNode;
    }

    const DocumentNode& current = *state.Nodes[*index];

    if (params.TypeIdentity() != current.Params.TypeIdentity())
    {
        return EditResult::WrongParamsType;
    }

    if (HaveEqualBytes(params, current.Params))
    {
        return EditResult::Success;
    }

    beforeChange();
    DocumentNode changed
    {
        .Id = current.Id,
        .Kind = current.Kind,
        .Params = std::move(params),
        .Position = current.Position,
    };
    state.Nodes[*index] = std::make_shared<const DocumentNode>(std::move(changed));
    afterChange(true);

    return EditResult::Success;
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

    if (std::ranges::contains(state.Wires, *resolved))
    {
        return EditResult::Success;
    }

    const auto isInSlot = [&resolved](const Wire& other)
    {
        return other.To == resolved->To && other.Slot == resolved->Slot;
    };

    beforeChange();
    std::erase_if(state.Wires, isInSlot);
    state.Wires.push_back(*resolved);
    afterChange(true);

    return EditResult::Success;
}

EditResult GraphDocument::Disconnect(NodeId to, std::string_view slot)
{
    const auto isInSlot = [to, slot](const Wire& wire)
    {
        return wire.To == to && wire.Slot == slot;
    };

    if (std::ranges::none_of(state.Wires, isInSlot))
    {
        return EditResult::NoSuchWire;
    }

    beforeChange();
    std::erase_if(state.Wires, isInSlot);
    afterChange(true);

    return EditResult::Success;
}

void GraphDocument::BeginStep()
{
    assert(!isStepOpen && "end the last step first");

    isStepOpen = true;
}

void GraphDocument::EndStep()
{
    assert(isStepOpen && "no step is open");

    isStepOpen = false;

    if (stepStart.has_value())
    {
        pushUndo(std::move(*stepStart));
        stepStart.reset();
    }
}

void GraphDocument::CancelStep()
{
    assert(isStepOpen && "no step is open");

    isStepOpen = false;

    if (stepStart.has_value())
    {
        state = std::move(*stepStart);
        stepStart.reset();
        afterChange(true);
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

    redoSteps.push_back(std::exchange(state, std::move(undoSteps.back())));
    undoSteps.pop_back();
    afterChange(true);

    return true;
}

bool GraphDocument::Redo()
{
    if (!CanRedo())
    {
        return false;
    }

    undoSteps.push_back(std::exchange(state, std::move(redoSteps.back())));
    redoSteps.pop_back();
    afterChange(true);

    return true;
}

std::span<const std::shared_ptr<const DocumentNode>> GraphDocument::Nodes() const noexcept
{
    return state.Nodes;
}

std::span<const Wire> GraphDocument::Wires() const noexcept
{
    return state.Wires;
}

const DocumentNode* GraphDocument::Find(NodeId node) const noexcept
{
    const std::optional<size_t> index = indexOf(node);

    return index.has_value() ? state.Nodes[*index].get() : nullptr;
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

void GraphDocument::beforeChange()
{
    if (!isStepOpen)
    {
        pushUndo(state);
    }
    else if (!stepStart.has_value())
    {
        stepStart = state;
    }
}

void GraphDocument::afterChange(bool changes_graph) noexcept
{
    ++revision;

    if (changes_graph)
    {
        ++graphRevision;
    }
}

void GraphDocument::pushUndo(State before)
{
    redoSteps.clear();
    undoSteps.push_back(std::move(before));

    if (undoSteps.size() > k_MaxUndoSteps)
    {
        undoSteps.erase(undoSteps.begin());
    }
}

std::optional<size_t> GraphDocument::indexOf(NodeId node) const noexcept
{
    const auto found = std::ranges::lower_bound(state.Nodes, node, {}, &IdOf);

    if (found == state.Nodes.end() || (*found)->Id != node)
    {
        return std::nullopt;
    }

    return static_cast<size_t>(found - state.Nodes.begin());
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

    if (output->Produces != slot->Accepts)
    {
        return std::unexpected(EditResult::ArtifactsDiffer);
    }

    if (!cc::PayloadsFit(output->Payload, slot->Payload))
    {
        return std::unexpected(EditResult::PayloadsDiffer);
    }

    if (reads(wire.From, wire.To))
    {
        return std::unexpected(EditResult::WouldMakeCycle);
    }

    return Wire{ .From = wire.From, .Output = output->Name, .To = wire.To, .Slot = slot->Name };
}

// True if reader is source, or reads it directly or through other nodes.
bool GraphDocument::reads(NodeId reader, NodeId source) const
{
    std::vector<NodeId> pending{ reader };
    std::unordered_set<uint32_t> visited{ reader.Value };

    while (!pending.empty())
    {
        const NodeId node = pending.back();
        pending.pop_back();

        if (node == source)
        {
            return true;
        }

        for (const Wire& wire : state.Wires)
        {
            if (wire.To == node && visited.insert(wire.From.Value).second)
            {
                pending.push_back(wire.From);
            }
        }
    }

    return false;
}

namespace
{
    // Used to make no undo step for an edit that changes nothing.
    bool HaveEqualBytes(const cc::ParamsBox& left, const cc::ParamsBox& right)
    {
        // A NaN has no canonical bytes.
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

    NodeId IdOf(const std::shared_ptr<const DocumentNode>& node) noexcept
    {
        return node->Id;
    }
}

}
