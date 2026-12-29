#include "ImGuiLoomRenderer.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "imgui.h"
#include "vulkan/vulkan_core.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace imgui_loom
{

namespace
{

    // ImGuiDraw.slang's ImGuiVS constants
    struct UiParams
    {
        std::array<float, 2> Scale;
        std::array<float, 2> Translate;
    };

    // ImGuiDraw.slang's ImGuiCompositePS constants
    struct CompositeParams
    {
        std::array<float, 4> Background;
    };

    // ImGuiDraw.slang's DrawCommand
    struct DrawCommand
    {
        std::array<int32_t, 4> ClipRect;
        uint32_t Texture;
        std::array<uint32_t, 3> Pad;
    };

    // VkDrawIndexedIndirectCommand, which DrawIndirectCount packs tightly
    struct IndexedDraw
    {
        uint32_t IndexCount;
        uint32_t InstanceCount;
        uint32_t FirstIndex;
        int32_t VertexOffset;
        uint32_t FirstInstance;
    };

    static_assert(sizeof(DrawCommand) == 32u, "ImGuiDraw.slang reads 32-byte commands");
    static_assert(sizeof(IndexedDraw) == 20u, "an indexed indirect draw is 20 bytes");
    static_assert(sizeof(ImDrawVert) == 20u, "ImGuiDraw.slang pulls 20-byte ImDrawVert");
    static_assert(sizeof(ImDrawIdx) == 2u, "the index buffer is UInt16");

    // The buffers of a set, in BufferSet order
    enum SetBuffer : int32_t
    {
        Vertices = 0,
        Indices = 1,
        Commands = 2,
        Draws = 3
    };

    // Draws holds the count at byte 0 and the draws from byte 16
    constexpr int64_t k_DrawsOffset = 16;
    constexpr int64_t k_CommandBytes = int64_t{ k_MaxDraws } * int64_t{ sizeof(DrawCommand) };
    constexpr int64_t k_DrawBytes = k_DrawsOffset + int64_t{ k_MaxDraws } * int64_t{ sizeof(IndexedDraw) };
    // the first sets: the demo window needs about a tenth of this
    constexpr int64_t k_FirstVertexBytes = int64_t{ 65536 } * int64_t{ sizeof(ImDrawVert) };
    constexpr int64_t k_FirstIndexBytes = int64_t{ 131072 } * int64_t{ sizeof(ImDrawIdx) };

    constexpr loom::ResourceKey<loom::Buffer> k_VerticesKey{ "ImGui.Vertices" };
    constexpr loom::ResourceKey<loom::Buffer> k_IndicesKey{ "ImGui.Indices" };
    constexpr loom::ResourceKey<loom::Buffer> k_CommandsKey{ "ImGui.Commands" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawsKey{ "ImGui.Draws" };
    constexpr loom::ResourceKey<loom::Image> k_FillerKey{ "ImGui.Filler" };
    constexpr loom::ResourceKey<loom::Sampler> k_LinearKey{ "ImGui.Linear" };
    constexpr loom::ParamsKey<UiParams> k_ParamsKey{ "ImGui.Params" };
    constexpr loom::ParamsKey<CompositeParams> k_CompositeParamsKey{ "ImGui.CompositeParams" };

    constexpr std::array<loom::ResourceKey<loom::Buffer>, 4> k_SetKeys{ k_VerticesKey, k_IndicesKey, k_CommandsKey, k_DrawsKey };

    // ResourceKey takes its name at compile time, so the 64 names are built at compile time: "ImGui.Texture.00" to 63
    constexpr std::string_view k_TexturePrefix = "ImGui.Texture.";
    constexpr size_t k_TextureNameLength = k_TexturePrefix.size() + 2u;

    constexpr std::array<std::array<char, k_TextureNameLength>, k_TextureCount> k_TextureNames = []
    {
        std::array<std::array<char, k_TextureNameLength>, k_TextureCount> result{};

        for (int32_t index = 0; index < k_TextureCount; ++index)
        {
            std::ranges::copy(k_TexturePrefix, result[index].begin());
            result[index][k_TexturePrefix.size()] = static_cast<char>('0' + index / 10);
            result[index][k_TexturePrefix.size() + 1u] = static_cast<char>('0' + index % 10);
        }

        return result;
    }();

    template<size_t... Index>
    constexpr std::array<loom::ResourceKey<loom::Image>, k_TextureCount> MakeTextureKeys(std::index_sequence<Index...>)
    {
        return { loom::ResourceKey<loom::Image>{ std::string_view{ k_TextureNames[Index].data(), k_TextureNameLength } }... };
    }

    constexpr std::array<loom::ResourceKey<loom::Image>, k_TextureCount> k_TextureKeys = MakeTextureKeys(std::make_index_sequence<k_TextureCount>{});

    const std::array<loom::ResourceKey<loom::Image>, k_TextureCount>& TextureKeys()
    {
        return k_TextureKeys;
    }

    // The ImGui texture format RGBA32 is four UNORM bytes, R first
    ImageFormat Rgba8Unorm()
    {
        return ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
    }

    ImageCreateInfo TextureCreateInfo(int32_t width, int32_t height, std::string_view name)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = ImageType::Type2D;
        info.Format = Rgba8Unorm();
        info.Usage = ImageUsageBits::FragmentShaderSRV | ImageUsageBits::TransferDestination;
        info.Width = static_cast<uint32_t>(width);
        info.Height = static_cast<uint32_t>(height);
        info.Depth = 1u;
        info.ViewInfo = ImageViewCreateInfo{};
        info.ViewInfo->ViewType = ImageViewType::Type2D;
        info.ViewInfo->Range.AspectMask = ImageAspectFlags::Color;
        info.Name = name;
        return info;
    }

    // The scissor of the official Vulkan backend, as a pixel rectangle. Empty (max <= min) when the command draws
    // nothing.
    std::array<int32_t, 4> ClipRectOf(const ImDrawCmd& command, const ImDrawData& draw_data)
    {
        const ImVec2 offset = draw_data.DisplayPos;
        const ImVec2 scale = draw_data.FramebufferScale;
        const float width = draw_data.DisplaySize.x * scale.x;
        const float height = draw_data.DisplaySize.y * scale.y;
        const float minX = std::max((command.ClipRect.x - offset.x) * scale.x, 0.0f);
        const float minY = std::max((command.ClipRect.y - offset.y) * scale.y, 0.0f);
        const float maxX = std::min((command.ClipRect.z - offset.x) * scale.x, width);
        const float maxY = std::min((command.ClipRect.w - offset.y) * scale.y, height);

        if (maxX <= minX || maxY <= minY)
        {
            return { 0, 0, 0, 0 };
        }

        // the official backend truncates the offset and the extent, so the max is offset + truncated extent
        const int32_t x = static_cast<int32_t>(minX);
        const int32_t y = static_cast<int32_t>(minY);
        return { x, y, x + static_cast<int32_t>(maxX - minX), y + static_cast<int32_t>(maxY - minY) };
    }

}

ImTextureID ToImTextureID(UiTextureHandle handle) noexcept
{
    return static_cast<ImTextureID>(handle.Index + 1);
}

UiTextureHandle ToUiTextureHandle(ImTextureID texture_id) noexcept
{
    return UiTextureHandle{ .Index = static_cast<int32_t>(texture_id) - 1 };
}

UiTextureHandle AppTexture(int32_t app_image) noexcept
{
    assert(app_image >= 0 && app_image < k_TextureCount && "the texture array has no such slot");

    return UiTextureHandle{ .Index = k_TextureCount - 1 - app_image };
}

loom::ResourceKey<loom::Image> TextureKey(int32_t index) noexcept
{
    return TextureKeys()[index];
}

void AddDrawPass(loom::GraphBuilder& graph, const DrawPassInfo& info)
{
    graph.Import(loom::BufferImportDeclaration{ .Key = k_VerticesKey, .ByteSize = int64_t{ sizeof(ImDrawVert) } });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_IndicesKey, .ByteSize = int64_t{ sizeof(ImDrawIdx) } });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_CommandsKey, .ByteSize = k_CommandBytes });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_DrawsKey, .ByteSize = k_DrawBytes });
    graph.Import(loom::ImportDeclaration{ .Key = k_FillerKey,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1) });

    std::array<loom::ResourceKey<loom::Image>, k_TextureCount> elements = TextureKeys();
    const int32_t ownTextureCount = k_TextureCount - static_cast<int32_t>(info.AppImages.size());
    assert(ownTextureCount > 0 && "ImGui needs a slot for its fonts");

    for (int32_t index = 0; index < static_cast<int32_t>(info.AppImages.size()); ++index)
    {
        elements[AppTexture(index).Index] = info.AppImages[index];
    }

    for (const loom::ResourceKey<loom::Image>& key : std::span{ elements }.first(static_cast<size_t>(ownTextureCount)))
    {
        graph.Import(loom::ImportDeclaration{ .Key = key,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1) });
    }

    // the official backend's sampler
    SamplerCreateInfo linear{};
    linear.MagFilter = ImageFilteringMode::Linear;
    linear.MinFilter = ImageFilteringMode::Linear;
    linear.MipFilter = ImageFilteringMode::Linear;
    linear.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.MinLod = -1000.0f;
    linear.MaxLod = 1000.0f;
    linear.Name = "ImGui.Linear";
    graph.Declare(loom::SamplerDeclaration{ .Key = k_LinearKey, .CreateInfo = linear });

    const auto draw = [&info, &elements](loom::DrawBuilder& pass)
    {
        pass.Shaders(k_ShaderModule, "ImGuiVS", "ImGuiPS");
        pass.Bind("Vertices", k_VerticesKey);
        pass.Bind("Commands", k_CommandsKey);
        pass.BindArray("Textures", elements, k_FillerKey);
        pass.Bind("LinearSampler", k_LinearKey);
        pass.Params(k_ParamsKey);
        pass.Color(0, info.Target, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                   loom::BlendMode::AlphaBlend);
        pass.IndexBuffer(k_IndicesKey, loom::IndexType::UInt16);
        pass.DrawIndirectCount(k_DrawsKey, k_DrawsOffset, k_DrawsKey, 0, k_MaxDraws);
    };

    graph.AddDraw(info.Pass, info.Policy, loom::QueueAffinity::Graphics, draw);
}

