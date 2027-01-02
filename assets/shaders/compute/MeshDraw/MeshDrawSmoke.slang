module MeshDrawSmoke;
import LodestoneAttributes;
import LodestoneBuffers;
import ddMeshDecode;
import MeshDrawCommon;

// Self-contained MRT visual smoke-test shader for MeshletDrawTest.
// Decodes DDMR positions, octahedral normals, tangent frames, and UVs via ddMeshDecode,
// outputting Lambert shading (RT0), world-space normal GBuffer (RT1), and Meshlet/LOD
// false-color debug visualization (RT2).

uniform ReadBuffer<MeshDrawViewParams> ViewParams;
uniform ReadBuffer<MeshPartRecord> Parts;
uniform ReadBuffer<MeshLodRecord> Lods;
uniform ReadBuffer<InstanceRecord> Instances;
uniform ReadBuffer<uint> PositionsHeap;
uniform ReadBuffer<uint> AttributesHeap;
uniform ReadBuffer<uint> MeshletsHeap;
uniform ReadBuffer<uint> MeshletVerticesHeap;
uniform ReadBuffer<uint> MeshletTrianglesHeap;
uniform ReadBuffer<VisibleMeshletRecord> VisibleMeshlets;
uniform ReadBuffer<uint> Counters;

struct SmokeIndexedDrawParams
{
    uint InstanceIndex;
    uint PartIndex;
    uint LodIndex;
    uint Pad1;
};

uniform ReadBuffer<SmokeIndexedDrawParams> IndexedParams;

struct SmokeVertexOutput
{
    precise float4 Position : SV_Position;
    float3 WorldNormal : NORMAL;
    float3 WorldTangent : TANGENT;
    float2 Uv : TEXCOORD0;
    nointerpolation uint MeshletId : TEXCOORD1;
    nointerpolation uint LodIndex : TEXCOORD2;
    nointerpolation uint PartIndex : TEXCOORD3;
};

struct SmokeFragmentOutput
{
    float4 Lambert : SV_Target0;
    float4 WorldNormal : SV_Target1;
    float4 DebugColor : SV_Target2;
};

// Inverse-transpose of the upper 3x3 affine basis (cofactor matrix * sign(det)),
// preserving outward normals under both non-uniform and negative (mirrored) scales.
internal float3 TransformNormal(InstanceRecord inst, float3 local_normal)
{
    const float3 c0 = inst.Row0.xyz;
    const float3 c1 = inst.Row1.xyz;
    const float3 c2 = inst.Row2.xyz;
    const float3 cof0 = cross(c1, c2);
    const float3 cof1 = cross(c2, c0);
    const float3 cof2 = cross(c0, c1);
    const float det = dot(c0, cof0);
    const float detSign = (det < 0.0f) ? -1.0f : 1.0f;
    const float3 worldN = ((cof0 * local_normal.x) + (cof1 * local_normal.y) + (cof2 * local_normal.z)) * detSign;
    const float lenSq = dot(worldN, worldN);
    return (lenSq > 1.0e-12f) ? (worldN * rsqrt(lenSq)) : float3(0.0f, 1.0f, 0.0f);
}

internal uint FindMeshletLod(MeshPartRecord part, uint global_meshlet_index)
{
    const uint localMeshlet = global_meshlet_index - part.MeshletBase;

    for (uint l = 0u; l < part.LodCount; ++l)
    {
        const MeshLodRecord lod = Lods[part.FirstLod + l];

        if ((localMeshlet >= lod.FirstMeshlet) && (localMeshlet < (lod.FirstMeshlet + lod.MeshletCount)))
        {
            return l;
        }
    }

    return 0u;
}

internal float3 HashIdColor(uint id)
{
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    const float r = float(h & 0xFFu) / 255.0f;
    const float g = float((h >> 8u) & 0xFFu) / 255.0f;
    const float b = float((h >> 16u) & 0xFFu) / 255.0f;
    return float3(0.22f, 0.22f, 0.22f) + (float3(r, g, b) * 0.72f);
}

internal float3 LodLevelColor(uint lod_index)
{
    if (lod_index == 0u)
    {
        return float3(0.20f, 0.80f, 0.36f);
    }

    if (lod_index == 1u)
    {
        return float3(0.95f, 0.76f, 0.18f);
    }

    if (lod_index == 2u)
    {
        return float3(0.96f, 0.42f, 0.16f);
    }

    return float3(0.86f, 0.18f, 0.26f);
}

