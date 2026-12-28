module LoomTimer;

// Work whose length the CPU chooses, for the pass timers. A linear congruential step has no shortcut that a compiler
// knows, so each iteration costs time.
uint Burn(uint seed, uint iterations)
{
    uint value = seed;

    for (uint index = 0u; index < iterations; ++index)
    {
        value = value * 1664525u + 1013904223u;
        value ^= value >> 15u;
    }

    return value;
}

RWStructuredBuffer<uint> Burned;

[shader("compute")]
[numthreads(64, 1, 1)]
void BurnCS(uint3 threadId : SV_DispatchThreadID, uniform uint iterations)
{
    Burned[threadId.x] = Burn(threadId.x, iterations);
}

[shader("vertex")]
float4 BurnVS(uint vertexId : SV_VertexID) : SV_Position
{
    const float2 corner = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u));
    return float4(corner * 2.0f - 1.0f, 0.0f, 1.0f);
}

[shader("fragment")]
float4 BurnPS(float4 position : SV_Position, uniform uint iterations) : SV_Target0
{
    const uint value = Burn(uint(position.x) + uint(position.y) * 64u, iterations);
    return float4(float(value & 255u) / 255.0f, 0.0f, 0.0f, 1.0f);
}
