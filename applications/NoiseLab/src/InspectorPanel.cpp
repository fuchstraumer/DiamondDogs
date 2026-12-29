#include "InspectorPanel.hpp"
#include "CanvasGeometry.hpp"
#include "ContentTypes.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "Inspector.hpp"
#include "KindRegistry.hpp"
#include "ParameterEdits.hpp"
#include "UiControls.hpp"
#include "content/JsonDecode.hpp"
#include "reflect/TypeInfo.hpp"
#include <cstdint>
#include <imgui.h>
#include <format>
#include <span>
#include <utility>

namespace noise_lab
{

InspectorPanel::InspectorPanel(graphdoc::GraphDocument& document, ParameterEdits& edits) :
    document{ &document },
    edits{ &edits },
    defaultSettings{ document.Settings() },
    inspector{ widgets }
{
    widgets.RegisterBuiltins();
    const cc::KindRegistry& kinds = document.Kinds();
    defaults.reserve(kinds.Count());

    for (uint32_t value = 1; value <= kinds.Count(); ++value)
    {
        const cc::KindId kind{ value };
        cc::ParamsDecode decoded = kinds.Ops(kind).DecodeParams("{}", foundation::content::DecodeOptions{});
        defaults.push_back(std::move(decoded.Params));
    }
}

void InspectorPanel::Draw(std::span<const uint64_t> selection, const dd::ui::CanvasNode* shown)
{
    proposals.Clear();
    ImGui::BeginGroup();

    if (selection.empty())
    {
        drawSettings();
    }
    else if (selection.size() == 1)
    {
        drawNode(selection.front(), shown);
    }
    else
    {
        dd::ui::DrawPanelTitle(std::format("{} nodes", selection.size()));
        dd::ui::DrawNote("Select one node to change its values.");
    }

    ImGui::EndGroup();
    // a group is active while one of its items is
    edits->Apply(proposals.Proposals(), ImGui::IsItemActive());
}

void InspectorPanel::drawNode(uint64_t node, const dd::ui::CanvasNode* shown)
{
    const graphdoc::DocumentNode* const found = document->Find(graphdoc::NodeId{ static_cast<uint32_t>(node) });

    // undo can remove a node before the canvas takes it out of its selection
    if (found == nullptr || shown == nullptr)
    {
        return;
    }

    dd::ui::DrawPanelTitle(shown->Title);

    if (!shown->Message.empty())
    {
        if (shown->State == dd::ui::CanvasNodeState::Failed)
        {
            dd::ui::DrawWarning(shown->Message);
        }
        else
        {
            dd::ui::DrawNote(shown->Message);
        }
    }

    const foundation::reflect::TypeInfo& type = found->Params.Type();

    if (type.Fields.empty())
    {
        dd::ui::DrawNote("This node has no values.");

        return;
    }

    inspector.DrawErased(node, "", type, found->Params.Data(), defaults[found->Kind.Value - 1u].Data(), proposals,
                         dd::ui::k_NoDecorator);
}

void InspectorPanel::drawSettings()
{
    dd::ui::DrawPanelTitle("Graph");
    dd::ui::DrawNote("The area that every source covers.");
    const cc::ParamsBox& settings = document->Settings();
    inspector.DrawErased(ParameterEdits::k_SettingsTarget, "", settings.Type(), settings.Data(), defaultSettings.Data(),
                         proposals, dd::ui::k_NoDecorator);
}

}
