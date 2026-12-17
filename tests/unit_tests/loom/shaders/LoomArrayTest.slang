module LoomArrayTest;
import LodestoneAttributes;
import LodestoneShims;

// Loom's BindArray tests read this module's manifest with no device. ArrayCS samples a texture array of four
// elements; PaintCS writes one image, so a test can make a writer of an element.

Texture2D<float4> Layers[4];
SamplerState Linear;
RWStructuredBuffer<float4> Output;
RWTexture2D<float4> Painted;

[shader("compute")]
[numthreads(64, 1, 1)]
void ArrayCS(uint3 threadId : SV_DispatchThreadID)
{
    const float2 uv = float2(float(threadId.x) / 64.0f, 0.5f);
    float4 value = float4(0.0f);

    for (uint layer = 0u; layer < 4u; ++layer)
    {
        value += Layers[layer].SampleLevel(Linear, uv, 0.0f);
    }

    Output[threadId.x] = value;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void PaintCS(uint3 threadId : SV_DispatchThreadID)
{
    Painted[threadId.xy] = float4(float(threadId.x), float(threadId.y), 0.0f, 1.0f);
}
