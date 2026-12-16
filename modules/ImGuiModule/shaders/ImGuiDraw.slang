module ImGuiDraw;

// Dear ImGui's draw lists on Loom (imgui_loom). One indexed DrawIndirectCount draws every ImDrawCmd: the draw's
// firstInstance is its command index, so SV_VulkanInstanceID finds the command record. Vertices are pulled from
// Vertices (Loom has no vertex input). The scissor is a discard against the command's pixel rectangle, which the CPU
// computes as the official Vulkan backend computes its scissor, so the same pixels pass. The blend is in the stored
// (encoded) values of an 8-bit UNORM target, as ImGui's anti-aliasing expects.
//
// ImGuiCompositeVS and ImGuiCompositePS draw the UI image over a background color into a frame target, for an app that
// has no composite of its own. The shader does the premultiplied "over" itself and writes every pixel.

// The size of Textures. imgui_loom::k_TextureCount must be the same.
static const uint k_TextureCount = 64u;

// The pixel rectangle: min x, min y, max x, max y, with max excluded
struct DrawCommand
{
    int4 ClipRect;
    uint Texture;
    uint Pad0;
    uint Pad1;
    uint Pad2;
};

// ImDrawVert, 20 bytes: pos.xy and uv.xy as floats, then col as RGBA8 (R in the low byte)
StructuredBuffer<uint> Vertices;
StructuredBuffer<DrawCommand> Commands;
Texture2D<float4> Textures[k_TextureCount];
SamplerState LinearSampler;

struct UiVertexOut
{
    float4 Position : SV_Position;
    float4 Color : COLOR0;
    float2 Uv : TEXCOORD0;
    nointerpolation int4 ClipRect : TEXCOORD1;
    nointerpolation uint Texture : TEXCOORD2;
};

// SV_VulkanVertexID and SV_VulkanInstanceID include the draw's vertexOffset and firstInstance; Slang lowers SV_VertexID
// and SV_InstanceID without them (the HLSL meaning).
// position * scale + translate is clip space. The host sets them for Loom's y-up viewport (imgui_loom::Renderer::Update)
[shader("vertex")]
UiVertexOut ImGuiVS(uint vertexId : SV_VulkanVertexID, uint commandIndex : SV_VulkanInstanceID, uniform float2 scale,
                    uniform float2 translate)
{
    const uint base = vertexId * 5u;
    const float2 position = float2(asfloat(Vertices[base]), asfloat(Vertices[base + 1u]));
    const float2 uv = float2(asfloat(Vertices[base + 2u]), asfloat(Vertices[base + 3u]));
    const uint packed = Vertices[base + 4u];
    const DrawCommand command = Commands[commandIndex];

    UiVertexOut result;
    result.Position = float4(position * scale + translate, 0.0f, 1.0f);
    result.Color = float4(float(packed & 0xFFu), float((packed >> 8u) & 0xFFu), float((packed >> 16u) & 0xFFu),
                          float(packed >> 24u)) / 255.0f;
    result.Uv = uv;
    result.ClipRect = command.ClipRect;
    result.Texture = command.Texture;
    return result;
}

[shader("fragment")]
float4 ImGuiPS(UiVertexOut input) : SV_Target0
{
    const int2 pixel = int2(floor(input.Position.xy));

    if (any(pixel < input.ClipRect.xy) || any(pixel >= input.ClipRect.zw))
    {
        discard;
    }

    // one draw reads one texture, so the index is uniform in each draw of the indirect batch
    return input.Color * Textures[input.Texture].Sample(LinearSampler, input.Uv);
}

// One triangle over the whole target, from SV_VertexID
[shader("vertex")]
float4 ImGuiCompositeVS(uint vertexId : SV_VertexID) : SV_Position
{
    const float2 corner = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u));
    return float4(corner * 2.0f - 1.0f, 0.0f, 1.0f);
}

// The UI image holds premultiplied color: its draws blended over transparent black. It may be larger than the render
// extent (a resize that has not settled); its top-left part is the UI.
Texture2D<float4> UiImage;

[shader("fragment")]
float4 ImGuiCompositePS(float4 position : SV_Position, uniform float4 background) : SV_Target0
{
    const float4 ui = UiImage.Load(int3(int2(position.xy), 0));
    return ui + background * (1.0f - ui.a);
}
