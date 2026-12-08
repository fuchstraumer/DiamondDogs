implementing Quadtree;
import LodestoneAttributes;
import LodestoneShims;

// Write to VkDrawMeshTasksIndirectCommandEXT, not indirect args
[ls_axis_boolean][ls_axis_kind("capability")]
extern static const bool QUADTREE_USE_MESH_SHADERS = false;

[ls_axis_boolean][ls_axis_kind("capability")]
extern static const bool QUADTREE_USE_WAVE_OPS = true;

[ls_axis_values("16, 32, 64, 128")][ls_axis_kind("tuning")][ls_axis_active_when("QUADTREE_USE_WAVE_OPS==1")]
extern static const uint QUADTREE_WAVE_SIZE = 32u;

internal struct DrawIndexedIndirectData
{
    uint IndexCount;
    uint InstanceCount;
    uint FirstIndex;
    int  VertexOffset;
    uint FirstInstance;
};

internal struct IndirectDispatchData
{
    uint GroupCountX;
    uint GroupCountY;
    uint GroupCountZ;
};

public struct QuadtreePushConstants
{
    public uint CurrentLevel;
};

public struct OceanPatchVertex
{
    public float2 GridUv;
};

public struct OceanCdlodPatch
{
    public float2 WorldOriginXz;
    public float PatchScale;
    public uint LodAndEdgeMask;
    // todo-asap: Cut these last four fields, bc morphing is constant
    // and can come from a baked constant buffer, a UBO, or a push constant
    public float MorphStart;
    public float InvMorphRange;
    public float2 Padding;
};

public extern struct SelectedPatchesRwBuffer : IReadWriteBuffer<OceanCdlodPatch>;

public SelectedPatchesRwBuffer SelectedPatches;

public struct OceanQuadtreeParams
{
    public float4 FrustumPlanes[6];
    public float3 CameraPosition;
    public float WorldExtent;
    public float2 RootCenter;
    public float MaxWaveHeight;
    public float MorphStartRatio;
    public uint MaxLevel;
    public uint BaseGridCount;
    public float LodDistanceScale;
    public uint MaxNodes;
    public uint MaxSelectedPatches;
    public float PlanetRadius;
    public float InvPlanetRadius;
    public uint Pad;
};

public ConstantBuffer<OceanQuadtreeParams> QuadtreeParams;
public StructuredBuffer<uint> PrevNodes;
public RWStructuredBuffer<uint> CurrNodes;
[ls_element_count("32")]
public RWStructuredBuffer<uint> NodeCounts;

[ls_resource_role("IndirectDrawIndexed")][ls_element_count("1")]
internal RWStructuredBuffer<DrawIndexedIndirectData> IndirectDrawIndexedArgs;

[ls_resource_role("IndirectTask")][ls_element_count("3")]
internal RWStructuredBuffer<IndirectDispatchData> IndirectTaskArgs;

[ls_element_count("256")]
internal RWStructuredBuffer<uint> SubtreeRoots;
[ls_resource_role("IndirectDispatch")][ls_element_count("1")]
internal RWStructuredBuffer<IndirectDispatchData> IndirectDispatchArgs;
