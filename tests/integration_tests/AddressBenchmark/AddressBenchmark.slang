module AddressBenchmark;

// AddressBenchmark cooks this module with Lodestone's spirv-modern-mutable profile, which accepts pointers. Every entry
// point does one of four jobs, and reads its buffers in one of three ways: a bound StructuredBuffer, a pointer (Slang
// chooses the alignment of each load and store), or a pointer with Aligned 16. The jobs give the same output in every way.

struct Record
{
    float4 Fields;
    float2 Direction;
    uint2 Packed;
    uint4 Bits;
};

// ReadWrite, because loadAligned takes no other access. SPIR-V does not record the access of a pointer, so the code is the same
typealias ReadPointer<T> = Ptr<T, Access.ReadWrite, AddressSpace.Device, Std430DataLayout>;
typealias WritePointer<T> = Ptr<T, Access.ReadWrite, AddressSpace.Device, Std430DataLayout>;

// the bound buffers all name one input buffer and one output buffer
StructuredBuffer<float> BoundScalars;
StructuredBuffer<float4> BoundVectors;
StructuredBuffer<Record> BoundRecords;
RWStructuredBuffer<float4> BoundOutput;

// Slang puts these four in one uniform buffer, globalParams. main.cpp writes that layout
uniform ReadPointer<float> Scalars;
uniform ReadPointer<float4> Vectors;
uniform ReadPointer<Record> Records;
uniform WritePointer<float4> Output;

static const uint k_GroupThreads = 128u;
static const uint k_LoadsPerThread = 32u;

interface ISource
{
    static float4 Load(uint index);
}

struct BoundScalar : ISource
{
    static float4 Load(uint index)
    {
        return float4(BoundScalars[index]);
    }
}

struct PointerScalar : ISource
{
    static float4 Load(uint index)
    {
        return float4(Scalars[index]);
    }
}

struct BoundVector : ISource
{
    static float4 Load(uint index)
    {
        return BoundVectors[index];
    }
}

struct PointerVector : ISource
{
    static float4 Load(uint index)
    {
        return Vectors[index];
    }
}

struct AlignedVector : ISource
{
    static float4 Load(uint index)
    {
        return loadAligned<16>(&Vectors[index]);
    }
}

float4 SumOfRecord(Record record)
{
    return record.Fields + float4(record.Direction, float2(record.Packed & 0xFFu)) + float4(record.Bits & 0xFFu);
}

struct BoundRecord : ISource
{
    static float4 Load(uint index)
    {
        return SumOfRecord(BoundRecords[index]);
    }
}

struct PointerRecord : ISource
{
    static float4 Load(uint index)
    {
        return SumOfRecord(Records[index]);
    }
}

struct AlignedRecord : ISource
{
    static float4 Load(uint index)
    {
        return SumOfRecord(loadAligned<16>(&Records[index]));
    }
}

// Sums k_LoadsPerThread elements in a row. The mask sets the size of the working set.
float4 SumElements<S : ISource>(uint thread_index, uint index_mask)
{
    float4 total = float4(0.0);

    for (uint i = 0u; i < k_LoadsPerThread; ++i)
    {
        total += S.Load((thread_index * k_LoadsPerThread + i) & index_mask);
    }

    return total;
}

// One wave sum for each wave keeps the output small, so that the pass measures its loads.
void StoreWaveSum(float4 value, uint thread_index, uint output_mask)
{
    const float4 waveSum = WaveActiveSum(value);

    if (WaveIsFirstLane())
    {
        BoundOutput[(thread_index / WaveGetLaneCount()) & output_mask] = waveSum;
    }
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void ScalarBoundCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<BoundScalar>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void ScalarPointerCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<PointerScalar>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void VectorBoundCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<BoundVector>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void VectorPointerCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<PointerVector>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void VectorAlignedCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<AlignedVector>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void RecordBoundCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<BoundRecord>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void RecordPointerCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<PointerRecord>(thread.x, index_mask), thread.x, output_mask);
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void RecordAlignedCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    StoreWaveSum(SumElements<AlignedRecord>(thread.x, index_mask), thread.x, output_mask);
}

// The copies store one element for each element that they load.
[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void CopyBoundCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    BoundOutput[thread.x & output_mask] = BoundVectors[thread.x & index_mask];
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void CopyPointerCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    Output[thread.x & output_mask] = Vectors[thread.x & index_mask];
}

[shader("compute")][numthreads(k_GroupThreads, 1, 1)]
void CopyAlignedCS(uint3 thread : SV_DispatchThreadID, uniform uint index_mask, uniform uint output_mask)
{
    storeAligned<16>(&Output[thread.x & output_mask], loadAligned<16>(&Vectors[thread.x & index_mask]));
}
