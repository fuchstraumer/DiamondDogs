#include "DocumentCanvas.hpp"
#include "CanvasGeometry.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "KindRegistry.hpp"
#include "LiveGraph.hpp"
#include "NodeCanvas.hpp"
#include "NodeInsert.hpp"
#include "ParameterEdits.hpp"
#include "PreviewAtlas.hpp"
#include "RuntimePart.hpp"
#include "SearchMenu.hpp"
#include "UiText.hpp"
#include "containers/SmallVector.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace noise_lab
{

namespace
{
    // "noise.RidgedMulti" is "Ridged multi"
    [[nodiscard]] std::string TitleOf(std::string_view kind_name);
    [[nodiscard]] std::string_view GroupOf(const cc::KindOps& ops) noexcept;
    [[nodiscard]] uint32_t AccentOf(const cc::KindOps& ops) noexcept;
    // Other names that an author can search for.
    [[nodiscard]] std::string_view KeywordsOf(std::string_view kind_name) noexcept;
    [[nodiscard]] std::string TextOf(graphdoc::EditResult result);

    template<typename... Handlers>
    struct Overloaded : Handlers...
    {
        using Handlers::operator()...;
    };
}

DocumentCanvas::DocumentCanvas(graphdoc::GraphDocument& _document, ParameterEdits& parameter_edits,
                               const graphdoc::LiveGraph& _live, const cc::Executor& _executor,
                               const PreviewAtlas& _previews, uint64_t atlas_texture) :
    document{ &_document },
    parameterEdits{ &parameter_edits },
    live{ &_live },
    executor{ &_executor },
    previews{ &_previews },
    atlasTexture{ atlas_texture }
{
    const cc::KindRegistry& kinds = _document.Kinds();
    kindNames.reserve(kinds.Count());
    menuOrder.reserve(kinds.Count());

    for (uint32_t value = 1; value <= kinds.Count(); ++value)
    {
        const cc::KindId kind{ value };
        const cc::KindOps& ops = kinds.Ops(kind);
        KindNames names{ .Title = TitleOf(ops.Name), .Inputs = {}, .Outputs = {}, .AccentColor = AccentOf(ops) };

        for (const cc::Slot& slot : ops.Slots)
        {
            names.Inputs.push_back(dd::ui::CanvasPin{ .Name = slot.Name, .Color = slot.Payload });
        }

        for (const cc::Output& output : ops.Outputs)
        {
            names.Outputs.push_back(dd::ui::CanvasPin{ .Name = output.Name, .Color = output.Payload });
        }

        kindNames.push_back(std::move(names));
        menuOrder.push_back(kind);
    }

    const auto slotCount = [&kinds](cc::KindId kind)
    {
        // two inputs or three are one group
        return std::min<size_t>(kinds.Ops(kind).Slots.size(), 2);
    };
    std::ranges::stable_sort(menuOrder, {}, slotCount);
}

void DocumentCanvas::Sync()
{
    describe();
    isSynced = true;
}

void DocumentCanvas::Draw()
{
    if (!isSynced)
    {
        describe();
    }

    isSynced = false;
    std::optional<dd::ui::LooseWire> loose;

    if (menu.IsOpen() && menuPlace.WireFrom.has_value())
    {
        loose = dd::ui::LooseWire{ .Fixed = *menuPlace.WireFrom, .End = menuPlace.Position };
    }

    canvas.Draw("##graph", dd::ui::CanvasGraph{ .Nodes = nodes, .Wires = wires, .Loose = loose }, *this);
    drawMenu();
    drawNodeContextMenu();
}

const dd::ui::CanvasNode* DocumentCanvas::Shown(uint64_t node) const noexcept
{
    return dd::ui::FindNode(nodes, node);
}

void DocumentCanvas::OpenMenu()
{
    openMenu(MenuPlace{ .Position = canvas.View().Origin, .WireFrom = std::nullopt });
}

void DocumentCanvas::DuplicateSelected()
{
    const std::span<const uint64_t> selected = canvas.Selection();

    if (selected.empty())
    {
        return;
    }

    parameterEdits->Finish();
    document->BeginStep();
    foundation::SmallVector<uint64_t, 16> duplicated;
    duplicated.reserve(selected.size());

    for (const uint64_t idValue : selected)
    {
        const graphdoc::DocumentNode* const source = document->Find(graphdoc::NodeId{ static_cast<uint32_t>(idValue) });

        if (source == nullptr)
        {
            continue;
        }

        const std::string_view kindName = document->Kinds().Ops(source->Kind).Name;
        const graphdoc::CanvasPosition offsetPos{ source->Position.X + 32.0f, source->Position.Y + 32.0f };
        const std::expected<graphdoc::NodeId, graphdoc::EditResult> added = document->AddNode(kindName, offsetPos);

        if (added.has_value())
        {
            [[maybe_unused]] const graphdoc::EditResult set = document->SetParams(*added, source->Params);
            duplicated.push_back(added->Value);
        }
    }

    document->EndStep();

    if (!duplicated.empty())
    {
        canvas.Select(duplicated);
    }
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
    // not an edit, so it must not be an undo step
    if (const dd::ui::MenuRequest* const wanted = std::get_if<dd::ui::MenuRequest>(&request))
    {
        if (wanted->Node == 0u)
        {
            openMenu(MenuPlace{ .Position = wanted->Position, .WireFrom = wanted->WireFrom });
        }
        else
        {
            if (!std::ranges::contains(canvas.Selection(), wanted->Node))
            {
                const std::array<uint64_t, 1> single{ wanted->Node };
                canvas.Select(single);
            }

            openNodeContextMenu = true;
        }

        return;
    }

    // The canvas took each id and pin from the document in this frame, so an edit can only be refused for a wire.
    parameterEdits->Finish();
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
            // handled above
        },
    };
    std::visit(handlers, request);
    document->EndStep();
}