void AddCompositePass(loom::GraphBuilder& graph, const CompositePassInfo& info)
{
    const auto composite = [&info](loom::DrawBuilder& pass)
    {
        pass.Shaders(k_ShaderModule, "ImGuiCompositeVS", "ImGuiCompositePS");
        pass.Bind("UiImage", info.Ui);
        pass.Params(k_CompositeParamsKey);
        // the shader blends, so the target is only written: Loom counts a blended attachment as a read
        pass.Color(0, info.Screen, loom::ColorLoad::DontCare(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
        pass.Draw(3, 1, 0, 0);
    };

    graph.AddDraw(info.Pass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, composite);
}

void SetCompositeBackground(loom::Graph& graph, const std::array<float, 4>& background)
{
    graph.Set(k_CompositeParamsKey, CompositeParams{ .Background = background });
}

Renderer::Renderer(ResourceContext& resources, const rhi::Device& device, loom::PassKey pass) :
    Renderer{ resources, device, pass, 0 }
{
}

Renderer::Renderer(ResourceContext& resources, const rhi::Device& device, loom::PassKey pass, int32_t app_image_count) :
    resources{ resources },
    device{ device },
    pass{ pass },
    ownTextureCount{ k_TextureCount - app_image_count }
{
    assert(app_image_count >= 0 && app_image_count < k_TextureCount && "ImGui needs a slot for its fonts");
    ImGuiIO& io = ImGui::GetIO();
    assert(io.BackendRendererUserData == nullptr && "one renderer backend per ImGui context");
    io.BackendRendererUserData = this;
    io.BackendRendererName = "imgui_loom";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasViewports;

    // The draw has one render state and one sampler, so these two do nothing; any other callback asserts in Update
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    platform.DrawCallback_ResetRenderState = [](const ImDrawList*, const ImDrawCmd*) {};
    platform.DrawCallback_SetSamplerLinear = [](const ImDrawList*, const ImDrawCmd*) {};

    for (BufferSet& set : sets)
    {
        createSet(set, k_FirstVertexBytes, k_FirstIndexBytes);
    }
}

Renderer::~Renderer()
{
    // ImGui's shutdown protocol: every texture the backend made is destroyed
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures)
    {
        if (texture->RefCount == 1)
        {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }

    for (TextureSlot& slot : textures)
    {
        if (slot.Image)
        {
            retired.push_back(resources.DestroyResource(slot.Image));
        }
    }

    if (filler)
    {
        retired.push_back(resources.DestroyResource(filler));
    }

    // the GPU is idle, so the sets need no wait of their own
    for (BufferSet& set : sets)
    {
        set.FreeAfter = rhi::GpuWait{};
        retireSet(set);
    }

    // No wait here: a destroy also waits for the pending value that the graph last gave ResourceContext::Tick, and no
    // submit signals that value after the last frame. The context frees them, at the latest when it shuts down.
    retired.clear();

    ImGuiIO& io = ImGui::GetIO();
    io.BackendRendererUserData = nullptr;
    io.BackendRendererName = nullptr;
    io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    platform.DrawCallback_ResetRenderState = nullptr;
    platform.DrawCallback_SetSamplerLinear = nullptr;
}

void Renderer::Attach(loom::Graph& graph)
{
    passIndex = graph.Compiled().PassIndexOf(pass);
    assert(passIndex >= 0 && "the draw pass is not in the graph");
    [[maybe_unused]] const auto isImported = [&graph](int32_t index)
    {
        return graph.Compiled().ResourceIndexOf(TextureKey(index).ToRef()) >= 0;
    };
    assert(isImported(ownTextureCount - 1) && (ownTextureCount == k_TextureCount || !isImported(ownTextureCount)) &&
           "the constructor and DrawPassInfo::AppImages must have the same count");

    // transparent black, so a free slot draws nothing
    const std::array<std::byte, 4> clear{};
    const RhiImageResourceData piece{ .Data = clear, .Width = 1, .Height = 1, .NumMips = 1, .Depth = 1 };
    graph.Supply(k_FillerKey, resources.CreateImage(TextureCreateInfo(1, 1, "ImGui.Filler"), std::span{ &piece, 1u },
                                                    ImageUsageBits::FragmentShaderSRV),
                 ImageUsageBits::FragmentShaderSRV);
}

bool Renderer::ReadyForFrame(const loom::Graph& graph)
{
    pruneRetired();

    if (!filler)
    {
        filler = graph.ImageOf(k_FillerKey);
    }

    return filler && !awaitingRun && !triggerWanted && setReady(sets[nextSet]);
}

bool Renderer::Update(loom::Graph& graph, ImDrawData& draw_data)
{
    // textures first: a dropped frame still honors ImGui's requests, which it does not repeat
    processTextures(graph, draw_data);

    BufferSet& set = sets[nextSet];
    const int64_t vertexBytes = int64_t{ draw_data.TotalVtxCount } * int64_t{ sizeof(ImDrawVert) };
    const int64_t indexBytes = int64_t{ draw_data.TotalIdxCount } * int64_t{ sizeof(ImDrawIdx) };

    if (vertexBytes > set.Bytes[Vertices] || indexBytes > set.Bytes[Indices])
    {
        // the set is free (ReadyForFrame), so it can go now
        retireSet(set);
        createSet(set, std::max(set.Bytes[Vertices], vertexBytes + vertexBytes / 2),
                  std::max(set.Bytes[Indices], indexBytes + indexBytes / 2));
        ++counts.SetGrowths;
        return false;
    }

    std::byte* vertices = static_cast<std::byte*>(set.Maps[Vertices].Get());
    std::byte* indices = static_cast<std::byte*>(set.Maps[Indices].Get());
    DrawCommand* commands = static_cast<DrawCommand*>(set.Maps[Commands].Get());
    std::byte* draws = static_cast<std::byte*>(set.Maps[Draws].Get());
    uint32_t drawCount = 0u;
    int32_t globalVertex = 0;
    int32_t globalIndex = 0;
    frameTextures.clear();

    for (const ImDrawList* list : draw_data.CmdLists)
    {
        std::memcpy(vertices + int64_t{ globalVertex } * int64_t{ sizeof(ImDrawVert) }, list->VtxBuffer.Data,
                    static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert));
        std::memcpy(indices + int64_t{ globalIndex } * int64_t{ sizeof(ImDrawIdx) }, list->IdxBuffer.Data,
                    static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx));

        for (const ImDrawCmd& command : list->CmdBuffer)
        {
            if (command.UserCallback != nullptr)
            {
                const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
                assert((command.UserCallback == platform.DrawCallback_ResetRenderState ||
                        command.UserCallback == platform.DrawCallback_SetSamplerLinear) &&
                       "imgui_loom draws with one render state: a user callback cannot record");
                continue;
            }

            const std::array<int32_t, 4> clip = ClipRectOf(command, draw_data);

            if (command.ElemCount == 0u || clip[2] <= clip[0] || clip[3] <= clip[1])
            {
                continue;
            }

            if (std::cmp_greater_equal(drawCount, k_MaxDraws))
            {
                if (!droppedDrawsReported)
                {
                    std::cerr << std::format("imgui_loom: a frame has more than {} draws; the rest are not drawn\n", k_MaxDraws);
                    droppedDrawsReported = true;
                }

                continue;
            }

            const UiTextureHandle texture = ToUiTextureHandle(command.GetTexID());
            assert(texture.Index >= 0 && texture.Index < k_TextureCount && "a texture that imgui_loom did not make");

            // the graph itself orders the images of the application, so the draw does not wait for one
            if (texture.Index < ownTextureCount && !std::ranges::contains(frameTextures, texture.Index))
            {
                frameTextures.push_back(texture.Index);
            }

            commands[drawCount] = DrawCommand{ .ClipRect = clip, .Texture = static_cast<uint32_t>(texture.Index), .Pad = {} };
            const IndexedDraw indexed
            {
                .IndexCount = command.ElemCount,
                .InstanceCount = 1u,
                .FirstIndex = static_cast<uint32_t>(globalIndex) + command.IdxOffset,
                .VertexOffset = globalVertex + static_cast<int32_t>(command.VtxOffset),
                .FirstInstance = drawCount,
            };
            std::memcpy(draws + k_DrawsOffset + int64_t{ drawCount } * int64_t{ sizeof(IndexedDraw) }, &indexed, sizeof(indexed));
            ++drawCount;
        }

        globalVertex += list->VtxBuffer.Size;
        globalIndex += list->IdxBuffer.Size;
    }

    std::memcpy(draws, &drawCount, sizeof(drawCount));

    // the old set's last reader is the last submit: it is free once the GPU passes that
    if (currentSet >= 0)
    {
        sets[currentSet].FreeAfter = graph.LastSubmit();
    }

    for (int32_t buffer = 0; buffer < 4; ++buffer)
    {
        graph.Supply(k_SetKeys[buffer], resources.ReferenceResource(set.Buffers[buffer].Get()));
    }

    // Loom's viewport has y up (a negative height), and ImGui's y goes down: the top row maps to +1
    const float scaleX = 2.0f / draw_data.DisplaySize.x;
    const float scaleY = -2.0f / draw_data.DisplaySize.y;
    graph.Set(k_ParamsKey, UiParams
    {
        .Scale = { scaleX, scaleY },
        .Translate = { -1.0f - draw_data.DisplayPos.x * scaleX, 1.0f - draw_data.DisplayPos.y * scaleY },
    });

    // the set is in use until another set replaces it
    set.FreeAfter = rhi::GpuWait{};
    currentSet = nextSet;
    nextSet = (nextSet + 1) % k_BufferSets;
    triggerWanted = true;
    return true;
}

