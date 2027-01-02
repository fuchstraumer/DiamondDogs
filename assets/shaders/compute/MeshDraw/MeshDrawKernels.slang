module MeshDrawKernels;
import LodestoneAttributes;
import LodestoneBuffers;
import ddMeshDecode;
import MeshDrawCommon;

// 5-pass compute index buffer culling and emission kernels:
//   ClearCountersCS   : resets atomic counters to 0.
//   CullInstancesCS   : Pass 1 - frustum-culls instances, selects LOD, emits <=64-meshlet chunks.
//   PrepMeshletArgsCS : writes 2D indirect dispatch args for Pass 2 from ChunkCount.
//   CullMeshletsCS    : Pass 2 - sphere/cone culls meshlets, enforces budget/slot cap, emits VisibleMeshlets.
//   BuildDrawArgsCS   : Pass 3 - prefix-sums 12 bins, writes 12 indexed draw args + Pass 4 / mesh dispatch args.
//   WriteIndicesCS    : Pass 4 - emits UInt32 (visibleSlot << 6) | localVertex indices with mirror swap.

uniform ReadBuffer<MeshDrawViewParams> ViewParams;
uniform ReadBuffer<MeshPartRecord> Parts;
uniform ReadBuffer<MeshLodRecord> Lods;
uniform ReadBuffer<InstanceRecord> Instances;
uniform ReadBuffer<uint> MaterialTable;
uniform ReadBuffer<uint> MeshletsHeap;
uniform ReadBuffer<uint> MeshletTrianglesHeap;

uniform ReadWriteBuffer<uint> Counters;
uniform ReadWriteBuffer<ChunkRecord> Chunks;
uniform ReadWriteBuffer<VisibleMeshletRecord> VisibleMeshlets;
uniform ReadWriteBuffer<uint> DispatchArgs; // 0: Pass 2 (3 uints), 3: Pass 4 (3 uints), 6: Mesh draw (3 uints)
uniform ReadWriteBuffer<uint> DrawArgs;     // 12 * 5 uints (20 bytes each)
uniform ReadWriteBuffer<uint> Indices;

