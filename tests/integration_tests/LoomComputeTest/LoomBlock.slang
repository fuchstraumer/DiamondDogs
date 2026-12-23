module LoomBlock;
import LodestoneAttributes;

// LoomComputeTest's parameter block case. BlockHashCS reads every input from one ParameterBlock: two uints of
// ordinary data and two buffers. Lodestone reflects the block as its own descriptor set: binding 0 is a uniform
// buffer with the ordinary data, and each buffer field is a binding of its own, with its field name and its tags.
// Loom binds all three by name (BindByName), so the test proves that names, SameAs and Access reach nested fields.

struct HashBlock
{
    uint Seed;
    uint Count;
    [ls_resource_tags("SameAs:Output")]
    StructuredBuffer<uint> Source;
    [ls_resource_tags("Access:WriteOnly")]
    RWStructuredBuffer<uint> Result;
};

// The cook drops tags on the block variable itself (2026-12-17), so the block's own data binds as "<prefix>gHash"
ParameterBlock<HashBlock> gHash;

// PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
uint PcgHash(uint value)
{
    const uint state = value * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void BlockHashCS(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x >= gHash.Count)
    {
        return;
    }

    gHash.Result[threadId.x] = PcgHash(gHash.Source[threadId.x] ^ gHash.Seed);
}