void Renderer::BeforeTick(loom::Graph& graph)
{
    bool texturesReady = true;

    for (int32_t index = 0; index < k_TextureCount; ++index)
    {
        TextureSlot& slot = textures[index];

        if (slot.Used && !slot.Image)
        {
            slot.Image = graph.ImageOf(TextureKeys()[index]);
        }

        // Loom drops a wait on a ticket that the transfer queue does not have yet, so a ticket alone is not enough: the
        // draw would race with the upload.
        const rhi::FutureState state = slot.Update.State();
        const bool isSubmitted = state == rhi::FutureState::Complete ||
                                 (state == rhi::FutureState::Created && slot.Update.Completion().Submitted);

        if (slot.UpdatePending && isSubmitted)
        {
            graph.Supply(TextureKeys()[index], resources.ReferenceResource(slot.Image), ImageUsageBits::FragmentShaderSRV,
                         slot.Update.Completion());
            slot.UpdatePending = false;
        }
        else if (slot.UpdatePending && state == rhi::FutureState::Failed)
        {
            std::cerr << std::format("imgui_loom: an update of texture {} failed: {}\n", index,
                                     rhi::ToString(slot.Update.Error()));
            slot.UpdatePending = false;
        }

    }

    if (!triggerWanted)
    {
        return;
    }

    // an element that does not exist would take the filler's view: the text would vanish for a frame
    for (const int32_t index : frameTextures)
    {
        texturesReady = texturesReady && !textures[index].UpdatePending && graph.ImageOf(TextureKeys()[index]);
    }

    if (texturesReady && graph.Trigger(pass))
    {
        triggerWanted = false;
        awaitingRun = true;
    }

}