internal SmokeVertexOutput BuildSmokeVertex(MeshDrawViewParams view,
                                            InstanceRecord inst,
                                            MeshPartRecord part,
                                            uint part_vertex,
                                            uint meshlet_id,
                                            uint lod_index,
                                            uint part_index)
{
    const bool fullLayout = (part.Flags & k_PartFlagFullVertexLayout) != 0u;
    const uint meshVertex = part.VertexOffset + part_vertex;
    const float3 localPos = LoadPosition(PositionsHeap,
                                         part.PositionBaseVertex + meshVertex,
                                         part.Origin,
                                         part.Step,
                                         fullLayout);
    const DecodedAttributes attrs = LoadAttributes(AttributesHeap,
                                                   part.AttributeBaseVertex + meshVertex,
                                                   part.UvOrigin,
                                                   part.UvExtent,
                                                   fullLayout);
    const float3 localNormal = DecodeNormal(attrs.NormalOct);
    const DecodedTangent localTangent = DecodeTangent(attrs.PackedTangent, attrs.NormalOct);

    precise float3 worldPos = PreciseTransformPoint(inst, localPos);
    precise float4 clipPos = mul(float4(worldPos, 1.0f), view.ViewProj);

    SmokeVertexOutput output;
    output.Position = clipPos;
    output.WorldNormal = TransformNormal(inst, localNormal);
    const float3 worldTan = TransformVector(inst, localTangent.Direction);
    const float tanLenSq = dot(worldTan, worldTan);
    output.WorldTangent = (tanLenSq > 1.0e-12f) ? (worldTan * rsqrt(tanLenSq)) : float3(1.0f, 0.0f, 0.0f);
    output.Uv = attrs.Uv;
    output.MeshletId = meshlet_id;
    output.LodIndex = lod_index;
    output.PartIndex = part_index;
    return output;
}

[shader("vertex")]
SmokeVertexOutput IndexedSmokeVS(uint vertex_id : SV_VertexID,
                                 uint instance_id : SV_InstanceID,
                                 uint start_instance : SV_StartInstanceLocation)
{
    const MeshDrawViewParams view = ViewParams[0];
    const SmokeIndexedDrawParams draw = IndexedParams[start_instance + instance_id];
    const InstanceRecord inst = Instances[draw.InstanceIndex];
    const MeshPartRecord part = Parts[draw.PartIndex];
    return BuildSmokeVertex(view, inst, part, vertex_id, draw.PartIndex, draw.LodIndex, draw.PartIndex);
}

[shader("vertex")]
SmokeVertexOutput MeshletSmokeVS(uint vertex_id : SV_VertexID)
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
    const uint clampedLocal = min(localVertex, meshlet.VertexCount - 1u);
    const uint partVertex = LoadMeshletVertex(MeshletVerticesHeap,
                                              part.MeshletVertexBase + meshlet.VertexOffset + clampedLocal,
                                              index32Bit);
    const uint lodIndex = FindMeshletLod(part, rec.MeshletIndex);
    return BuildSmokeVertex(view, inst, part, partVertex, rec.MeshletIndex, lodIndex, partIndex);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MeshletSmokeMS(uint3 group_id : SV_GroupID,
                    uint3 thread_id : SV_GroupThreadID,
                    out vertices SmokeVertexOutput out_vertices[64],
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
    const bool mirrored = (Determinant3x3(inst) < 0.0f) &&
                          ((view.Flags & k_ViewFlagDisableMirroredSwap) == 0u);
    const uint lodIndex = FindMeshletLod(part, rec.MeshletIndex);

    if (thread_id.x < meshlet.VertexCount)
    {
        const uint partVertex = LoadMeshletVertex(MeshletVerticesHeap,
                                                  part.MeshletVertexBase + meshlet.VertexOffset + thread_id.x,
                                                  index32Bit);
        out_vertices[thread_id.x] =
            BuildSmokeVertex(view, inst, part, partVertex, rec.MeshletIndex, lodIndex, partIndex);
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

[shader("fragment")]
SmokeFragmentOutput SmokeFS(SmokeVertexOutput input)
{
    const MeshDrawViewParams view = ViewParams[0];
    const float3 n = normalize(input.WorldNormal);

    // Directional key light + cool/warm hemisphere fill, with subtle UV checker modulation
    // so normal continuity, shading response, and UV decoding are all readable in one glance.
    const float3 keyDir = normalize(float3(0.45f, 0.72f, 0.52f));
    const float ndl = saturate(dot(n, keyDir));
    const float hemi = (n.y * 0.5f) + 0.5f;
    const float3 ambient = lerp(float3(0.11f, 0.13f, 0.17f), float3(0.24f, 0.28f, 0.34f), hemi);

    const float2 uvCell = floor(input.Uv * 8.0f);
    const float checker = fmod(abs(uvCell.x + uvCell.y), 2.0f);
    const float3 baseAlbedo = lerp(float3(0.72f, 0.74f, 0.78f), float3(0.86f, 0.88f, 0.92f), checker);
    const float3 litLinear = baseAlbedo * ((float3(0.95f, 0.91f, 0.84f) * ndl) + ambient);
    const float3 litSrgb = pow(saturate(litLinear), 1.0f / 2.2f);

    const float3 normalRgb = (n * 0.5f) + 0.5f;

    // ViewParams.Pad0 selects debug mode: 0 = Meshlet ID false-color, 1 = LOD level color.
    const float3 debugBase = (view.Pad0 == 1u) ? LodLevelColor(input.LodIndex) : HashIdColor(input.MeshletId);
    const float shade = 0.35f + (0.65f * ndl);
    const float3 debugRgb = saturate(debugBase * shade);

    SmokeFragmentOutput output;
    output.Lambert = float4(litSrgb, 1.0f);
    output.WorldNormal = float4(normalRgb, 1.0f);
    output.DebugColor = float4(debugRgb, 1.0f);
    return output;
}
