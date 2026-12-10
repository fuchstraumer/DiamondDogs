module LoomMesh;
import LodestoneAttributes;

// Loom's mesh draw tests. MeshTaskAS (Slang's amplification stage, Vulkan's task stage) launches one MeshMS group per
// task group. MeshMS makes one triangle per group from Positions. MeshPS writes one constant color (k_MeshColor in the GPU test). MeshTaskAS also reads
// Visible, so a binding that only the task stage reads reaches the pipeline's layout.

StructuredBuffer<float4> Positions;
StructuredBuffer<uint> Visible;

struct MeshPayload
{
    uint Base;
};

groupshared MeshPayload s_Payload;

[shader("amplification")]
[numthreads(32, 1, 1)]
void MeshTaskAS(uint3 groupId : SV_GroupID)
{
    s_Payload.Base = groupId.x;
    DispatchMesh(Visible[groupId.x] != 0u ? 1u : 0u, 1u, 1u, s_Payload);
}

struct MeshVertex
{
    float4 Position : SV_Position;
    float2 Uv : TEXCOORD0;
};

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void MeshMS(uint3 threadId : SV_GroupThreadID, uint3 groupId : SV_GroupID,
            out vertices MeshVertex vertices[3], out indices uint3 triangles[1])
{
    SetMeshOutputCounts(3u, 1u);
    const float4 position = Positions[groupId.x * 3u + threadId.x];
    vertices[threadId.x].Position = position;
    vertices[threadId.x].Uv = position.xy;

    if (threadId.x == 0u)
    {
        triangles[0] = uint3(0u, 1u, 2u);
    }
}

// A classic vertex stage, for the GPU test's mixed graph: a classic draw and a mesh draw on one device. Its draw has no
// vertices; it proves that the classic program binds null to the task and mesh stages
[shader("vertex")]
MeshVertex ClassicVS(uint vertexId : SV_VertexID)
{
    MeshVertex result;
    result.Position = Positions[vertexId];
    result.Uv = result.Position.xy;
    return result;
}

// A constant that RGBA8 stores exactly (255, 0, 255, 255), so the GPU test compares bytes. Uv only keeps an
// interpolant between the stages
[shader("fragment")]
float4 MeshPS(MeshVertex input) : SV_Target0
{
    return float4(1.0f, 0.0f, 1.0f, 1.0f) + float4(input.Uv, 0.0f, 0.0f) * 0.0f;
}
