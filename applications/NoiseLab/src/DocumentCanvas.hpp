#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
#define DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
#include "GraphDocumentTypes.hpp"
#include "NodeCanvas.hpp"
#include "NodeInsert.hpp"
#include "SearchMenu.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cc
{
    class Executor;
}

namespace graphdoc
{
    class GraphDocument;
    class LiveGraph;
}

namespace noise_lab
{

class ParameterEdits;
class PreviewAtlas;

/** Joins a GraphDocument to a NodeCanvas: it describes the document for the canvas, and makes the edits that the canvas
 * asks for. Neither of the two knows the other. It also has the menu that adds nodes. */
class DocumentCanvas final : private dd::ui::CanvasHost
{
public:
    // All must outlive this object. atlas_texture is the ImTextureID of the previews.
    DocumentCanvas(graphdoc::GraphDocument& document, ParameterEdits& parameter_edits, const graphdoc::LiveGraph& live,
                   const cc::Executor& executor, const PreviewAtlas& previews, uint64_t atlas_texture);

    /** Refreshes cached node/wire descriptions from the document. Call before inspecting Shown() in the same frame. */
    void Sync();
    void Draw();
    [[nodiscard]] dd::ui::NodeCanvas& Canvas() noexcept;
    /** The node as the last Draw() showed it, or null. Valid until the next Draw(). */
    [[nodiscard]] const dd::ui::CanvasNode* Shown(uint64_t node) const noexcept;
    /** Opens the menu that adds nodes, for a new node at the top left corner of the view. */
    void OpenMenu();
    /** Duplicates the currently selected nodes (with their parameters) offset slightly, in one undo step. */
    void DuplicateSelected();
    /** True while a node has no final result yet. */
    [[nodiscard]] bool IsWorking() const noexcept;

private:
    // The names of a kind do not change, so they are made once.
    struct KindNames
    {
        std::string Title;
        std::vector<dd::ui::CanvasPin> Inputs;
        std::vector<dd::ui::CanvasPin> Outputs;
        uint32_t AccentColor{ 0u };
    };

    // Where the menu adds the node, and the wire that the author dropped there.
    struct MenuPlace
    {
        dd::ui::CanvasPoint Position;
        std::optional<dd::ui::PinRef> WireFrom;
    };

    [[nodiscard]] std::string RefusalOf(const dd::ui::ConnectRequest& request) const override;
    void Push(dd::ui::CanvasRequest request) override;

    void openMenu(const MenuPlace& place);
    void drawMenu();
    void drawNodeContextMenu();
    void disconnectSelected();
    void resetSelectedParams();
    void insertNode(cc::KindId kind);
    [[nodiscard]] std::optional<WireEnd> menuWire() const noexcept;
    void describe();
    void describeState(graphdoc::NodeId node, dd::ui::CanvasNode& shown, std::string& message) const;
    [[nodiscard]] const KindNames& namesOf(cc::KindId kind) const;
    [[nodiscard]] graphdoc::Wire wireOf(const dd::ui::CanvasWire& wire) const;

    graphdoc::GraphDocument* document{ nullptr };
    ParameterEdits* parameterEdits{ nullptr };
    const graphdoc::LiveGraph* live{ nullptr };
    const cc::Executor* executor{ nullptr };
    const PreviewAtlas* previews{ nullptr };
    uint64_t atlasTexture{ 0u };
    dd::ui::NodeCanvas canvas;
    dd::ui::SearchMenu menu;
    MenuPlace menuPlace;
    // all kinds, by group
    std::vector<cc::KindId> menuOrder;
    // the kinds of the open menu, and their texts
    std::vector<cc::KindId> menuKinds;
    std::vector<dd::ui::MenuEntry> menuEntries;
    // Dense table indexed by kind.Value - 1 (KindIds are sequential 1..Count and immutable after construction).
    std::vector<KindNames> kindNames;
    std::vector<dd::ui::CanvasNode> nodes;
    std::vector<dd::ui::CanvasWire> wires;
    std::vector<std::string> messages;
    bool isSynced{ false };
    bool isWorking{ false };
    bool openNodeContextMenu{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
