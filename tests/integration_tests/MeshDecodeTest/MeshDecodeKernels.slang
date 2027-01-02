module MeshDecodeKernels;
import LodestoneAttributes;
import LodestoneBuffers;
import ddMeshDecode;

// Headless GPU parity harness for ddMeshDecode.slang. Also serves as the SPIR-V and WGSL cook target
// for ddMeshDecode so both backends compile through the same uint-word code path.
//
// Params layout (uint words):
//   0..2 : Origin.xyz (asfloat)
//   3    : Step (asfloat)
//   4..5 : UvOrigin.xy (asfloat)
//   6..7 : UvExtent.xy (asfloat)
//   8    : Flags (bit 0 = FullVertexLayout, bit 1 = MeshletIndex32Bit)
//   9    : VertexCount
//   10   : MeshletCount
//   11   : MeshletVertexCount
//   12   : MeshletTriangleCount

uniform ReadBuffer<uint> Params;
uniform ReadBuffer<uint> Positions;
uniform ReadBuffer<uint> Attributes;
uniform ReadBuffer<uint> Meshlets;
uniform ReadBuffer<uint> MeshletVertices;
uniform ReadBuffer<uint> MeshletTriangles;

uniform ReadWriteBuffer<float4> PositionsOut;
uniform ReadWriteBuffer<float4> NormalsOut;
uniform ReadWriteBuffer<float4> TangentsOut;
uniform ReadWriteBuffer<float2> UvsOut;
uniform ReadWriteBuffer<uint4> MeshletsOut; // 3 uint4 per meshlet (center.xyz/radius, coneAxis.xyz/coneCutoff asint, vertOff/firstTri/countsPart/0)
uniform ReadWriteBuffer<uint> MeshletVerticesOut;
uniform ReadWriteBuffer<uint4> MeshletTrianglesOut;

[shader("compute")]
[numthreads(64, 1, 1)]
void MeshDecodeCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint index = threadId.x;

    const float3 origin = float3(asfloat(Params[0]), asfloat(Params[1]), asfloat(Params[2]));
    const float step = asfloat(Params[3]);
    const float2 uvOrigin = float2(asfloat(Params[4]), asfloat(Params[5]));
    const float2 uvExtent = float2(asfloat(Params[6]), asfloat(Params[7]));
    const uint flags = Params[8];
    const bool fullLayout = (flags & 1u) != 0u;
    const bool index32Bit = (flags & 2u) != 0u;

    const uint vertexCount = Params[9];
    const uint meshletCount = Params[10];
    const uint meshletVertexCount = Params[11];
    const uint meshletTriangleCount = Params[12];

    if (index < vertexCount)
    {
        const float3 position = LoadPosition(Positions, index, origin, step, fullLayout);
        const DecodedAttributes attrs = LoadAttributes(Attributes, index, uvOrigin, uvExtent, fullLayout);
        const float3 normal = DecodeNormal(attrs.NormalOct);
        const DecodedTangent tangent = DecodeTangent(attrs.PackedTangent, attrs.NormalOct);

        PositionsOut[index] = float4(position, 0.0f);
        NormalsOut[index] = float4(normal, 0.0f);
        TangentsOut[index] = float4(tangent.Direction, tangent.Handedness);
        UvsOut[index] = attrs.Uv;
    }

    if (index < meshletCount)
    {
        const DecodedMeshlet meshlet = LoadMeshlet(Meshlets, index);
        const uint packedCounts =
            (meshlet.VertexCount & 0xFFu) |
            ((meshlet.TriangleCount & 0xFFu) << 8u) |
            ((meshlet.PartIndex & 0xFFFFu) << 16u);

        MeshletsOut[index * 3u] = uint4(
            asuint(meshlet.Center.x),
            asuint(meshlet.Center.y),
            asuint(meshlet.Center.z),
            asuint(meshlet.Radius));
        MeshletsOut[(index * 3u) + 1u] = uint4(
            asuint(meshlet.ConeAxis.x),
            asuint(meshlet.ConeAxis.y),
            asuint(meshlet.ConeAxis.z),
            asuint(meshlet.ConeCutoff));
        MeshletsOut[(index * 3u) + 2u] = uint4(
            meshlet.VertexOffset,
            meshlet.FirstTriangle,
            packedCounts,
            0u);
    }

    if (index < meshletVertexCount)
    {
        MeshletVerticesOut[index] = LoadMeshletVertex(MeshletVertices, index, index32Bit);
    }

    if (index < meshletTriangleCount)
    {
        const uint3 tri = LoadMeshletTriangle(MeshletTriangles, index);
        MeshletTrianglesOut[index] = uint4(tri.x, tri.y, tri.z, 0u);
    }
}
