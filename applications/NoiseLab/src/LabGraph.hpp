#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_LAB_GRAPH_HPP
#define DIAMOND_DOGS_NOISE_LAB_LAB_GRAPH_HPP
#include "DisplayTarget.hpp"
#include "LoomKeys.hpp"
#include "NoiseLab.host.hpp"
#include "ResourceTypes.hpp"
#include <array>
#include <cstdint>

class ResourceContext;

namespace loom
{
    class Graph;
    class GraphBuilder;
}

// The render graph of the app: the previews, then the UI into its own image, then ColorPipe's composite onto the screen.
namespace noise_lab
{

inline constexpr loom::FrameTargetKey k_Screen{ "NoiseLab.Screen" };
inline constexpr loom::PassKey k_PreviewPass{ "NoiseLab.Preview" };
inline constexpr loom::PassKey k_UiPass{ "NoiseLab.Ui" };
inline constexpr int32_t k_LabAppImageCount{ 1 };
inline constexpr loom::ResourceKey<loom::Image> k_PreviewAtlas{ "NoiseLab.PreviewAtlas" };
inline constexpr std::array<loom::ResourceKey<loom::Image>, 8> k_PreviewSources
{
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource0" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource1" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource2" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource3" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource4" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource5" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource6" },
    loom::ResourceKey<loom::Image>{ "NoiseLab.PreviewSource7" },
};

inline constexpr uint32_t k_NoPreviewTile{ 0xFFFFFFFFu };

// FieldPreview.slang's constants. Low is black and High is white.
struct PreviewParams
{
    std::array<uint32_t, 8> Tiles{};
    uint32_t TilesPerRow{ 1 };
    float Low{ -1.0f };
    float High{ 1.0f };
};

inline constexpr loom::ParamsKey<PreviewParams> k_PreviewParams{ "NoiseLab.PreviewParams" };

// The images and the buffer that the composite reads and that this app has no use for: a scene, bloom, an exposure.
struct CompositeInputs
{
    GraphicsResource Scene;
    GraphicsResource Bloom;
    GraphicsResource Exposure;
};

void DeclareLabGraph(loom::GraphBuilder& graph, color::DisplayEncoding encoding);
/** Supplies the inputs of the composite, and sets the brightness of the display. */
void SupplyComposite(loom::Graph& graph, ResourceContext& resources, const color::DisplayTarget& display);
// Read these from the graph before it goes, and destroy them after it.
[[nodiscard]] CompositeInputs CompositeInputsOf(const loom::Graph& graph) noexcept;
void DestroyCompositeInputs(ResourceContext& resources, const CompositeInputs& inputs);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_LAB_GRAPH_HPP
