#pragma once
#ifndef DIAMOND_DOGS_IMGUI_LOOM_RENDERER_HPP
#define DIAMOND_DOGS_IMGUI_LOOM_RENDERER_HPP
#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include "PassStatements.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "imgui.h"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

class ResourceContext;

namespace loom
{
    class Graph;
    class GraphBuilder;
}

namespace rhi
{
    class Device;
}

// Dear ImGui's renderer backend on Loom (her decision E2). The module README explains the frame, the textures and the
// rules. In short: ImGui's textures are imported images in a Texture2D array (BindArray, with a filler for the free
// slots); the draw lists go into a ring of host-visible buffers that are supplied to the graph; one indexed
// DrawIndirectCount draws every command into an RGBA8 UNORM UI image. The draw waits for each texture upload through
// Loom (Supply), never on the CPU.
namespace imgui_loom
{
    // The size of the texture array. ImGuiDraw.slang's k_TextureCount must be the same.
    inline constexpr int32_t k_TextureCount = 64;
    // The most ImDrawCmd that one frame draws. The indirect buffer holds this many draws.
    inline constexpr int32_t k_MaxDraws = 8192;
    // How many buffer sets the ring holds
    inline constexpr int32_t k_BufferSets = 3;
    // The device feature that the draw needs: each indirect draw finds its command through firstInstance. Without the
    // feature the driver may read firstInstance as 0, and every draw takes the first command's clip rect and texture.
    // Ask for it as a Required device-feature need, with DrawIndirectCount.
    inline constexpr std::string_view k_DrawIndirectFirstInstanceFeature = "VkPhysicalDeviceFeatures.drawIndirectFirstInstance";
    // The module to cook into the graph's bundle: modules/ImGuiModule/shaders/ImGuiDraw.slang
    inline constexpr std::string_view k_ShaderModule = "ImGuiDraw";

    // A slot of the texture array, behind ImTextureID. ImTextureID 0 is ImTextureID_Invalid, so the ID is Index + 1.
    struct UiTextureHandle
    {
        int32_t Index{ -1 };
    };

    [[nodiscard]] ImTextureID ToImTextureID(UiTextureHandle handle) noexcept;
    [[nodiscard]] UiTextureHandle ToUiTextureHandle(ImTextureID texture_id) noexcept;

    // The handle of DrawPassInfo::AppImages[app_image], for ImGui::Image. They take the last slots of the array.
    [[nodiscard]] UiTextureHandle AppTexture(int32_t app_image) noexcept;

    // The keys that the renderer imports. They are fixed, so one graph holds at most one ImGui draw pass.
    [[nodiscard]] loom::ResourceKey<loom::Image> TextureKey(int32_t index) noexcept;

    struct DrawPassInfo
    {
        loom::PassKey Pass;
        // RGBA8 UNORM. The pass clears it to transparent black, then blends each draw over it (AlphaBlend), so it
        // holds premultiplied color.
        loom::ResourceKey<loom::Image> Target;
        // OnTrigger for a UI that ticks slower than the frame; then Target must be Persistent
        loom::RunPolicy Policy;
        // RGBA8 images of the application's own graph that its UI shows. The application declares or imports them, and Loom
        // runs the passes that write one before this pass. An image that does not exist yet draws nothing. Give Renderer
        // the same count.
        std::span<const loom::ResourceKey<loom::Image>> AppImages{};
    };

    // Declares the renderer's imports, its sampler and the draw pass
    void AddDrawPass(loom::GraphBuilder& graph, const DrawPassInfo& info);

    struct CompositePassInfo
    {
        loom::PassKey Pass;
        loom::ResourceKey<loom::Image> Ui;
        loom::FrameTargetKey Screen;
    };

    // A composite for an app with no composite of its own: writes the UI image over a background color into a frame
    // target. SetCompositeBackground gives the color.
    void AddCompositePass(loom::GraphBuilder& graph, const CompositePassInfo& info);
    // The composite's background, in the frame target's stored values. Call it after Realize, before the first Tick.
    void SetCompositeBackground(loom::Graph& graph, const std::array<float, 4>& background);

    // How many texture requests the renderer did, since it was made
    struct TextureCounts
    {
        int32_t Creates{ 0 };
        int32_t Updates{ 0 };
        int32_t UpdateRects{ 0 };
        int32_t Destroys{ 0 };
        // buffer sets made again larger; each one drops that UI frame (Update returns false)
        int32_t SetGrowths{ 0 };
    };

