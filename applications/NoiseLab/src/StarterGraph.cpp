#include "StarterGraph.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "NoiseKinds.hpp"
#include "ParamsBox.hpp"
#include <cassert>
#include <expected>
#include <string_view>
#include <utility>

namespace noise_lab
{

namespace
{
    template<typename P>
    graphdoc::NodeId Add(graphdoc::GraphDocument& document, std::string_view kind, graphdoc::CanvasPosition position,
                         P params)
    {
        const std::expected<graphdoc::NodeId, graphdoc::EditResult> added = document.AddNode(kind, position);
        assert(added.has_value() && "unknown starter graph node kind");
        const graphdoc::NodeId node = *added;
        [[maybe_unused]] const graphdoc::EditResult result =
            document.SetParams(node, cc::ParamsBox::Make(std::move(params)));
        assert(result == graphdoc::EditResult::Success && "the parameters are of another kind");

        return node;
    }

    void Connect(graphdoc::GraphDocument& document, graphdoc::NodeId from, graphdoc::NodeId to, std::string_view slot)
    {
        [[maybe_unused]] const graphdoc::EditResult result = document.Connect({ from, "Field", to, slot });
        assert(result == graphdoc::EditResult::Success && "the starter graph has a wire that does not fit");
    }
}

void AddStarterGraph(graphdoc::GraphDocument& document)
{
    noise::RidgedMultiParams ridges;
    ridges.Octaves.Seed = 7;
    noise::FbmParams plains;
    plains.Octaves.Frequency = 0.8f;
    plains.Octaves.Seed = 21;
    noise::FbmParams mask;
    mask.Octaves.Frequency = 0.45f;
    mask.Octaves.OctaveCount = 4;
    mask.Octaves.Seed = 3;
    noise::CellularParams cells;
    cells.Frequency = 1.5f;

    document.BeginStep();
    const graphdoc::NodeId ridge = Add(document, "noise.RidgedMulti", { 0.0f, 0.0f }, ridges);
    const graphdoc::NodeId plain = Add(document, "noise.Fbm", { 0.0f, 260.0f }, plains);
    const graphdoc::NodeId control = Add(document, "noise.Fbm", { 0.0f, 520.0f }, mask);
    const graphdoc::NodeId mountains =
        Add(document, "noise.ScaleBias", { 260.0f, 0.0f }, noise::ScaleBiasParams{ .Scale = 0.9f, .Bias = -0.35f });
    const graphdoc::NodeId lowlands =
        Add(document, "noise.ScaleBias", { 260.0f, 260.0f }, noise::ScaleBiasParams{ .Scale = 0.25f, .Bias = -0.5f });
    const graphdoc::NodeId select =
        Add(document, "noise.Select", { 520.0f, 130.0f },
            noise::SelectParams{ .Lower = 0.05f, .Upper = 2.0f, .Falloff = 0.25f });
    const graphdoc::NodeId detail = Add(document, "noise.Cellular", { 0.0f, 780.0f }, cells);
    const graphdoc::NodeId faint =
        Add(document, "noise.ScaleBias", { 260.0f, 780.0f }, noise::ScaleBiasParams{ .Scale = 0.2f, .Bias = -0.1f });
    const graphdoc::NodeId sum = Add(document, "noise.Add", { 780.0f, 400.0f }, noise::NoParams{});

    Connect(document, ridge, mountains, "Source");
    Connect(document, plain, lowlands, "Source");
    Connect(document, mountains, select, "Inside");
    Connect(document, lowlands, select, "Outside");
    Connect(document, control, select, "Control");
    Connect(document, detail, faint, "Source");
    Connect(document, select, sum, "Left");
    Connect(document, faint, sum, "Right");
    document.EndStep();
}

}
