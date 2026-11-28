module ContentFields;
import LodestoneAttributes;

// The GPU field kinds of the content compiler (modules/ContentCompiler/gpu, GpuFieldKinds.hpp). Each one is the GPU
// twin of a CPU field kind, and the CPU kind is its reference. A field is one R32Float image. Every image is bound as
// storage, inputs too, so a field image is always in GENERAL between submits (the module README, "The v0
// conventions"). Each pass dispatches over its Output, in 8 x 8 groups, so a thread outside the image returns.

[format("r32f")]
RWTexture2D<float> Output;
[format("r32f")]
RWTexture2D<float> Source;
[format("r32f")]
RWTexture2D<float> Left;
[format("r32f")]
RWTexture2D<float> Right;

bool OutsideOutput(uint2 texel)
{
    uint width;
    uint height;
    Output.GetDimensions(width, height);

    return texel.x >= width || texel.y >= height;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ConstCS(uint3 threadId : SV_DispatchThreadID, uniform float value)
{
    if (OutsideOutput(threadId.xy))
    {
        return;
    }

    Output[threadId.xy] = value;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ScaleBiasCS(uint3 threadId : SV_DispatchThreadID, uniform float scale, uniform float bias)
{
    if (OutsideOutput(threadId.xy))
    {
        return;
    }

    // the CPU kind computes sample * scale + bias in two roundings; a fused multiply-add rounds once, so the two
    // agree exactly only where the product is exact
    Output[threadId.xy] = Source[threadId.xy] * scale + bias;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void AddCS(uint3 threadId : SV_DispatchThreadID)
{
    if (OutsideOutput(threadId.xy))
    {
        return;
    }

    Output[threadId.xy] = Left[threadId.xy] + Right[threadId.xy];
}