    // Owns ImGui's textures and the buffer ring. Make it after the ImGui context (ImGuiRenderer::Loom) and the graph.
    // Destroy it before the graph and the ImGui context, once the GPU is idle. Use it on one thread.
    class Renderer
    {
    public:
        Renderer(ResourceContext& resources, const rhi::Device& device, loom::PassKey pass);
        Renderer(ResourceContext& resources, const rhi::Device& device, loom::PassKey pass, int32_t app_image_count);
        // Destroys every resource it made, and does not wait for the destroys. The GPU must be idle. The graph must still
        // exist: a texture destroy or a set that grew in the last frames waits on the graph's timeline, and
        // ResourceContext reads that timeline until the destroy is done.
        ~Renderer();
        Renderer(const Renderer&) = delete;
        Renderer& operator=(const Renderer&) = delete;
        Renderer(Renderer&&) = delete;
        Renderer& operator=(Renderer&&) = delete;

        // Once, after Realize: makes the filler and supplies it to the filler key and to every texture key
        void Attach(loom::Graph& graph);
        // True when an ImGui frame may start: the last frame's draw ran and the next buffer set is ready
        [[nodiscard]] bool ReadyForFrame(const loom::Graph& graph);
        // Takes the frame that ImGuiModule::EndFrame returned: the texture requests, then the draw lists into the next
        // buffer set, which it supplies. Returns false when the set was too small: the frame is dropped and the set
        // grows, so wait for ReadyForFrame again. BeforeTick triggers the draw.
        bool Update(loom::Graph& graph, ImDrawData& draw_data);
        // Before each Graph::Tick: supplies each finished texture update, and triggers the draw once every texture
        // that the frame reads exists
        void BeforeTick(loom::Graph& graph);
        // After each Graph::Tick: notes whether the draw ran
        void AfterTick(const loom::Graph& graph);
        [[nodiscard]] const TextureCounts& Counts() const noexcept;

    private:
        struct TextureSlot
        {
            bool Used{ false };
            // the image, once the graph has it; until then the create is in flight
            GraphicsResource Image;
            // a SetImageData in flight: supplied again with its ticket when it has one
            rhi::OperationFuture Update;
            bool UpdatePending{ false };
        };

        struct BufferSet
        {
            std::array<rhi::ResourceFuture<GraphicsResource>, 4> Buffers;
            std::array<rhi::ResourceFuture<void*>, 4> Maps;
            std::array<int64_t, 4> Bytes{};
            // the last submit that may read the set: it is free once the graph timeline passes it
            rhi::GpuWait FreeAfter;
        };

        void processTextures(loom::Graph& graph, ImDrawData& draw_data);
        void createTexture(loom::Graph& graph, ImTextureData& texture);
        void updateTexture(loom::Graph& graph, ImTextureData& texture);
        void destroyTexture(loom::Graph& graph, ImTextureData& texture);
        void createSet(BufferSet& set, int64_t vertex_bytes, int64_t index_bytes);
        void retireSet(BufferSet& set);
        [[nodiscard]] bool setReady(BufferSet& set);
        [[nodiscard]] bool passed(const rhi::GpuWait& wait) const;
        void pruneRetired();

        ResourceContext& resources;
        const rhi::Device& device;
        loom::PassKey pass;
        int32_t passIndex{ -1 };
        // the slots below this are for the textures that ImGui makes
        int32_t ownTextureCount{ k_TextureCount };
        GraphicsResource filler;
        std::array<TextureSlot, k_TextureCount> textures;
        std::array<BufferSet, k_BufferSets> sets;
        int32_t nextSet{ 0 };
        int32_t currentSet{ -1 };
        // the texture slots that the frame in the current set reads
        std::vector<int32_t> frameTextures;
        bool triggerWanted{ false };
        bool awaitingRun{ false };
        bool droppedDrawsReported{ false };
        TextureCounts counts;
        // unmaps and destroys in flight, kept until done
        std::vector<rhi::OperationFuture> retired;
        // CPU scratch for the draw lists and the texture updates
        std::vector<std::byte> scratch;
    };

}

#endif // !DIAMOND_DOGS_IMGUI_LOOM_RENDERER_HPP
