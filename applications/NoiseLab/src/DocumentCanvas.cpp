#include "DocumentCanvas.hpp"
#include "ContentDiagnostic.hpp"
#include "Executor.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "LiveGraph.hpp"
#include "PreviewAtlas.hpp"
#include "RuntimePart.hpp"
#include <algorithm>
#include <cassert>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

namespace noise_lab
{

namespace
{
    // "noise.RidgedMulti" is "Ridged multi"
    [[nodiscard]] std::string TitleOf(std::string_view kind_name);
    [[nodiscard]] std::string TextOf(graphdoc::EditResult result);

    template<typename... Handlers>
    struct Overloaded : Handlers...
    {
        using Handlers::operator()...;
    };
}

DocumentCanvas::DocumentCanvas(graphdoc::GraphDocument& document, const graphdoc::LiveGraph& live,
                               const cc::Executor& executor, const PreviewAtlas& previews, uint64_t atlas_texture) :
    document{ &document },
    live{ &live },
    executor{ &executor },
    previews{ &previews },
    atlasTexture{ atlas_texture }
{
    const cc::KindRegistry& kinds = document.Kinds();

    for (uint32_t value = 1; value <= kinds.Count(); ++value)
    {
        const cc::KindId kind{ value };
        const cc::KindOps& ops = kinds.Ops(kind);
        KindNames names{ .Title = TitleOf(ops.Name), .Inputs = {}, .Outputs = {} };

        for (const cc::Slot& slot : ops.Slots)
        {
            names.Inputs.push_back(dd::ui::CanvasPin{ .Name = slot.Name, .Color = slot.Payload });
        }

        for (const cc::Output& output : ops.Outputs)
        {
            names.Outputs.push_back(dd::ui::CanvasPin{ .Name = output.Name, .Color = output.Payload });
        }

        kindNames.emplace(kind, std::move(names));
    }
}

void DocumentCanvas::Draw()
{
    describe();
    canvas.Draw("##graph", dd::ui::CanvasGraph{ .Nodes = nodes, .Wires = wires }, *this);
}

dd::ui::NodeCanvas& DocumentCanvas::Canvas() noexcept
{
    return canvas;
}

bool DocumentCanvas::IsWorking() const noexcept
{
    return isWorking;
}

std::string DocumentCanvas::RefusalOf(const dd::ui::ConnectRequest& request) const
{
    const graphdoc::EditResult result = document->CheckWire(wireOf(request.Wire));

    return result == graphdoc::EditResult::Success ? std::string{} : TextOf(result);
}

void DocumentCanvas::Push(dd::ui::CanvasRequest request)
{
    // The canvas took each id and pin from the document in this frame, so an edit can only be refused for a wire.
    document->BeginStep();

    const Overloaded handlers
    {
        [this](const dd::ui::MoveNodesRequest& move)
        {
            for (const dd::ui::NodeMove& node : move.Moves)
            {
                [[maybe_unused]] const graphdoc::EditResult moved = document->MoveNode(
                    graphdoc::NodeId{ static_cast<uint32_t>(node.Node) }, { node.Position.X, node.Position.Y });
            }
        },
        [this](const dd::ui::RemoveNodesRequest& remove)
        {
            for (const uint64_t node : remove.Nodes)
            {
                [[maybe_unused]] const graphdoc::EditResult removed =
                    document->RemoveNode(graphdoc::NodeId{ static_cast<uint32_t>(node) });
            }
        },
        [this](const dd::ui::ConnectRequest& connect)
        {
            if (connect.Replaces.has_value())
            {
                const graphdoc::Wire old = wireOf(*connect.Replaces);
                [[maybe_unused]] const graphdoc::EditResult gone = document->Disconnect(old.To, old.Slot);
            }

            [[maybe_unused]] const graphdoc::EditResult connected = document->Connect(wireOf(connect.Wire));
        },
        [this](const dd::ui::DisconnectRequest& disconnect)
        {
            const graphdoc::Wire old = wireOf(disconnect.Wire);
            [[maybe_unused]] const graphdoc::EditResult gone = document->Disconnect(old.To, old.Slot);
        },
        [](const dd::ui::MenuRequest&)
        {
            // the menu that adds nodes is the next step of the app
        },
    };
    std::visit(handlers, request);
    document->EndStep();
}

void DocumentCanvas::describe()
{
    nodes.clear();
    wires.clear();
    messages.assign(document->Nodes().size(), std::string{});
    isWorking = false;
    size_t index = 0;

    for (const graphdoc::DocumentNode& node : document->Nodes())
    {
        const KindNames& names = namesOf(node.Kind);
        const std::optional<Preview> preview = previews->Of(node.Id);
        dd::ui::CanvasNode shown
        {
            .Id = node.Id.Value,
            .Title = names.Title,
            .Position = { node.Position.X, node.Position.Y },
            .Inputs = names.Inputs,
            .Outputs = names.Outputs,
            .Picture = preview.has_value() ? dd::ui::CanvasPicture{ atlasTexture, preview->Uv, preview->Aspect }
                                           : dd::ui::CanvasPicture{},
        };
        describeState(node.Id, shown, messages[index]);
        isWorking = isWorking || shown.State == dd::ui::CanvasNodeState::Working;
        shown.Message = messages[index];
        nodes.push_back(shown);
        ++index;
    }

    const auto pinIndex = [](std::span<const dd::ui::CanvasPin> pins, std::string_view name)
    {
        return static_cast<int32_t>(std::ranges::find(pins, name, &dd::ui::CanvasPin::Name) - pins.begin());
    };

    for (const graphdoc::Wire& wire : document->Wires())
    {
        wires.push_back(dd::ui::CanvasWire
        {
            .FromNode = wire.From.Value,
            .Output = pinIndex(namesOf(document->Find(wire.From)->Kind).Outputs, wire.Output),
            .ToNode = wire.To.Value,
            .Input = pinIndex(namesOf(document->Find(wire.To)->Kind).Inputs, wire.Slot),
        });
    }
}

void DocumentCanvas::describeState(graphdoc::NodeId node, dd::ui::CanvasNode& shown, std::string& message) const
{
    const cc::Root* const root = live->RootOf(node);

    if (root == nullptr)
    {
        shown.State = dd::ui::CanvasNodeState::Incomplete;
        const auto problem = std::ranges::find(live->Problems(), node, &graphdoc::NodeProblem::Node);

        if (problem == live->Problems().end())
        {
            return;
        }

        const graphdoc::DocumentNode* const cause = document->Find(problem->Cause);

        switch (problem->Kind)
        {
        case graphdoc::NodeProblemKind::OpenSlot:
            message = std::format("Connect {}", problem->Where);
            break;
        case graphdoc::NodeProblemKind::NaNParameter:
            message = std::format("{} is not a number", problem->Where);
            break;
        case graphdoc::NodeProblemKind::InputNotComplete:
            message = cause != nullptr ? std::format("Waits for {}", namesOf(cause->Kind).Title) : std::string{};
            break;
        case graphdoc::NodeProblemKind::Invalid:
            break;
        }

        return;
    }

    const cc::RootView view = root->View();

    if (view.State == cc::TargetState::Failed)
    {
        shown.State = dd::ui::CanvasNodeState::Failed;
        const std::span<const cc::Diagnostic> problems = executor->FailureDiagnostics(view.Error.Failure);
        message = problems.empty() ? "Failed" : problems.front().Message;
    }
    else
    {
        shown.State = view.State == cc::TargetState::Succeeded ? dd::ui::CanvasNodeState::Ready
                                                               : dd::ui::CanvasNodeState::Working;
    }
}

const DocumentCanvas::KindNames& DocumentCanvas::namesOf(cc::KindId kind) const
{
    return kindNames.at(kind);
}

graphdoc::Wire DocumentCanvas::wireOf(const dd::ui::CanvasWire& wire) const
{
    const graphdoc::NodeId from{ static_cast<uint32_t>(wire.FromNode) };
    const graphdoc::NodeId to{ static_cast<uint32_t>(wire.ToNode) };
    const KindNames& producer = namesOf(document->Find(from)->Kind);
    const KindNames& consumer = namesOf(document->Find(to)->Kind);

    return graphdoc::Wire
    {
        .From = from,
        .Output = producer.Outputs[static_cast<size_t>(wire.Output)].Name,
        .To = to,
        .Slot = consumer.Inputs[static_cast<size_t>(wire.Input)].Name,
    };
}

namespace
{
    std::string TitleOf(std::string_view kind_name)
    {
        const std::string_view name = kind_name.substr(kind_name.find('.') + 1);

        // Fractional Brownian motion is always written like this
        if (name == "Fbm")
        {
            return "fBm";
        }

        std::string title;

        for (const char letter : name)
        {
            const bool isUpper = letter >= 'A' && letter <= 'Z';

            if (isUpper && !title.empty())
            {
                title += ' ';
                title += static_cast<char>(letter - 'A' + 'a');
            }
            else
            {
                title += letter;
            }
        }

        return title;
    }

    std::string TextOf(graphdoc::EditResult result)
    {
        switch (result)
        {
        case graphdoc::EditResult::WouldMakeCycle:
            return "This would make a loop";
        case graphdoc::EditResult::ArtifactsDiffer:
        case graphdoc::EditResult::PayloadsDiffer:
            return "This input takes another type";
        default:
            return std::string{ graphdoc::ToString(result) };
        }
    }
}

}