[shader("compute")]
[numthreads(32, 1, 1)]
void ClearCountersCS(uint3 thread_id : SV_DispatchThreadID)
{
    const uint idx = thread_id.x;

    if (idx < 32u)
    {
        Counters[idx] = 0u;
    }

    if (idx < 9u)
    {
        DispatchArgs[idx] = 0u;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullInstancesCS(uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID)
{
    const MeshDrawViewParams params = ViewParams[0];
    const uint groupSlot = (group_id.y * k_MaxDispatchX) + group_id.x;
    const uint instanceIndex = (groupSlot * 64u) + group_thread_id.x;

    if (instanceIndex >= params.InstanceCount)
    {
        return;
    }

    const InstanceRecord inst = Instances[instanceIndex];
    const float3 scales = AxisScales(inst);
    const float maxScale = MaxAxisScale(scales);
    const float3 worldCenter = TransformPoint(inst, inst.LocalSphere.xyz);
    const float worldRadius = inst.LocalSphere.w * maxScale;

    if (!IsSphereInsideFrustum(params, worldCenter, worldRadius))
    {
        return;
    }

    const bool isOrtho = (params.Flags & k_ViewFlagOrthoView) != 0u;
    const float dist = max(length(worldCenter) - worldRadius, 0.001f);

    for (uint localPart = 0u; localPart < inst.PartCount; ++localPart)
    {
        const uint partIndex = inst.FirstPart + localPart;
        const MeshPartRecord part = Parts[partIndex];

        if (part.LodCount == 0u)
        {
            continue;
        }

        uint chosenLod = 0u;

        if ((params.Flags & k_ViewFlagForceLod) != 0u)
        {
            chosenLod = min(params.ForcedLod, part.LodCount - 1u);
        }
        else
        {
            // Select coarsest LOD whose projected error stays within MaxLodErrorPixels.
            for (uint lodIdx = 0u; lodIdx < part.LodCount; ++lodIdx)
            {
                const MeshLodRecord lod = Lods[part.FirstLod + lodIdx];
                const float scaledError = (lod.SimplificationError * maxScale) * params.LodErrorScale;
                const float projectedError = isOrtho ? scaledError : (scaledError / dist);

                if (projectedError <= params.MaxLodErrorPixels)
                {
                    chosenLod = lodIdx;
                }
            }
        }

        const MeshLodRecord selectedLod = Lods[part.FirstLod + chosenLod];
        const uint totalMeshlets = selectedLod.MeshletCount;
        uint offset = 0u;

        while (offset < totalMeshlets)
        {
            const uint count = min(totalMeshlets - offset, 64u);
            uint chunkSlot = 0u;
            InterlockedAdd(Counters[k_CounterChunkCount], 1u, chunkSlot);

            if (chunkSlot < params.MaxChunks)
            {
                ChunkRecord chunk;
                chunk.InstanceIndex = instanceIndex;
                chunk.PartIndex = partIndex;
                chunk.FirstMeshlet = part.MeshletBase + selectedLod.FirstMeshlet + offset;
                chunk.Count = count;
                Chunks[chunkSlot] = chunk;
            }
            else
            {
                uint dummy = 0u;
                InterlockedAdd(Counters[k_CounterDroppedCount], count, dummy);
            }

            offset += count;
        }
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void PrepMeshletArgsCS(uint3 thread_id : SV_DispatchThreadID)
{
    const MeshDrawViewParams params = ViewParams[0];
    const uint chunkCount = min(Counters[k_CounterChunkCount], params.MaxChunks);

    if (chunkCount == 0u)
    {
        DispatchArgs[0] = 0u;
        DispatchArgs[1] = 0u;
        DispatchArgs[2] = 1u;
        return;
    }

    const uint groupsX = min(chunkCount, k_MaxDispatchX);
    const uint groupsY = (chunkCount + k_MaxDispatchX - 1u) / k_MaxDispatchX;
    DispatchArgs[0] = groupsX;
    DispatchArgs[1] = groupsY;
    DispatchArgs[2] = 1u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullMeshletsCS(uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID)
{
    const MeshDrawViewParams params = ViewParams[0];
    const uint chunkCount = min(Counters[k_CounterChunkCount], params.MaxChunks);
    const uint chunkSlot = (group_id.y * k_MaxDispatchX) + group_id.x;

    if (chunkSlot >= chunkCount)
    {
        return;
    }

    const ChunkRecord chunk = Chunks[chunkSlot];
    const uint localIdx = group_thread_id.x;

    if (localIdx >= chunk.Count)
    {
        return;
    }

    const uint meshletIndex = chunk.FirstMeshlet + localIdx;
    const DecodedMeshlet meshlet = LoadMeshlet(MeshletsHeap, meshletIndex);
    const InstanceRecord inst = Instances[chunk.InstanceIndex];
    const MeshPartRecord part = Parts[chunk.PartIndex];

    const uint partOffsetInInst = chunk.PartIndex - inst.FirstPart;
    const uint materialEntry = MaterialTable[inst.FirstMaterial + partOffsetInInst];
    const bool twoSided = IsTwoSided(materialEntry);
    const uint bin = ComputeBin(materialEntry);

    const float3 scales = AxisScales(inst);
    const float maxScale = MaxAxisScale(scales);
    const bool nonUniform = IsNonUniformScale(scales);
    const bool mirrored = Determinant3x3(inst) < 0.0f;

    const float3 worldCenter = TransformPoint(inst, meshlet.Center);
    const float worldRadius = meshlet.Radius * maxScale;

    if (!IsSphereInsideFrustum(params, worldCenter, worldRadius))
    {
        return;
    }

    const bool skipConeCull =
        ((params.Flags & k_ViewFlagDisableConeCull) != 0u) ||
        twoSided ||
        nonUniform ||
        mirrored ||
        (meshlet.ConeCutoff >= 127);

    if (!skipConeCull)
    {
        const float3 localConeAxis = float3(meshlet.ConeAxis) / 127.0f;
        const float axisLenSq = dot(localConeAxis, localConeAxis);

        if (axisLenSq > 1.0e-6f)
        {
            const float3 worldConeAxis = normalize(TransformVector(inst, localConeAxis));
            const float cutoff = float(meshlet.ConeCutoff) / 127.0f;

            if ((params.Flags & k_ViewFlagOrthoView) != 0u)
            {
                if (dot(worldConeAxis, params.CameraOrLightDir.xyz) >= cutoff)
                {
                    return;
                }
            }
            else
            {
                const float viewDist = length(worldCenter);

                if (dot(worldCenter, worldConeAxis) >= ((cutoff * viewDist) + worldRadius))
                {
                    return;
                }
            }
        }
    }

    const uint triCount = meshlet.TriangleCount;

    if (triCount == 0u)
    {
        return;
    }

    uint prevTris = 0u;
    InterlockedAdd(Counters[k_CounterTotalTriangles], triCount, prevTris);

    if ((triCount > params.TriangleBudget) || (prevTris > (params.TriangleBudget - triCount)))
    {
        uint dummy = 0u;
        InterlockedAdd(Counters[k_CounterDroppedCount], 1u, dummy);
        return;
    }

    const uint maxVisible = min(params.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);
    uint visibleSlot = 0u;
    InterlockedAdd(Counters[k_CounterVisibleMeshletCount], 1u, visibleSlot);

    if (visibleSlot >= maxVisible)
    {
        uint dummy = 0u;
        InterlockedAdd(Counters[k_CounterDroppedCount], 1u, dummy);
        return;
    }

    uint firstTriInBin = 0u;
    InterlockedAdd(Counters[k_CounterBinTrianglesBase + bin], triCount, firstTriInBin);

    VisibleMeshletRecord rec;
    rec.InstanceIndex = chunk.InstanceIndex;
    rec.MeshletIndex = meshletIndex;
    rec.BinAndPart = (bin << 28u) | (chunk.PartIndex & 0x0FFFFFFFu);
    rec.FirstTriangleInBin = firstTriInBin;
    VisibleMeshlets[visibleSlot] = rec;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void BuildDrawArgsCS(uint3 thread_id : SV_DispatchThreadID)
{
    const MeshDrawViewParams params = ViewParams[0];
    uint runningIndex = 0u;

    for (uint bin = 0u; bin < k_BinCount; ++bin)
    {
        const uint triCount = Counters[k_CounterBinTrianglesBase + bin];
        const uint indexCount = triCount * 3u;
        Counters[k_CounterBinFirstIndexBase + bin] = runningIndex;

        const uint argBase = bin * 5u;
        DrawArgs[argBase + 0u] = indexCount;
        DrawArgs[argBase + 1u] = 1u;
        DrawArgs[argBase + 2u] = runningIndex;
        DrawArgs[argBase + 3u] = 0u;
        DrawArgs[argBase + 4u] = 0u;

        runningIndex += indexCount;
    }

    const uint maxVisible = min(params.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);
    const uint visibleCount = min(Counters[k_CounterVisibleMeshletCount], maxVisible);

    if (visibleCount == 0u)
    {
        DispatchArgs[3] = 0u;
        DispatchArgs[4] = 0u;
        DispatchArgs[5] = 1u;
        DispatchArgs[6] = 0u;
        DispatchArgs[7] = 0u;
        DispatchArgs[8] = 1u;
        return;
    }

    const uint groupsX = min(visibleCount, k_MaxDispatchX);
    const uint groupsY = (visibleCount + k_MaxDispatchX - 1u) / k_MaxDispatchX;

    // Pass 4 dispatch args (byte offset 12)
    DispatchArgs[3] = groupsX;
    DispatchArgs[4] = groupsY;
    DispatchArgs[5] = 1u;

    // Mesh shader dispatch args (byte offset 24)
    DispatchArgs[6] = groupsX;
    DispatchArgs[7] = groupsY;
    DispatchArgs[8] = 1u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void WriteIndicesCS(uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID)
{
    const MeshDrawViewParams params = ViewParams[0];
    const uint maxVisible = min(params.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);
    const uint visibleCount = min(Counters[k_CounterVisibleMeshletCount], maxVisible);
    const uint visibleSlot = (group_id.y * k_MaxDispatchX) + group_id.x;

    if (visibleSlot >= visibleCount)
    {
        return;
    }

    const VisibleMeshletRecord rec = VisibleMeshlets[visibleSlot];
    const uint bin = rec.BinAndPart >> 28u;
    const uint partIndex = rec.BinAndPart & 0x0FFFFFFFu;

    const MeshPartRecord part = Parts[partIndex];
    const InstanceRecord inst = Instances[rec.InstanceIndex];
    const DecodedMeshlet meshlet = LoadMeshlet(MeshletsHeap, rec.MeshletIndex);

    const bool mirrored = (Determinant3x3(inst) < 0.0f) &&
                          ((params.Flags & k_ViewFlagDisableMirroredSwap) == 0u);

    const uint binFirstIndex = Counters[k_CounterBinFirstIndexBase + bin];
    const uint indexBase = visibleSlot << 6u;

    for (uint localTri = group_thread_id.x; localTri < meshlet.TriangleCount; localTri += 64u)
    {
        uint3 tri = LoadMeshletTriangle(MeshletTrianglesHeap,
                                        part.MeshletTriBase + meshlet.FirstTriangle + localTri);

        if (mirrored)
        {
            const uint tmp = tri.y;
            tri.y = tri.z;
            tri.z = tmp;
        }

        const uint outBase = binFirstIndex + (3u * (rec.FirstTriangleInBin + localTri));
        Indices[outBase + 0u] = indexBase | tri.x;
        Indices[outBase + 1u] = indexBase | tri.y;
        Indices[outBase + 2u] = indexBase | tri.z;
    }
}
