#include "RuntimePart.hpp"
#include "ContentTypes.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace graphdoc
{

namespace
{
    // What the transform knows of a node while it walks the document.
    struct NodeFacts
    {
        const DocumentNode* Node{ nullptr };
        std::vector<const Wire*> Inputs;
        std::vector<NodeId> Readers;
        int32_t UnvisitedInputs{ 0 };
        // The node that keeps this one from running. Invalid for a complete node.
        NodeId Cause;
        uint32_t RuntimeIndex{ 0 };
    };

    using FactsById = std::map<NodeId, NodeFacts>;

    [[nodiscard]] FactsById GatherFacts(const GraphDocument& document);
    // Finds the problems of one node. All its inputs must have been visited.
    void VisitNode(const cc::KindRegistry& kinds, const FactsById& facts, NodeFacts& node,
                   std::vector<NodeProblem>& problems);
}

RuntimePart ExtractRuntimePart(const GraphDocument& document)
{
    const cc::KindRegistry& kinds = document.Kinds();
    FactsById facts = GatherFacts(document);
    RuntimePart part;
    std::vector<NodeId> ready;

    for (const auto& [id, node] : facts)
    {
        if (node.UnvisitedInputs == 0)
        {
            ready.push_back(id);
        }
    }

    // A document has no cycle, so this reaches every node, and each one after its inputs.
    while (!ready.empty())
    {
        NodeFacts& node = facts.at(ready.back());
        ready.pop_back();
        VisitNode(kinds, facts, node, part.Problems);

        for (const NodeId reader : node.Readers)
        {
            if (--facts.at(reader).UnvisitedInputs == 0)
            {
                ready.push_back(reader);
            }
        }
    }

    for (auto& [id, node] : facts)
    {
        if (node.Cause.IsValid())
        {
            continue;
        }

        node.RuntimeIndex = static_cast<uint32_t>(part.Nodes.size());
        part.Nodes.push_back(id);
        part.Graph.Nodes.push_back(cc::AuthoredNode
        {
            .KindName = std::string{ kinds.Ops(node.Node->Kind).Name },
            .Params = node.Node->Params,
        });
    }

    for (const NodeId id : part.Nodes)
    {
        const NodeFacts& reader = facts.at(id);

        for (const Wire* const wire : reader.Inputs)
        {
            part.Graph.Edges.push_back(cc::AuthoredEdge
            {
                .FromNode = facts.at(wire->From).RuntimeIndex,
                .FromOutput = std::string{ wire->Output },
                .ToNode = reader.RuntimeIndex,
                .ToSlot = std::string{ wire->Slot },
            });
        }
    }

    std::ranges::stable_sort(part.Problems, {}, &NodeProblem::Node);

    return part;
}

namespace
{
    FactsById GatherFacts(const GraphDocument& document)
    {
        FactsById facts;

        for (const std::shared_ptr<const DocumentNode>& node : document.Nodes())
        {
            facts[node->Id].Node = node.get();
        }

        for (const Wire& wire : document.Wires())
        {
            NodeFacts& reader = facts.at(wire.To);
            reader.Inputs.push_back(&wire);
            ++reader.UnvisitedInputs;
            facts.at(wire.From).Readers.push_back(wire.To);
        }

        return facts;
    }

    void VisitNode(const cc::KindRegistry& kinds, const FactsById& facts, NodeFacts& node,
                   std::vector<NodeProblem>& problems)
    {
        const NodeId id = node.Node->Id;

        if (const std::optional<std::string> path = node.Node->Params.FindNaN())
        {
            problems.push_back(NodeProblem
            {
                .Node = id,
                .Kind = NodeProblemKind::NaNParameter,
                .Where = *path,
                .Cause = id,
            });
            node.Cause = id;
        }

        for (const cc::Slot& slot : kinds.Ops(node.Node->Kind).Slots)
        {
            const auto isInSlot = [&slot](const Wire* wire)
            {
                return wire->Slot == slot.Name;
            };
            const auto wire = std::ranges::find_if(node.Inputs, isInSlot);

            if (wire == node.Inputs.end())
            {
                if (slot.Use == cc::SlotUse::Required)
                {
                    problems.push_back(NodeProblem
                    {
                        .Node = id,
                        .Kind = NodeProblemKind::OpenSlot,
                        .Where = std::string{ slot.Name },
                        .Cause = id,
                    });
                    node.Cause = id;
                }

                continue;
            }

            const NodeId cause = facts.at((*wire)->From).Cause;

            if (cause.IsValid())
            {
                problems.push_back(NodeProblem
                {
                    .Node = id,
                    .Kind = NodeProblemKind::InputNotComplete,
                    .Where = std::string{ slot.Name },
                    .Cause = cause,
                });

                // The author must fix the own problems of a node first.
                if (!node.Cause.IsValid())
                {
                    node.Cause = cause;
                }
            }
        }
    }
}

}