void Renderer::AfterTick(const loom::Graph& graph)
{
    if (awaitingRun && std::ranges::contains(graph.LastPlan().Runs, passIndex))
    {
        awaitingRun = false;
    }

}

const TextureCounts& Renderer::Counts() const noexcept
{
    return counts;
}

void Renderer::processTextures(loom::Graph& graph, ImDrawData& draw_data)
{
    if (draw_data.Textures == nullptr)
    {
        return;
    }

    for (ImTextureData* texture : *draw_data.Textures)
    {
        switch (texture->Status)
        {
        case ImTextureStatus_WantCreate:
            createTexture(graph, *texture);
            break;
        case ImTextureStatus_WantUpdates:
            updateTexture(graph, *texture);
            break;
        case ImTextureStatus_WantDestroy:
            destroyTexture(graph, *texture);
            break;
        case ImTextureStatus_OK:
            [[fallthrough]];
        case ImTextureStatus_Destroyed:
            break;
        }
    }
}

void Renderer::createTexture(loom::Graph& graph, ImTextureData& texture)
{
    assert(texture.Format == ImTextureFormat_RGBA32 && "imgui_loom takes RGBA32 textures only");
    const std::span<TextureSlot> ownTextures = std::span{ textures }.first(static_cast<size_t>(ownTextureCount));
    const auto free = std::ranges::find_if(ownTextures, [](const TextureSlot& slot) { return !slot.Used; });

    if (free == ownTextures.end())
    {
        // the request stays: ImGui asks again next frame
        std::cerr << std::format("imgui_loom: all {} texture slots are in use\n", ownTextureCount);
        return;
    }

    const int32_t index = static_cast<int32_t>(free - ownTextures.begin());
    const std::string name = std::format("ImGui.Texture.{}", index);
    const RhiImageResourceData piece
    {
        .Data = std::span{ static_cast<const std::byte*>(texture.GetPixels()),
                           static_cast<size_t>(texture.GetSizeInBytes()) },
        .Width = texture.Width,
        .Height = texture.Height,
        .NumMips = 1,
        .Depth = 1,
    };

    // Loom waits for the upload's ticket before the first submit that reads the image
    graph.Supply(TextureKeys()[index], resources.CreateImage(TextureCreateInfo(texture.Width, texture.Height, name),
                                                             std::span{ &piece, 1u }, ImageUsageBits::FragmentShaderSRV),
                 ImageUsageBits::FragmentShaderSRV);
    *free = TextureSlot{ .Used = true };
    ++counts.Creates;
    texture.SetTexID(ToImTextureID(UiTextureHandle{ .Index = index }));
    texture.SetStatus(ImTextureStatus_OK);
}

