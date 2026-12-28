module LoomAddresses;
import LodestoneAttributes;
import LodestoneBuffers;

// Loom's device address case, shared by LoomComputeTest (every word against the CPU) and loom_tests (the plans of both
// profiles must agree). Each buffer is a bound storage buffer on spirv, and an address in a uniform block on
// spirv-modern-mutable. FirstCS and HashCS read different fields of one group, and Uploaded is in no group.

struct HashState
{
    ReadBuffer<uint> Source;
    ReadWriteBuffer<uint> Target;
};

struct TotalState
{
    ReadBuffer<uint> Previous;
    ReadBuffer<uint> Current;
    ReadWriteBuffer<uint> Next;
};

uniform ReadBuffer<uint> Uploaded;

// the tag is a label: Loom skips it
[ls_resource_tags("hash")]
BindingGroup<HashState> hash;

BindingGroup<TotalState> total;

// PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
uint PcgHash(uint value)
{
    const uint state = value * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void FirstCS(uint3 threadId : SV_DispatchThreadID, uniform uint seed, uniform uint count)
{
    if (threadId.x >= count)
    {
        return;
    }

    hash.Target[threadId.x] = PcgHash(Uploaded[threadId.x] ^ seed);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HashCS(uint3 threadId : SV_DispatchThreadID, uniform uint seed, uniform uint count)
{
    if (threadId.x >= count)
    {
        return;
    }

    hash.Target[threadId.x] = PcgHash(hash.Source[threadId.x] ^ seed);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void TotalCS(uint3 threadId : SV_DispatchThreadID, uniform uint count)
{
    if (threadId.x >= count)
    {
        return;
    }

    total.Next[threadId.x] = total.Previous[threadId.x] + total.Current[threadId.x];
}
