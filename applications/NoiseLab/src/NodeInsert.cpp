#include "NodeInsert.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include <algorithm>
#include <iterator>
#include <span>

namespace noise_lab
{

std::optional<int32_t> FindFittingPin(const graphdoc::GraphDocument& document, const WireEnd& wire, cc::KindId kind)
{
    const graphdoc::DocumentNode* const node = document.Find(wire.Node);

    if (node == nullptr)
    {
        return std::nullopt;
    }

    const cc::KindOps& fixed = document.Kinds().Ops(node->Kind);
    const cc::KindOps& added = document.Kinds().Ops(kind);
    const size_t index = static_cast<size_t>(wire.Index);

    if (wire.IsOutput)
    {
        const cc::Output& output = fixed.Outputs[index];
        const auto takesIt = [&output](const cc::Slot& slot)
        {
            return graphdoc::CheckFit(output, slot) == graphdoc::EditResult::Success;
        };
        const auto slot = std::ranges::find_if(added.Slots, takesIt);

        return slot == added.Slots.end() ? std::nullopt
                                         : std::optional{ static_cast<int32_t>(slot - added.Slots.begin()) };
    }

    const cc::Slot& slot = fixed.Slots[index];
    const auto fillsIt = [&slot](const cc::Output& output)
    {
        return graphdoc::CheckFit(output, slot) == graphdoc::EditResult::Success;
    };
    const auto output = std::ranges::find_if(added.Outputs, fillsIt);

    return output == added.Outputs.end() ? std::nullopt
                                         : std::optional{ static_cast<int32_t>(output - added.Outputs.begin()) };
}

graphdoc::NodeId InsertNode(graphdoc::GraphDocument& document, cc::KindId kind, graphdoc::CanvasPosition position,
                            const std::optional<WireEnd>& wire)
{
    const std::optional<int32_t> pin = wire.has_value() ? FindFittingPin(document, *wire, kind) : std::nullopt;
    const cc::KindOps& added = document.Kinds().Ops(kind);

    document.BeginStep();
    const graphdoc::NodeId node = *document.AddNode(added.Name, position);

    if (pin.has_value())
    {
        const cc::KindOps& fixed = document.Kinds().Ops(document.Find(wire->Node)->Kind);
        const size_t fixedIndex = static_cast<size_t>(wire->Index);
        const size_t addedIndex = static_cast<size_t>(*pin);
        const graphdoc::Wire made = wire->IsOutput
            ? graphdoc::Wire{ wire->Node, fixed.Outputs[fixedIndex].Name, node, added.Slots[addedIndex].Name }
            : graphdoc::Wire{ node, added.Outputs[addedIndex].Name, wire->Node, fixed.Slots[fixedIndex].Name };
        // a new node has no other wire, so this cannot make a loop
        [[maybe_unused]] const graphdoc::EditResult connected = document.Connect(made);
    }

    document.EndStep();

    return node;
}

}