void Renderer::updateTexture(loom::Graph& graph, ImTextureData& texture)
{
    const UiTextureHandle handle = ToUiTextureHandle(texture.GetTexID());
    TextureSlot& slot = textures[handle.Index];

    // still in creation, or the last update has no ticket yet: ImGui keeps the rectangles, and asks again next frame
    if (!slot.Image || slot.UpdatePending)
    {
        return;
    }

    // each rectangle as tightly packed rows; the context copies the pieces before the call returns
    size_t bytes = 0u;

    for (const ImTextureRect& rect : texture.Updates)
    {
        bytes += size_t{ rect.w } * size_t{ rect.h } * size_t{ 4u };
    }

    scratch.resize(bytes);
    std::vector<RhiImageResourceData> pieces;
    pieces.reserve(static_cast<size_t>(texture.Updates.Size));
    size_t offset = 0u;

    for (const ImTextureRect& rect : texture.Updates)
    {
        const size_t rowBytes = size_t{ rect.w } * size_t{ 4u };

        for (int32_t row = 0; row < rect.h; ++row)
        {
            std::memcpy(scratch.data() + offset + static_cast<size_t>(row) * rowBytes, texture.GetPixelsAt(rect.x, rect.y + row), rowBytes);
        }

        pieces.push_back(RhiImageResourceData
        {
            .Data = std::span{ scratch.data() + offset, rowBytes * rect.h },
            .Width = rect.w,
            .Height = rect.h,
            .NumMips = 1,
            .X = rect.x,
            .Y = rect.y,
            .Depth = 1,
        });
        offset += rowBytes * rect.h;
    }

    // The transfer waits for the submits that may still read the image. The draw is not triggered again until the
    // update is supplied, so no submit reads the image while the transfer writes it.
    const rhi::GpuWait last = graph.LastSubmit();
    const rhi::TransferWait wait{ .Semaphore = last.Semaphore, .Value = last.Value };
    const std::span<const rhi::TransferWait> waits = last.Submitted ? std::span{ &wait, 1u } : std::span<const rhi::TransferWait>{};
    slot.Update = resources.SetImageData(slot.Image,
                                         rhi::ImageUsageTransition{ .Before = ImageUsageBits::FragmentShaderSRV,
                                                                    .After = ImageUsageBits::FragmentShaderSRV },
                                         pieces, waits);
    slot.UpdatePending = true;
    ++counts.Updates;
    counts.UpdateRects += texture.Updates.Size;
    texture.SetStatus(ImTextureStatus_OK);
}

