module LoomViews;

// LoomViewTest: two plane views of one NV12 image. LumaCS writes the R8 plane and ChromaCS the RG8 plane, each with
// DispatchThreadsOver its own view, so the chroma dispatch covers the half-size plane. ReadPlanesCS then samples both
// views and writes plain buffers, which the test reads back: a multi-planar image has no copy path in RhiResources.
// Each texel is a byte value (n mod 256) / 255, which unorm stores exactly; the CPU in main.cpp computes the same n.

[format("r8")]
RWTexture2D<float> Luma;

[format("rg8")]
RWTexture2D<float2> Chroma;

Texture2D<float> LumaIn;
Texture2D<float2> ChromaIn;
RWStructuredBuffer<uint> LumaOut;
RWStructuredBuffer<uint> ChromaOut;

float ByteValue(uint n)
{
    return float(n & 255u) / 255.0;
}

uint ToByte(float value)
{
    return uint(round(saturate(value) * 255.0));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void LumaCS(uint3 threadId : SV_DispatchThreadID)
{
    Luma[threadId.xy] = ByteValue(threadId.x * 7u + threadId.y * 13u);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ChromaCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint x = threadId.x;
    const uint y = threadId.y;
    Chroma[threadId.xy] = float2(ByteValue(x * 5u + y * 3u + 1u), ByteValue(x * 11u + y * 17u + 2u));
}

// one thread per luma texel; the even texels also read the chroma texel they share
[shader("compute")]
[numthreads(8, 8, 1)]
void ReadPlanesCS(uint3 threadId : SV_DispatchThreadID)
{
    uint width;
    uint height;
    LumaIn.GetDimensions(width, height);

    if (threadId.x >= width || threadId.y >= height)
    {
        return;
    }

    LumaOut[threadId.y * width + threadId.x] = ToByte(LumaIn.Load(int3(threadId.xy, 0)));

    if ((threadId.x & 1u) == 0u && (threadId.y & 1u) == 0u)
    {
        const uint2 texel = threadId.xy / 2u;
        const float2 chroma = ChromaIn.Load(int3(texel, 0));
        ChromaOut[texel.y * (width / 2u) + texel.x] = ToByte(chroma.x) | (ToByte(chroma.y) << 8u);
    }
}