void DocumentCanvas::openMenu(const MenuPlace& place)
{
    menuPlace = place;
    menuKinds.clear();
    menuEntries.clear();
    const std::optional<WireEnd> wire = menuWire();

    for (const cc::KindId kind : menuOrder)
    {
        if (!wire.has_value() || FindFittingPin(*document, *wire, kind).has_value())
        {
            const cc::KindOps& ops = document->Kinds().Ops(kind);
            menuKinds.push_back(kind);
            menuEntries.push_back(dd::ui::MenuEntry
            {
                .Name = namesOf(kind).Title,
                .Group = GroupOf(ops),
                .Keywords = KeywordsOf(ops.Name),
            });
        }
    }

    menu.Open();
}

void DocumentCanvas::drawMenu()
{
    if (const std::optional<int32_t> chosen = menu.Draw("##add_node", menuEntries); chosen.has_value())
    {
        insertNode(menuKinds[static_cast<size_t>(*chosen)]);
    }
}

void DocumentCanvas::drawNodeContextMenu()
{
    if (openNodeContextMenu)
    {
        ImGui::OpenPopup("##node_context");
        openNodeContextMenu = false;
    }

    if (!ImGui::BeginPopup("##node_context"))
    {
        return;
    }

    const bool hasSelection = !canvas.Selection().empty();

    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, hasSelection))
    {
        DuplicateSelected();
    }

    if (ImGui::MenuItem("Disconnect wires", nullptr, false, hasSelection))
    {
        disconnectSelected();
    }

    if (ImGui::MenuItem("Reset parameters", nullptr, false, hasSelection))
    {
        resetSelectedParams();
    }

    ImGui::Separator();

    if (ImGui::MenuItem("Delete", "Del", false, hasSelection))
    {
        parameterEdits->Finish();
        document->BeginStep();
        foundation::SmallVector<uint64_t, 16> toRemove;

        for (const uint64_t idValue : canvas.Selection())
        {
            toRemove.push_back(idValue);
        }

        for (const uint64_t idValue : toRemove)
        {
            [[maybe_unused]] const graphdoc::EditResult removed =
                document->RemoveNode(graphdoc::NodeId{ static_cast<uint32_t>(idValue) });
        }

        document->EndStep();
    }

    ImGui::EndPopup();
}

void DocumentCanvas::disconnectSelected()
{
    const std::span<const uint64_t> selected = canvas.Selection();

    if (selected.empty())
    {
        return;
    }

    foundation::SmallVector<graphdoc::Wire, 16> toDisconnect;

    for (const graphdoc::Wire& wire : document->Wires())
    {
        if (std::ranges::contains(selected, wire.From.Value) || std::ranges::contains(selected, wire.To.Value))
        {
            toDisconnect.push_back(wire);
        }
    }

    if (toDisconnect.empty())
    {
        return;
    }

    parameterEdits->Finish();
    document->BeginStep();

    for (const graphdoc::Wire& wire : toDisconnect)
    {
        [[maybe_unused]] const graphdoc::EditResult disconnected = document->Disconnect(wire.To, wire.Slot);
    }

    document->EndStep();
}

