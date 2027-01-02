module MeshDrawCommon;
import LodestoneBuffers;
import ddMeshDecode;

// Shared structs and math helpers for the 5-pass compute index buffer meshlet renderer.

public static const uint k_BinCount = 12u;
public static const uint k_MaxDispatchX = 1024u;
public static const uint k_MaxLocalVertices = 64u;
public static const uint k_MaxLocalTriangles = 124u;
public static const uint k_MaxVisibleMeshletsLimit = 262144u; // (slot << 6) | local <= 2^24 - 1

public static const uint k_MaterialTwoSidedBit = 1u << 8u;

public static const uint k_ViewFlagDisableFrustumCull = 1u << 0u;
public static const uint k_ViewFlagDisableConeCull = 1u << 1u;
public static const uint k_ViewFlagOrthoView = 1u << 2u;
public static const uint k_ViewFlagDisableMirroredSwap = 1u << 3u;
public static const uint k_ViewFlagForceLod = 1u << 4u;

public static const uint k_PartFlagIndex32Bit = 1u << 0u;
public static const uint k_PartFlagFullVertexLayout = 1u << 1u;

// Counter buffer word indices (32 uints = 128 bytes).
public static const uint k_CounterChunkCount = 0u;
public static const uint k_CounterVisibleMeshletCount = 1u;
public static const uint k_CounterTotalTriangles = 2u;
public static const uint k_CounterDroppedCount = 3u;
public static const uint k_CounterBinTrianglesBase = 4u;   // 12 uints: 4..15
public static const uint k_CounterBinFirstIndexBase = 16u; // 12 uints: 16..27

public struct MeshPartRecord
{
    public uint MeshletBase;
    public uint PositionBaseVertex;
    public uint AttributeBaseVertex;
    public uint MeshletVertexBase;
    public uint MeshletTriBase;
    public uint FirstLod;
    public uint LodCount;
    public uint Flags; // bit 0 = Index32Bit, bit 1 = FullVertexLayout
    public float3 Origin;
    public float Step;
    public float2 UvOrigin;
    public float2 UvExtent;
    public uint VertexOffset; // part's base vertex inside its mesh
    public uint IndexBase;    // base index in static index buffer (for Indexed path)
    public uint Pad0;
    public uint Pad1;
};

public struct MeshLodRecord
{
    public uint FirstIndex;
    public uint IndexCount;
    public uint FirstMeshlet; // relative to part.MeshletBase
    public uint MeshletCount;
    public float SimplificationError;
    public uint Reserved;
};

public struct InstanceRecord
{
    // 3x4 camera-relative affine transform:
    //   local X basis = Row0.xyz, local Y basis = Row1.xyz, local Z basis = Row2.xyz,
    //   translation   = (Row0.w, Row1.w, Row2.w).
    public float4 Row0;
    public float4 Row1;
    public float4 Row2;
    public float4 LocalSphere; // xyz = local center, w = radius
    public uint FirstPart;
    public uint PartCount;
    public uint FirstMaterial;
    public uint InstanceId;
};

public struct ChunkRecord
{
    public uint InstanceIndex;
    public uint PartIndex;
    public uint FirstMeshlet; // global meshlet index in MeshletsHeap
    public uint Count;        // 1..64
};

public struct VisibleMeshletRecord
{
    public uint InstanceIndex;
    public uint MeshletIndex;       // global meshlet index in MeshletsHeap
    public uint BinAndPart;         // (bin << 28) | (partIndex & 0x0FFFFFFF)
    public uint FirstTriangleInBin;
};

public struct DrawIndexedIndirectArgs
{
    public uint IndexCount;
    public uint InstanceCount;
    public uint FirstIndex;
    public int VertexOffset;
    public uint FirstInstance;
};

public struct DispatchIndirectArgs
{
    public uint GroupCountX;
    public uint GroupCountY;
    public uint GroupCountZ;
};

public struct MeshDrawViewParams
{
    public float4x4 ViewProj;
    public float4 FrustumPlanes[6];
    public float4 CameraOrLightDir; // xyz = normalized light dir for ortho views
    public float LodErrorScale;
    public float MaxLodErrorPixels;
    public uint InstanceCount;
    public uint MaxChunks;
    public uint MaxVisibleMeshlets;
    public uint TriangleBudget;
    public uint Flags;
    public uint ForcedLod;
    public uint Pad0;
    public uint Pad1;
    public uint Pad2;
    public uint Pad3;
};

public float3 TransformPoint(InstanceRecord inst, float3 p)
{
    const float3 translation = float3(inst.Row0.w, inst.Row1.w, inst.Row2.w);
    return (inst.Row0.xyz * p.x) + (inst.Row1.xyz * p.y) + (inst.Row2.xyz * p.z) + translation;
}

public float3 TransformVector(InstanceRecord inst, float3 v)
{
    return (inst.Row0.xyz * v.x) + (inst.Row1.xyz * v.y) + (inst.Row2.xyz * v.z);
}

public float3 PreciseTransformPoint(InstanceRecord inst, float3 p)
{
    precise float3 rx = inst.Row0.xyz * p.x;
    precise float3 ry = inst.Row1.xyz * p.y;
    precise float3 rz = inst.Row2.xyz * p.z;
    precise float3 t = float3(inst.Row0.w, inst.Row1.w, inst.Row2.w);
    precise float3 res = ((rx + ry) + rz) + t;
    return res;
}

public float Determinant3x3(InstanceRecord inst)
{
    return dot(inst.Row0.xyz, cross(inst.Row1.xyz, inst.Row2.xyz));
}

public float3 AxisScales(InstanceRecord inst)
{
    return float3(length(inst.Row0.xyz), length(inst.Row1.xyz), length(inst.Row2.xyz));
}

public float MaxAxisScale(float3 scales)
{
    return max(scales.x, max(scales.y, scales.z));
}

public bool IsNonUniformScale(float3 scales)
{
    const float maxS = MaxAxisScale(scales);
    const float minS = min(scales.x, min(scales.y, scales.z));
    return (maxS - minS) > (1.0e-4f * maxS);
}

public bool IsSphereInsideFrustum(MeshDrawViewParams params, float3 center, float radius)
{
    if ((params.Flags & k_ViewFlagDisableFrustumCull) != 0u)
    {
        return true;
    }

    [unroll]
    for (uint i = 0u; i < 6u; ++i)
    {
        const float4 plane = params.FrustumPlanes[i];
        const float dist = dot(plane.xyz, center) + plane.w;

        if (dist < -radius)
        {
            return false;
        }
    }

    return true;
}

public uint ComputeBin(uint material_entry)
{
    const uint matClass = material_entry & 0xFFu;
    const uint clampedClass = (matClass >= 1u && matClass <= 6u) ? (matClass - 1u) : 0u;
    const uint twoSided = ((material_entry & k_MaterialTwoSidedBit) != 0u) ? 1u : 0u;
    return (clampedClass * 2u) + twoSided;
}

public bool IsTwoSided(uint material_entry)
{
    return (material_entry & k_MaterialTwoSidedBit) != 0u;
}
