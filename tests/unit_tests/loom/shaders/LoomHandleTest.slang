module LoomHandleTest;
import LodestoneAttributes;
import LodestoneBuffers;
import LodestoneShims;

// What loom_tests refuses or keeps apart for descriptor handles. StoredCS reads its image as a storage image, which needs
// another layout than a sampled read. PushedCS has a texture in the entry point constants, and MixedCS has one beside plain
// data. SampledCS is the plain case.

extern struct HeldTexture : ITexture2DRef;

struct HeldState
{
    HeldTexture Source;
};

struct MixedHandleState
{
    HeldTexture Source;
    uint Count;
};

[format("rgba32f")]
RWTexture2D<float4> Stored;
RWStructuredBuffer<float4> Out;
BindingGroup<HeldState> held;
BindingGroup<MixedHandleState> mixed;

[shader("compute")]
[numthreads(64, 1, 1)]
void SampledCS(uint3 threadId : SV_DispatchThreadID)
{
    Out[threadId.x] = held.Source.Get().Load(int3(threadId.x, 0, 0));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void StoredCS(uint3 threadId : SV_DispatchThreadID)
{
    Out[threadId.x] = Stored[uint2(threadId.x, 0u)];
}

[shader("compute")]
[numthreads(64, 1, 1)]
void PushedCS(uint3 threadId : SV_DispatchThreadID, uniform HeldTexture pushed)
{
    Out[threadId.x] = pushed.Get().Load(int3(threadId.x, 0, 0));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void MixedCS(uint3 threadId : SV_DispatchThreadID)
{
    Out[threadId.x] = mixed.Source.Get().Load(int3(threadId.x, 0, 0)) + float(mixed.Count);
}
