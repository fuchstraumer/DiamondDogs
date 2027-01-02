module LoomTiles;
import LodestoneAttributes;

// Textures that the shader finds in a buffer: each row of 8 texels of the output samples the texture of another tile, so
// one dispatch reads many textures. Only spirv-modern-mutable cooks this module, because a handle in a buffer has no
// bound form.

struct Tile
{
    DescriptorHandle<Texture2D<float4>> Height;
    uint2 Unused;
};

[format("rgba32f")]
WTexture2D<float4> Painted;

StructuredBuffer<Tile> Tiles;
SamplerState PointSampler;
RWStructuredBuffer<float4> TileOut;

[shader("compute")]
[numthreads(8, 8, 1)]
void TilePaintCS(uint3 threadId : SV_DispatchThreadID, uniform uint seed)
{
    Painted.Store(threadId.xy, float4(float(seed), float(threadId.x), float(threadId.y), 2.0f));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void TileCS(uint3 threadId : SV_DispatchThreadID, uniform uint texelsPerTile, uniform uint count)
{
    if (threadId.x >= count)
    {
        return;
    }

    const uint texel = threadId.x % texelsPerTile;
    const float2 uv = (float(texel) + 0.5f) / float(texelsPerTile);
    Texture2D<float4> height = nonuniform(Tiles[threadId.x / texelsPerTile].Height);
    TileOut[threadId.x] = height.SampleLevel(PointSampler, uv, 0.0f);
}
