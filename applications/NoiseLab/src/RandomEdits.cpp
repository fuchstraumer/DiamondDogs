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
    // Writes a new seed into params if P has a Seed field (directly or under Octaves).
    template<typename P>
    void ChangeSeed(graphdoc::GraphDocument& document, const graphdoc::DocumentNode& node, uint32_t seed)
    {
        const P* const old = node.Params.As<P>();

        if (old == nullptr)
        {
            return;
        }

        P changed = *old;

        if constexpr (requires(P& p) { p.Octaves.Seed; })
        {
            changed.Octaves.Seed = seed;
        }
        else
        {
            changed.Seed = seed;
        }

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
    const int32_t action = pick(11);

    if (!nodes.empty() && action == 0)
    {
        document.Undo();

        return;
    }

    // An undo can remove the whole graph, leaving nothing else to edit until a redo.
    if (nodes.empty() || action == 1)
    {
        document.Redo();

        return;
    }

    // Copy because an edit mutates the document's node vector.
    const graphdoc::DocumentNode node = nodes[static_cast<size_t>(pick(static_cast<int32_t>(nodes.size())))];
    const graphdoc::NodeId other = nodes[static_cast<size_t>(pick(static_cast<int32_t>(nodes.size())))].Id;
    const std::span<const cc::Slot> slots = document.Kinds().Ops(node.Kind).Slots;

    // Refused edits are expected and leave the document unchanged.
    if (action <= 5)
    {
        const uint32_t seed = static_cast<uint32_t>(pick(1000));
        ChangeSeed<noise::FbmParams>(document, node, seed);
        ChangeSeed<noise::RidgedMultiParams>(document, node, seed);
        ChangeSeed<noise::CellularParams>(document, node, seed);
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
    // Keep source nodes alive so the graph continues to produce GPU work.
    else if (action == 9 && !slots.empty())
    {
        [[maybe_unused]] const graphdoc::EditResult result = document.RemoveNode(node.Id);
    }
    else if (action == 10)
    {
        const graphdoc::CanvasPosition moved
        {
            .X = node.Position.X + static_cast<float>(pick(41) - 20),
            .Y = node.Position.Y + static_cast<float>(pick(41) - 20),
        };
        [[maybe_unused]] const graphdoc::EditResult result = document.MoveNode(node.Id, moved);
    }
}

int32_t RandomEdits::pick(int32_t count) noexcept
{
    return static_cast<int32_t>(random() % static_cast<uint32_t>(count));
}

}
