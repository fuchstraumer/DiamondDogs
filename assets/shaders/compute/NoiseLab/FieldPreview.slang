module FieldPreview;

// Small grey pictures of noise fields, for the nodes of the editor (applications/NoiseLab). One dispatch makes up to 8
// pictures, one for each layer of threads, in tiles of one atlas. The fields are cc's images. They are bound as storage
// and not sampled, because cc expects them in GENERAL between its own submits.

static const uint k_TileSize = 256u;
static const uint k_NoTile = 0xFFFFFFFFu;

[format("r32f")] RWTexture2D<float> Field0;
[format("r32f")] RWTexture2D<float> Field1;
[format("r32f")] RWTexture2D<float> Field2;
[format("r32f")] RWTexture2D<float> Field3;
[format("r32f")] RWTexture2D<float> Field4;
[format("r32f")] RWTexture2D<float> Field5;
[format("r32f")] RWTexture2D<float> Field6;
[format("r32f")] RWTexture2D<float> Field7;
[format("rgba8")] RWTexture2D<float4> Atlas;

uint2 SizeOf(uint lane)
{
    uint width = 1u;
    uint height = 1u;

    switch (lane)
    {
    case 0u: Field0.GetDimensions(width, height); break;
    case 1u: Field1.GetDimensions(width, height); break;
    case 2u: Field2.GetDimensions(width, height); break;
    case 3u: Field3.GetDimensions(width, height); break;
    case 4u: Field4.GetDimensions(width, height); break;
    case 5u: Field5.GetDimensions(width, height); break;
    case 6u: Field6.GetDimensions(width, height); break;
    case 7u: Field7.GetDimensions(width, height); break;
    }

    return uint2(width, height);
}

float Load(uint lane, uint2 texel)
{
    switch (lane)
    {
    case 0u: return Field0[texel];
    case 1u: return Field1[texel];
    case 2u: return Field2[texel];
    case 3u: return Field3[texel];
    case 4u: return Field4[texel];
    case 5u: return Field5[texel];
    case 6u: return Field6[texel];
    case 7u: return Field7[texel];
    }

    return 0.0f;
}

// The part of a tile that a field of this size covers, with its aspect. PreviewAtlas.cpp computes the same.
uint2 PictureSize(uint2 fieldSize)
{
    const uint largest = max(fieldSize.x, fieldSize.y);

    return max(fieldSize * k_TileSize / largest, uint2(1u, 1u));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void FieldPreviewCS(uint3 threadId : SV_DispatchThreadID, uniform uint tile0, uniform uint tile1, uniform uint tile2,
                    uniform uint tile3, uniform uint tile4, uniform uint tile5, uniform uint tile6, uniform uint tile7,
                    uniform uint tilesPerRow, uniform float low, uniform float high)
{
    const uint tiles[8] = { tile0, tile1, tile2, tile3, tile4, tile5, tile6, tile7 };
    const uint lane = threadId.z;
    const uint tile = tiles[lane];

    if (tile == k_NoTile)
    {
        return;
    }

    const uint2 fieldSize = SizeOf(lane);
    const uint2 pictureSize = PictureSize(fieldSize);

    if (any(threadId.xy >= pictureSize))
    {
        return;
    }

    // the mean of the texels that this pixel covers, 4 x 4 of them at most
    const uint2 first = threadId.xy * fieldSize / pictureSize;
    const uint2 last = max((threadId.xy + 1u) * fieldSize / pictureSize, first + 1u);
    const uint2 taps = min(last - first, uint2(4u, 4u));
    float sum = 0.0f;

    for (uint y = 0u; y < taps.y; ++y)
    {
        for (uint x = 0u; x < taps.x; ++x)
        {
            sum += Load(lane, first + uint2(x, y) * (last - first) / taps);
        }
    }

    const float value = sum / float(taps.x * taps.y);
    const float grey = saturate((value - low) / (high - low));
    const uint2 origin = uint2(tile % tilesPerRow, tile / tilesPerRow) * k_TileSize;
    Atlas[origin + threadId.xy] = float4(grey, grey, grey, 1.0f);
}
