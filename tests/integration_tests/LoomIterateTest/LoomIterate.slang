module LoomIterate;
import LodestoneAttributes;

// The example shaders of Loom's iterated passes (LoomIterateTest). Two patterns that clients copy:
//  - ScanStepCS: one step of a Hillis-Steele inclusive prefix sum. Each step reads the last step's values and writes
//    new ones, so the steps take turns on a ping-pong pair (DeclarePingPong, AddIterated).
//  - BitonicStepCS: one compare-and-swap step of a bitonic sort, in place on one buffer. Each step reads and writes the
//    same buffer; the sequence orders the steps.
// The values are integers, so the comparison with the CPU is exact.

RWStructuredBuffer<uint> Seeded;
StructuredBuffer<uint> ScanIn;
RWStructuredBuffer<uint> ScanOut;
RWStructuredBuffer<uint> SortKeys;

// PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
uint PcgHash(uint value)
{
    const uint state = value * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// The input of both patterns: a hash of each index, shifted right to keep the scan's sums small
[shader("compute")]
[numthreads(64, 1, 1)]
void SeedCS(uint3 threadId : SV_DispatchThreadID, uniform uint seed, uniform uint count, uniform uint shift)
{
    if (threadId.x >= count)
    {
        return;
    }

    Seeded[threadId.x] = PcgHash(threadId.x ^ seed) >> shift;
}

// Step s of the scan, with stride = 2^s: each value adds the value `stride` places before it
[shader("compute")]
[numthreads(64, 1, 1)]
void ScanStepCS(uint3 threadId : SV_DispatchThreadID, uniform uint stride, uniform uint count)
{
    const uint index = threadId.x;

    if (index >= count)
    {
        return;
    }

    uint value = ScanIn[index];

    if (index >= stride)
    {
        value += ScanIn[index - stride];
    }

    ScanOut[index] = value;
}

// One (k, j) step of the bitonic sort network. count is a power of two. The thread of the lower index of each pair
// swaps both values, so no value is written twice.
[shader("compute")]
[numthreads(64, 1, 1)]
void BitonicStepCS(uint3 threadId : SV_DispatchThreadID, uniform uint blockSize, uniform uint distance, uniform uint count)
{
    const uint index = threadId.x;
    const uint partner = index ^ distance;

    if (index >= count || partner <= index)
    {
        return;
    }

    const uint first = SortKeys[index];
    const uint second = SortKeys[partner];
    const bool ascending = (index & blockSize) == 0u;

    if ((first > second) == ascending)
    {
        SortKeys[index] = second;
        SortKeys[partner] = first;
    }
}