void Renderer::destroyTexture(loom::Graph& graph, ImTextureData& texture)
{
    const UiTextureHandle handle = ToUiTextureHandle(texture.GetTexID());
    TextureSlot& slot = textures[handle.Index];

    // still in creation or in an update: ImGui asks again next frame
    if (!slot.Image || slot.UpdatePending || !filler)
    {
        return;
    }

    // the key takes the filler first, so no later submit binds the destroyed image
    graph.Supply(TextureKeys()[handle.Index], resources.ReferenceResource(filler), ImageUsageBits::FragmentShaderSRV);
    const rhi::GpuWait last = graph.LastSubmit();
    retired.push_back(last.Submitted ? resources.DestroyResource(slot.Image, last) : resources.DestroyResource(slot.Image));
    slot = TextureSlot{};
    ++counts.Destroys;
    texture.SetTexID(ImTextureID_Invalid);
    texture.SetStatus(ImTextureStatus_Destroyed);
}

void Renderer::createSet(BufferSet& set, int64_t vertex_bytes, int64_t index_bytes)
{
    constexpr std::array<BufferUsageBits, 4> k_Usages
    {
        BufferUsageBits::VertexShaderSRV,
        BufferUsageBits::IndexInput,
        BufferUsageBits::VertexShaderSRV,
        BufferUsageBits::DrawIndirect,
    };

    constexpr std::array<std::string_view, 4> k_Names{ "ImGui.Vertices", "ImGui.Indices", "ImGui.Commands", "ImGui.Draws" };
    set.Bytes = { vertex_bytes, index_bytes, k_CommandBytes, k_DrawBytes };

    for (int32_t buffer = 0; buffer < 4; ++buffer)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Flags = ResourceCreationFlags::HostWritesLinear;
        info.Usage = k_Usages[buffer];
        info.Size = static_cast<size_t>(set.Bytes[buffer]);
        info.Name = k_Names[buffer];
        set.Buffers[buffer] = resources.CreateBuffer(info, std::span<const RhiBufferResourceData>{});
        set.Maps[buffer] = rhi::ResourceFuture<void*>{};
    }

    set.FreeAfter = rhi::GpuWait{};
}

