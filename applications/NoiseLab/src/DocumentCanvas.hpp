#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
#define DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
#include "GraphDocumentTypes.hpp"
#include "NodeCanvas.hpp"
#include <cstdint>
#include <map>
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

class PreviewAtlas;

/** Joins a GraphDocument to a NodeCanvas: it describes the document for the canvas, and makes the edits that the canvas
 * asks for. Neither of the two knows the other. */
class DocumentCanvas final : private dd::ui::CanvasHost
{
public:
    // All must outlive this object. atlas_texture is the ImTextureID of the previews.
    DocumentCanvas(graphdoc::GraphDocument& document, const graphdoc::LiveGraph& live, const cc::Executor& executor,
                   const PreviewAtlas& previews, uint64_t atlas_texture);

    void Draw();
    [[nodiscard]] dd::ui::NodeCanvas& Canvas() noexcept;
    /** True while a node has no final result yet. */
    [[nodiscard]] bool IsWorking() const noexcept;

private:
    // The names of a kind do not change, so they are made once.
    struct KindNames
    {
        std::string Title;
        std::vector<dd::ui::CanvasPin> Inputs;
        std::vector<dd::ui::CanvasPin> Outputs;
    };

    [[nodiscard]] std::string RefusalOf(const dd::ui::ConnectRequest& request) const override;
    void Push(dd::ui::CanvasRequest request) override;

    void describe();
    void describeState(graphdoc::NodeId node, dd::ui::CanvasNode& shown, std::string& message) const;
    [[nodiscard]] const KindNames& namesOf(cc::KindId kind) const;
    [[nodiscard]] graphdoc::Wire wireOf(const dd::ui::CanvasWire& wire) const;

    graphdoc::GraphDocument* document{ nullptr };
    const graphdoc::LiveGraph* live{ nullptr };
    const cc::Executor* executor{ nullptr };
    const PreviewAtlas* previews{ nullptr };
    uint64_t atlasTexture{ 0u };
    dd::ui::NodeCanvas canvas;
    std::map<cc::KindId, KindNames> kindNames;
    std::vector<dd::ui::CanvasNode> nodes;
    std::vector<dd::ui::CanvasWire> wires;
    std::vector<std::string> messages;
    bool isWorking{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_DOCUMENT_CANVAS_HPP