void DocumentCanvas::resetSelectedParams()
{
    const std::span<const uint64_t> selected = canvas.Selection();

    if (selected.empty())
    {
        return;
    }

    parameterEdits->Finish();
    document->BeginStep();

    for (const uint64_t idValue : selected)
    {
        const graphdoc::DocumentNode* const node = document->Find(graphdoc::NodeId{ static_cast<uint32_t>(idValue) });

        if (node == nullptr)
        {
            continue;
        }

        cc::ParamsDecode defaults =
            document->Kinds().Ops(node->Kind).DecodeParams("{}", foundation::content::DecodeOptions{});
        [[maybe_unused]] const graphdoc::EditResult reset = document->SetParams(node->Id, std::move(defaults.Params));
    }

    document->EndStep();
}

void DocumentCanvas::insertNode(cc::KindId kind)
{
    const std::optional<WireEnd> wire = menuWire();
    const std::optional<int32_t> pin = wire.has_value() ? FindFittingPin(*document, *wire, kind) : std::nullopt;
    dd::ui::CanvasPoint position = menuPlace.Position;

    if (pin.has_value())
    {
        // the pin goes to the point where the author dropped the wire
        const KindNames& names = namesOf(kind);
        const dd::ui::CanvasNode atOrigin{ .Inputs = names.Inputs, .Outputs = names.Outputs,
                                           .Picture = dd::ui::CanvasPicture{} };
        const dd::ui::PinSide side = wire->IsOutput ? dd::ui::PinSide::Input : dd::ui::PinSide::Output;
        const dd::ui::CanvasPoint offset = dd::ui::PinPosition(atOrigin, side, *pin);
        position = dd::ui::CanvasPoint{ position.X - offset.X, position.Y - offset.Y };
    }

    parameterEdits->Finish();
    const graphdoc::NodeId node =
        InsertNode(*document, kind, { std::round(position.X), std::round(position.Y) }, wire);
    const std::array<uint64_t, 1> selection{ node.Value };
    canvas.Select(selection);
}

std::optional<WireEnd> DocumentCanvas::menuWire() const noexcept
{
    if (!menuPlace.WireFrom.has_value())
    {
        return std::nullopt;
    }

    const dd::ui::PinRef& pin = *menuPlace.WireFrom;

    return WireEnd
    {
        .Node = graphdoc::NodeId{ static_cast<uint32_t>(pin.Node) },
        .IsOutput = pin.Side == dd::ui::PinSide::Output,
        .Index = pin.Index,
    };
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
            .AccentColor = names.AccentColor,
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
    assert(kind.Value >= 1u && kind.Value <= kindNames.size() && "invalid KindId");

    return kindNames[kind.Value - 1u];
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

        return dd::ui::LabelFromName(name);
    }

    std::string_view GroupOf(const cc::KindOps& ops) noexcept
    {
        switch (ops.Slots.size())
        {
        case 0:
            return "Sources";
        case 1:
            return "One input";
        default:
            return "Several inputs";
        }
    }

    uint32_t AccentOf(const cc::KindOps& ops) noexcept
    {
        switch (ops.Slots.size())
        {
        case 0:
            // Sources: muted teal
            return IM_COL32(78, 184, 166, 255);
        case 1:
            // Single-input transforms/filters: warm amber
            return IM_COL32(218, 166, 86, 255);
        default:
            // Multi-input combiners: soft periwinkle
            return IM_COL32(154, 134, 224, 255);
        }
    }

    std::string_view KeywordsOf(std::string_view kind_name) noexcept
    {
        struct Words
        {
            std::string_view Kind;
            std::string_view Text;
        };

        constexpr std::array k_Words
        {
            Words{ "noise.Fbm", "fractal brownian motion perlin simplex value" },
            Words{ "noise.Billow", "fractal perlin simplex value" },
            Words{ "noise.RidgedMulti", "ridge multifractal mountain" },
            Words{ "noise.Swiss", "erosion mountain ridge" },
            Words{ "noise.Jordan", "erosion mountain" },
            Words{ "noise.Cellular", "worley voronoi" },
            Words{ "noise.Constant", "number value" },
            Words{ "noise.ScaleBias", "multiply add offset gain" },
            Words{ "noise.Invert", "negate" },
            Words{ "noise.Exponent", "gamma" },
            Words{ "noise.Curve", "spline remap" },
            Words{ "noise.Terrace", "steps" },
            Words{ "noise.Blend", "lerp mix" },
            Words{ "noise.Select", "mask" },
        };
        const auto found = std::ranges::find(k_Words, kind_name, &Words::Kind);

        return found != k_Words.end() ? found->Text : std::string_view{};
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
