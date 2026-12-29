#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_INSPECTOR_PANEL_HPP
#define DIAMOND_DOGS_NOISE_LAB_INSPECTOR_PANEL_HPP
#include "ContentTypes.hpp"
#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "ParamsBox.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace dd::ui
{
    struct CanvasNode;
}

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

class ParameterEdits;

/** The values of the selected node, or of the graph when nothing is selected. */
class InspectorPanel
{
public:
    // Both must outlive this object. The settings of the document are the defaults of the graph's rows.
    InspectorPanel(graphdoc::GraphDocument& document, ParameterEdits& edits);

    InspectorPanel(const InspectorPanel&) = delete;
    InspectorPanel& operator=(const InspectorPanel&) = delete;

    /** Draws into the current ImGui window, and makes the edits. shown is the selected node as the canvas shows it, or
     * null before the canvas has drawn it. */
    void Draw(std::span<const uint64_t> selection, const dd::ui::CanvasNode* shown);

private:
    void drawNode(uint64_t node, const dd::ui::CanvasNode* shown);
    void drawSettings();

    graphdoc::GraphDocument* document{ nullptr };
    ParameterEdits* edits{ nullptr };
    // Dense table indexed by kind.Value - 1 (KindIds are sequential 1..Count).
    std::vector<cc::ParamsBox> defaults;
    cc::ParamsBox defaultSettings;
    dd::ui::WidgetRegistry widgets;
    dd::ui::Inspector inspector;
    dd::ui::ProposalBuffer proposals;
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_INSPECTOR_PANEL_HPP