void Renderer::retireSet(BufferSet& set)
{
    for (int32_t buffer = 0; buffer < 4; ++buffer)
    {
        const rhi::FutureState created = set.Buffers[buffer].State();

        if (created != rhi::FutureState::Created && created != rhi::FutureState::Complete)
        {
            continue;
        }

        const GraphicsResource object = set.Buffers[buffer].Get();
        const rhi::FutureState mapped = set.Maps[buffer].State();

        // VMA asserts on the destroy of a mapped allocation: unmap first, in queue order
        if (mapped == rhi::FutureState::Created || mapped == rhi::FutureState::Complete)
        {
            retired.push_back(resources.UnmapBuffer(object, static_cast<size_t>(set.Bytes[buffer]), 0u));
        }

        const bool waits = set.FreeAfter.Submitted && set.FreeAfter.Value != 0u;
        retired.push_back(waits ? resources.DestroyResource(object, set.FreeAfter) : resources.DestroyResource(object));
        set.Buffers[buffer] = rhi::ResourceFuture<GraphicsResource>{};
        set.Maps[buffer] = rhi::ResourceFuture<void*>{};
    }

}

bool Renderer::setReady(BufferSet& set)
{
    if (!passed(set.FreeAfter))
    {
        return false;
    }

    bool ready = true;

    for (int32_t buffer = 0; buffer < 4; ++buffer)
    {
        const rhi::FutureState created = set.Buffers[buffer].State();
        const bool exists = created == rhi::FutureState::Created || created == rhi::FutureState::Complete;

        // the map needs the object, so it starts once the create is done
        if (exists && set.Maps[buffer].State() == rhi::FutureState::Invalid)
        {
            set.Maps[buffer] = resources.MapBuffer(set.Buffers[buffer].Get(), static_cast<size_t>(set.Bytes[buffer]), 0u);
        }

        const rhi::FutureState mapped = set.Maps[buffer].State();
        ready = ready && (mapped == rhi::FutureState::Created || mapped == rhi::FutureState::Complete);
    }

    return ready;
}

bool Renderer::passed(const rhi::GpuWait& wait) const
{
    if (!wait.Submitted || wait.Value == 0u)
    {
        return true;
    }

    uint64_t counter = 0u;
    const VkResult result = vkGetSemaphoreCounterValue(device.Handle().As<VkDevice>(), wait.Semaphore.As<VkSemaphore>(), &counter);
    return result == VK_SUCCESS && counter >= wait.Value;
}

void Renderer::pruneRetired()
{
    std::erase_if(retired, [](const rhi::OperationFuture& future) { return future.IsDone(); });
}

}
