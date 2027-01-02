module MeshDrawRaster;
import LodestoneAttributes;
import LodestoneBuffers;
import ddMeshDecode;
import MeshDrawCommon;

// Depth-only raster stages for comparing Indexed, 5-pass Meshlets, and Mesh Shader draw paths.
// All three paths share the exact same DDMR decode (ddMeshDecode.slang) and precise position math.

uniform ReadBuffer<MeshDrawViewParams> ViewParams;
uniform ReadBuffer<MeshPartRecord> Parts;
uniform ReadBuffer<InstanceRecord> Instances;
uniform ReadBuffer<uint> PositionsHeap;
uniform ReadBuffer<uint> MeshletsHeap;
uniform ReadBuffer<uint> MeshletVerticesHeap;
uniform ReadBuffer<uint> MeshletTrianglesHeap;
uniform ReadBuffer<VisibleMeshletRecord> VisibleMeshlets;
uniform ReadBuffer<uint> Counters;

struct IndexedDrawParams
{
    uint InstanceIndex;
    uint PartIndex;
    uint Pad0;
    uint Pad1;
};

uniform ReadBuffer<IndexedDrawParams> IndexedParams;

struct DepthVertexOutput
{
    precise float4 Position : SV_Position;
};

[shader("vertex")]
DepthVertexOutput IndexedDepthVS(uint vertex_id : SV_VertexID,
                                 uint instance_id : SV_InstanceID,
                                 uint start_instance : SV_StartInstanceLocation)
{
    const MeshDrawViewParams view = ViewParams[0];
    const IndexedDrawParams draw = IndexedParams[start_instance + instance_id];
    const InstanceRecord inst = Instances[draw.InstanceIndex];
    const MeshPartRecord part = Parts[draw.PartIndex];
    const bool fullLayout = (part.Flags & k_PartFlagFullVertexLayout) != 0u;

    const float3 localPos = LoadPosition(PositionsHeap,
                                         part.PositionBaseVertex + part.VertexOffset + vertex_id,
                                         part.Origin,
                                         part.Step,
                                         fullLayout);
    precise float3 worldPos = PreciseTransformPoint(inst, localPos);
    precise float4 clipPos = mul(float4(worldPos, 1.0f), view.ViewProj);

    DepthVertexOutput output;
    output.Position = clipPos;
    return output;
}

[shader("vertex")]
DepthVertexOutput MeshletDepthVS(uint vertex_id : SV_VertexID)
{
    const MeshDrawViewParams view = ViewParams[0];
    const uint visibleSlot = vertex_id >> 6u;
    const uint localVertex = vertex_id & 63u;

    const VisibleMeshletRecord rec = VisibleMeshlets[visibleSlot];
    const uint partIndex = rec.BinAndPart & 0x0FFFFFFFu;
    const InstanceRecord inst = Instances[rec.InstanceIndex];
    const MeshPartRecord part = Parts[partIndex];
    const DecodedMeshlet meshlet = LoadMeshlet(MeshletsHeap, rec.MeshletIndex);

    const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;
    const bool fullLayout = (part.Flags & k_PartFlagFullVertexLayout) != 0u;

    const uint clampedLocal = min(localVertex, meshlet.VertexCount - 1u);
    const uint partVertex = LoadMeshletVertex(MeshletVerticesHeap,
                                              part.MeshletVertexBase + meshlet.VertexOffset + clampedLocal,
                                              index32Bit);
    const float3 localPos = LoadPosition(PositionsHeap,
                                         part.PositionBaseVertex + part.VertexOffset + partVertex,
                                         part.Origin,
                                         part.Step,
                                         fullLayout);
    precise float3 worldPos = PreciseTransformPoint(inst, localPos);
    precise float4 clipPos = mul(float4(worldPos, 1.0f), view.ViewProj);

    DepthVertexOutput output;
    output.Position = clipPos;
    return output;
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MeshletDrawMS(uint3 group_id : SV_GroupID,
                   uint3 thread_id : SV_GroupThreadID,
                   out vertices DepthVertexOutput out_vertices[64],
                   out indices uint3 out_triangles[124])
{
    const MeshDrawViewParams view = ViewParams[0];
    const uint maxVisible = min(view.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);
    const uint visibleCount = min(Counters[k_CounterVisibleMeshletCount], maxVisible);
    const uint visibleSlot = (group_id.y * k_MaxDispatchX) + group_id.x;

    if (visibleSlot >= visibleCount)
    {
        SetMeshOutputCounts(0u, 0u);
        return;
    }

    const VisibleMeshletRecord rec = VisibleMeshlets[visibleSlot];
    const uint partIndex = rec.BinAndPart & 0x0FFFFFFFu;
    const InstanceRecord inst = Instances[rec.InstanceIndex];
    const MeshPartRecord part = Parts[partIndex];
    const DecodedMeshlet meshlet = LoadMeshlet(MeshletsHeap, rec.MeshletIndex);

    SetMeshOutputCounts(meshlet.VertexCount, meshlet.TriangleCount);

    const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;
    const bool fullLayout = (part.Flags & k_PartFlagFullVertexLayout) != 0u;
    const bool mirrored = (Determinant3x3(inst) < 0.0f) &&
                          ((view.Flags & k_ViewFlagDisableMirroredSwap) == 0u);

    if (thread_id.x < meshlet.VertexCount)
    {
        const uint partVertex = LoadMeshletVertex(MeshletVerticesHeap,
                                                  part.MeshletVertexBase + meshlet.VertexOffset + thread_id.x,
                                                  index32Bit);
        const float3 localPos = LoadPosition(PositionsHeap,
                                             part.PositionBaseVertex + part.VertexOffset + partVertex,
                                             part.Origin,
                                             part.Step,
                                             fullLayout);
        precise float3 worldPos = PreciseTransformPoint(inst, localPos);
        precise float4 clipPos = mul(float4(worldPos, 1.0f), view.ViewProj);
        out_vertices[thread_id.x].Position = clipPos;
    }

    for (uint localTri = thread_id.x; localTri < meshlet.TriangleCount; localTri += 64u)
    {
        uint3 tri = LoadMeshletTriangle(MeshletTrianglesHeap,
                                        part.MeshletTriBase + meshlet.FirstTriangle + localTri);

        if (mirrored)
        {
            const uint tmp = tri.y;
            tri.y = tri.z;
            tri.z = tmp;
        }

        out_triangles[localTri] = tri;
    }
}
