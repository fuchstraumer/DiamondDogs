module LoomViewTest;
import LodestoneAttributes;

// Views (ImageViewDeclaration): an RGB to NV12 conversion that writes the two planes of one image through two views.
// Luma is the R8 plane at the image's size; Chroma the RG8 plane at half the width and height, and it states its
// extent (32x16), so Size can check it against the parent's (64x32). The coefficients do not matter here: Loom only
// checks formats and extents.

Texture2D<float4> Rgb;

[format("r8")]
RWTexture2D<float> Luma;

[format("rg8")]
[ls_extent_2d("32", "16")]
RWTexture2D<float2> Chroma;

[shader("compute")]
[numthreads(8, 8, 1)]
void ToNv12CS(uint3 threadId : SV_DispatchThreadID)
{
    const float4 color = Rgb.Load(int3(threadId.xy, 0));
    Luma[threadId.xy] = color.x;

    if ((threadId.x & 1u) == 0u && (threadId.y & 1u) == 0u)
    {
        Chroma[threadId.xy / 2u] = color.yz;
    }
}

// Chroma alone, one thread per chroma texel: DispatchThreadsOver the chroma view covers 32x16
[shader("compute")]
[numthreads(8, 8, 1)]
void ChromaCS(uint3 threadId : SV_DispatchThreadID)
{
    Chroma[threadId.xy] = Rgb.Load(int3(threadId.xy * 2u, 0)).yz;
}
