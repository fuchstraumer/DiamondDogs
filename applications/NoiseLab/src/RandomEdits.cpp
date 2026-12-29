#include "RandomEdits.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "NoiseKinds.hpp"
#include "ParamsBox.hpp"
#include <span>
#include <utility>

namespace noise_lab
{

namespace
{
    // Another seed for a node that has one. A node without a seed stays as it is.
    template<typename P>
    void ChangeSeed(graphdoc::GraphDocument& document, const graphdoc::DocumentNode& node, uint32_t seed)
    {
        const P* const old = node.Params.As<P>();

        if (old == nullptr)
        {
            return;
        }

        P changed = *old;
        changed.Octaves.Seed = seed;
        [[maybe_unused]] const graphdoc::EditResult result =
            document.SetParams(node.Id, cc::ParamsBox::Make(std::move(changed)));
    }
}

RandomEdits::RandomEdits(uint32_t seed) noexcept :
    random{ seed }
{
}

void RandomEdits::EditOnce(graphdoc::GraphDocument& document)
{
    const std::span<const graphdoc::DocumentNode> nodes = document.Nodes();
    const int32_t action = pick(10);

    if (!nodes.empty() && action == 0)
    {
        document.Undo();

        return;
    }

    // an undo can take back the whole graph, and then there is nothing else to edit
    if (nodes.empty() || action == 1)
    {
        document.Redo();

        return;
    }

    // a copy: an edit moves the nodes of the document
    const graphdoc::DocumentNode node = nodes[static_cast<size_t>(pick(static_cast<int32_t>(nodes.size())))];
    const graphdoc::NodeId other = nodes[static_cast<size_t>(pick(static_cast<int32_t>(nodes.size())))].Id;
    const std::span<const cc::Slot> slots = document.Kinds().Ops(node.Kind).Slots;

    // A refused edit is fine here: it changes nothing.
    if (action <= 5)
    {
        const uint32_t seed = static_cast<uint32_t>(pick(1000));
        ChangeSeed<noise::FbmParams>(document, node, seed);
        ChangeSeed<noise::RidgedMultiParams>(document, node, seed);
    }
    else if (action <= 7 && !slots.empty())
    {
        const std::string_view slot = slots[static_cast<size_t>(pick(static_cast<int32_t>(slots.size())))].Name;
        [[maybe_unused]] const graphdoc::EditResult result = document.Connect({ other, "Field", node.Id, slot });
    }
    else if (action == 8 && !slots.empty())
    {
        [[maybe_unused]] const graphdoc::EditResult result = document.Disconnect(node.Id, slots.front().Name);
    }
    // without its sources a graph computes nothing, and then this tests nothing
    else if (action == 9 && !slots.empty())
    {
        [[maybe_unused]] const graphdoc::EditResult result = document.RemoveNode(node.Id);
    }
}

int32_t RandomEdits::pick(int32_t count) noexcept
{
    return static_cast<int32_t>(random() % static_cast<uint32_t>(count));
}

}
