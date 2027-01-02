module LoomHandles;
import LodestoneAttributes;
import LodestoneBuffers;
import LodestoneShims;

// Loom's descriptor handle case, shared by LoomHandleTest (every word against the CPU) and loom_tests (the plans of both
// profiles must agree). Each texture and sampler of a group is a bound descriptor on spirv, and a handle in a uniform
// block on spirv-modern-mutable. Each group also has a buffer, so its block stores handles beside an address. Every value
// is a small integer in a float, so the comparison with the CPU is exact.

extern struct PaintedTexture : ITexture2DRef;
extern struct LutTexture : ITexture2DRef;
extern struct PointSampler : ISamplerRef;
extern struct PreviousTexture : ITexture2DRef;
extern struct SourceTexture : ITexture2DRef;

struct SampleState
{
    PaintedTexture Painted;
    LutTexture Lut;
    PointSampler Point;
    ReadWriteBuffer<float4> Out;
};

struct CountState
{
    PreviousTexture Previous;
};

struct CopyState
{
    SourceTexture Source;
    ReadWriteBuffer<float4> Out;
};

[format("rgba32f")]
WTexture2D<float4> Target;

BindingGroup<SampleState> sampled;
BindingGroup<CountState> count;
BindingGroup<CopyState> copy;

[shader("compute")]
[numthreads(8, 8, 1)]
void PaintTargetCS(uint3 threadId : SV_DispatchThreadID, uniform float seed)
{
    Target.Store(threadId.xy, float4(float(threadId.x), float(threadId.y), seed, float(threadId.x * threadId.y)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void SampleCS(uint3 threadId : SV_DispatchThreadID, uniform uint width)
{
    const float2 uv = (float2(threadId.xy) + 0.5f) / float(width);
    const float4 painted = sampled.Painted.Get().SampleLevel(sampled.Point.Get(), uv, 0.0f);
    const float4 lut = sampled.Lut.Get().SampleLevel(sampled.Point.Get(), uv, 0.0f);
    sampled.Out[threadId.y * width + threadId.x] = painted + lut;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CountCS(uint3 threadId : SV_DispatchThreadID)
{
    Target.Store(threadId.xy, count.Previous.Get().Load(int3(threadId.xy, 0)) + 1.0f);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CopyCS(uint3 threadId : SV_DispatchThreadID, uniform uint width)
{
    copy.Out[threadId.y * width + threadId.x] = copy.Source.Get().Load(int3(threadId.xy, 0));
}
