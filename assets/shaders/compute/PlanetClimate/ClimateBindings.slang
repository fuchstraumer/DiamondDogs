implementing ClimateSphere;
import LodestoneAttributes;

// Per-level solver uniforms. Never named Params (Lodestone reserves Params for push constants).
struct ClimateSolverUniforms
{
    uint CellCount;
    uint CoarseCellCount;
    uint StencilSize;       // 4 or 8
    uint Flags;             // bit 0: UseActiveMask, bit 1: SharedOffDiagonal, bit 2: AluHealpixNbr, bit 3: FineAluHealpixNbr

    float CoarseOffScale;   // 0.5 for EBM, 1.0 for LFPM
    float JacobiOmega;      // damped Jacobi relaxation factor (e.g. 0.8)
    uint PartialCount;      // ceil(CellCount / 256)
    uint Order;
};

internal static const uint k_FlagUseActiveMask = 1u;
internal static const uint k_FlagSharedOffDiagonal = 2u;
internal static const uint k_FlagAluHealpixNbr = 4u;
internal static const uint k_FlagFineAluHealpixNbr = 8u;
internal static const float k_ClimateTinyEps = 1e-30f;

internal uint HealpixOrderFromCellCount(uint cell_count)
{
    return firstbithigh(cell_count / 12u) >> 1u;
}

internal uint HealpixCompactBits(uint bits)
{
    uint x = bits & 0x55555555u;
    x = (x | (x >> 1u)) & 0x33333333u;
    x = (x | (x >> 2u)) & 0x0F0F0F0Fu;
    x = (x | (x >> 4u)) & 0x00FF00FFu;
    x = (x | (x >> 8u)) & 0x0000FFFFu;
    return x;
}

internal uint HealpixSpreadBits(uint bits)
{
    uint x = bits & 0x0000FFFFu;
    x = (x | (x << 8u)) & 0x00FF00FFu;
    x = (x | (x << 4u)) & 0x0F0F0F0Fu;
    x = (x | (x << 2u)) & 0x33333333u;
    x = (x | (x << 1u)) & 0x55555555u;
    return x;
}

// Canonical nested HEALPix 8-neighbor computation matching geo::HealpixNeighbors8.
// Missing polar-adjacent diagonals return self (index) so gathers stay in bounds.
internal void HealpixNeighbors8(uint index, uint order, out uint4 out_n03, out uint4 out_n47)
{
    static const uint k_EvenBits = 0x55555555u;
    static const uint k_OddBits = 0xAAAAAAAAu;

    const uint inFaceMask = (1u << (2u * order)) - 1u;
    const uint x = index & inFaceMask & k_EvenBits;
    const uint y = index & inFaceMask & k_OddBits;

    // Fast path for face-interior cells (~98.4% at order 8): pure bit-twiddling, zero table lookups.
    if (x != 0u && y != 0u && x != (inFaceMask & k_EvenBits) && y != (inFaceMask & k_OddBits))
    {
        const uint base = index & ~inFaceMask;
        const uint west = (x - 1u) & k_EvenBits;
        const uint east = ((x | k_OddBits) + 1u) & k_EvenBits;
        const uint south = (y - 1u) & k_OddBits;
        const uint north = ((y | k_EvenBits) + 1u) & k_OddBits;

        out_n03 = uint4(base | west | y,
                        base | west | north,
                        base | x | north,
                        base | east | north);
        out_n47 = uint4(base | east | y,
                        base | east | south,
                        base | x | south,
                        base | west | south);
        return;
    }

    static const int k_DeltaX[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
    static const int k_DeltaY[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
    static const int k_AdjFace[9 * 12] =
    {
        8, 9, 10, 11, -1, -1, -1, -1, 10, 11, 8, 9,
        5, 6, 7, 4, 8, 9, 10, 11, 9, 10, 11, 8,
        -1, -1, -1, -1, 5, 6, 7, 4, -1, -1, -1, -1,
        4, 5, 6, 7, 11, 8, 9, 10, 11, 8, 9, 10,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
        1, 2, 3, 0, 0, 1, 2, 3, 5, 6, 7, 4,
        -1, -1, -1, -1, 7, 4, 5, 6, -1, -1, -1, -1,
        3, 0, 1, 2, 3, 0, 1, 2, 4, 5, 6, 7,
        2, 3, 0, 1, -1, -1, -1, -1, 0, 1, 2, 3
    };
    static const int k_SeamMask[9 * 3] =
    {
        0, 0, 3,
        0, 0, 6,
        0, 0, 0,
        0, 0, 5,
        0, 0, 0,
        5, 0, 0,
        0, 0, 0,
        6, 0, 0,
        3, 0, 0
    };

    const uint shift = 2u * order;
    const int nside = int(1u << order);
    const int lastInFace = nside - 1;
    const uint face = index >> shift;
    const uint inFace = index & inFaceMask;
    const int px = int(HealpixCompactBits(inFace));
    const int py = int(HealpixCompactBits(inFace >> 1u));
    const int zone = int(face >> 2u);

    uint res[8];

    [unroll]
    for (uint dir = 0u; dir < 8u; ++dir)
    {
        int nx = px + k_DeltaX[dir];
        int ny = py + k_DeltaY[dir];
        int xOff = 0;
        int yOff = 0;

        if (nx < 0)
        {
            nx += nside;
            xOff = -1;
        }
        else if (nx >= nside)
        {
            nx -= nside;
            xOff = 1;
        }

        if (ny < 0)
        {
            ny += nside;
            yOff = -1;
        }
        else if (ny >= nside)
        {
            ny -= nside;
            yOff = 1;
        }

        const int seam = (xOff + 1) + 3 * (yOff + 1);
        const int neighborFace = k_AdjFace[seam * 12 + int(face)];

        if (neighborFace < 0)
        {
            res[dir] = index;
            continue;
        }

        const int mask = k_SeamMask[seam * 3 + zone];

        if ((mask & 1) != 0)
        {
            nx = lastInFace - nx;
        }

        if ((mask & 2) != 0)
        {
            ny = lastInFace - ny;
        }

        if ((mask & 4) != 0)
        {
            const int tmp = nx;
            nx = ny;
            ny = tmp;
        }

        const uint nbInFace = HealpixSpreadBits(uint(nx)) | (HealpixSpreadBits(uint(ny)) << 1u);
        res[dir] = (uint(neighborFace) << shift) | nbInFace;
    }

    out_n03 = uint4(res[0], res[1], res[2], res[3]);
    out_n47 = uint4(res[4], res[5], res[6], res[7]);
}

internal void ReorderOffToHealpix(uint index,
                                  uint order,
                                  uint4 in_n03,
                                  uint4 in_n47,
                                  float4 in_o03,
                                  float4 in_o47,
                                  out float4 out_o03,
                                  out float4 out_o47)
{
    uint4 h03;
    uint4 h47;
    HealpixNeighbors8(index, order, h03, h47);

    float dst[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    [unroll]
    for (uint s = 0u; s < 8u; ++s)
    {
        const float w = (s < 4u) ? in_o03[s] : in_o47[s - 4u];

        if (w == 0.0f)
        {
            continue;
        }

        const uint nb = (s < 4u) ? in_n03[s] : in_n47[s - 4u];
        bool placed = false;

        [unroll]
        for (uint d = 0u; d < 8u; ++d)
        {
            const uint hnb = (d < 4u) ? h03[d] : h47[d - 4u];

            if (!placed && hnb == nb)
            {
                dst[d] += w;
                placed = true;
            }
        }
    }

    out_o03 = float4(dst[0], dst[1], dst[2], dst[3]);
    out_o47 = float4(dst[4], dst[5], dst[6], dst[7]);
}

internal void LoadLevelNeighbors(uint idx, uint stencil, out uint4 out_n03, out uint4 out_n47)
{
    if ((SolverUniforms.Flags & k_FlagAluHealpixNbr) != 0u)
    {
        HealpixNeighbors8(idx, SolverUniforms.Order, out_n03, out_n47);
    }
    else
    {
        out_n03 = Nbr03In[idx];
        out_n47 = (stencil > 4u) ? Nbr47In[idx] : uint4(0u, 0u, 0u, 0u);
    }
}

internal void LoadFineNeighbors(uint fs, uint stencil, out uint4 out_n03, out uint4 out_n47)
{
    if ((SolverUniforms.Flags & k_FlagFineAluHealpixNbr) != 0u)
    {
        HealpixNeighbors8(fs, SolverUniforms.Order + 1u, out_n03, out_n47);
    }
    else
    {
        out_n03 = FineNbr03In[fs];
        out_n47 = (stencil > 4u) ? FineNbr47In[fs] : uint4(0u, 0u, 0u, 0u);
    }
}

internal float4 UnpackHalf4(uint2 packed)
{
    return float4(f16tof32(packed.x),
                  f16tof32(packed.x >> 16u),
                  f16tof32(packed.y),
                  f16tof32(packed.y >> 16u));
}

internal uint2 PackHalf4(float4 v)
{
    return uint2(f32tof16(v.x) | (f32tof16(v.y) << 16u),
                 f32tof16(v.z) | (f32tof16(v.w) << 16u));
}

// Uniform buffer per level: BindByName maps to "<level prefix>SolverUniforms".
ConstantBuffer<ClimateSolverUniforms> SolverUniforms;

// =============================================================================
// Scalar operator & MG level buffers (prefix "Climate.S." / "Climate.S.L{k}.")
// =============================================================================
[ls_resource_tags("SameAs:Diag")]
StructuredBuffer<float> ScalarDiagIn;
[ls_resource_tags("Access:WriteOnly SameAs:Diag")]
RWStructuredBuffer<float> ScalarDiagOut;

[ls_resource_tags("SameAs:Nbr03")]
StructuredBuffer<uint4> Nbr03In;
[ls_resource_tags("Access:WriteOnly SameAs:Nbr03")]
RWStructuredBuffer<uint4> Nbr03Out;

[ls_resource_tags("SameAs:Nbr47")]
StructuredBuffer<uint4> Nbr47In;
[ls_resource_tags("Access:WriteOnly SameAs:Nbr47")]
RWStructuredBuffer<uint4> Nbr47Out;

[ls_resource_tags("SameAs:Off03")]
StructuredBuffer<float4> ScalarOff03In;
[ls_resource_tags("Access:WriteOnly SameAs:Off03")]
RWStructuredBuffer<float4> ScalarOff03Out;

[ls_resource_tags("SameAs:Off47")]
StructuredBuffer<float4> ScalarOff47In;
[ls_resource_tags("Access:WriteOnly SameAs:Off47")]
RWStructuredBuffer<float4> ScalarOff47Out;

// Row-scaled fp16 off-diagonals for smoother & fused residual+restrict (8 halves in uint4).
[ls_resource_tags("SameAs:OffH")]
StructuredBuffer<uint4> ScalarOffHIn;
[ls_resource_tags("Access:WriteOnly SameAs:OffH")]
RWStructuredBuffer<uint4> ScalarOffHOut;

[ls_resource_tags("SameAs:RowScale")]
StructuredBuffer<float> ScalarRowScaleIn;
[ls_resource_tags("Access:WriteOnly SameAs:RowScale")]
RWStructuredBuffer<float> ScalarRowScaleOut;

// Active mask (1 = active, 0 = Dirichlet land excluded from coarse aggregation).
[ls_resource_tags("SameAs:ActiveMask")]
StructuredBuffer<uint> ActiveMaskIn;
[ls_resource_tags("Access:WriteOnly SameAs:ActiveMask")]
RWStructuredBuffer<uint> ActiveMaskOut;

// Per-level MG vectors (explicit src/dst slots prevent read/write alias conflicts).
[ls_resource_tags("SameAs:MgB")]
StructuredBuffer<float> ScalarMgBIn;
[ls_resource_tags("Access:WriteOnly SameAs:MgB")]
RWStructuredBuffer<float> ScalarMgBOut;

StructuredBuffer<float> ScalarVecSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ScalarVecDstOut;
RWStructuredBuffer<float> ScalarVecRW;

// Cross-level scalar bindings (bound explicitly by ClimateGpuOps).
StructuredBuffer<float> FineScalarDiagIn;
StructuredBuffer<uint4> FineNbr03In;
StructuredBuffer<uint4> FineNbr47In;
StructuredBuffer<float4> FineScalarOff03In;
StructuredBuffer<float4> FineScalarOff47In;
StructuredBuffer<uint4> FineScalarOffHIn;
StructuredBuffer<float> FineScalarRowScaleIn;
StructuredBuffer<uint> FineActiveMaskIn;
StructuredBuffer<float> FineScalarMgBIn;
StructuredBuffer<float> FineScalarMgXIn;
StructuredBuffer<float> CoarseScalarMgXIn;

// =============================================================================
// 2x2 Block operator & MG level buffers (prefix "Climate.B." / "Climate.B.L{k}.")
// =============================================================================
// (D00, D01, D10, D11) packed per cell; 2x2 inverse is recomputed in registers during smoothing.
[ls_resource_tags("SameAs:Diag")]
StructuredBuffer<float4> BlockDiagIn;
[ls_resource_tags("Access:WriteOnly SameAs:Diag")]
RWStructuredBuffer<float4> BlockDiagOut;

[ls_resource_tags("SameAs:Off00_03")]
StructuredBuffer<float4> BlockOff00_03In;
[ls_resource_tags("Access:WriteOnly SameAs:Off00_03")]
RWStructuredBuffer<float4> BlockOff00_03Out;

[ls_resource_tags("SameAs:Off00_47")]
StructuredBuffer<float4> BlockOff00_47In;
[ls_resource_tags("Access:WriteOnly SameAs:Off00_47")]
RWStructuredBuffer<float4> BlockOff00_47Out;

[ls_resource_tags("SameAs:Off11_03")]
StructuredBuffer<float4> BlockOff11_03In;
[ls_resource_tags("Access:WriteOnly SameAs:Off11_03")]
RWStructuredBuffer<float4> BlockOff11_03Out;

[ls_resource_tags("SameAs:Off11_47")]
StructuredBuffer<float4> BlockOff11_47In;
[ls_resource_tags("Access:WriteOnly SameAs:Off11_47")]
RWStructuredBuffer<float4> BlockOff11_47Out;

[ls_resource_tags("SameAs:Off00H")]
StructuredBuffer<uint4> BlockOff00HIn;
[ls_resource_tags("Access:WriteOnly SameAs:Off00H")]
RWStructuredBuffer<uint4> BlockOff00HOut;

[ls_resource_tags("SameAs:Off11H")]
StructuredBuffer<uint4> BlockOff11HIn;
[ls_resource_tags("Access:WriteOnly SameAs:Off11H")]
RWStructuredBuffer<uint4> BlockOff11HOut;

[ls_resource_tags("SameAs:RowScale")]
StructuredBuffer<float2> BlockRowScaleIn;
[ls_resource_tags("Access:WriteOnly SameAs:RowScale")]
RWStructuredBuffer<float2> BlockRowScaleOut;

[ls_resource_tags("SameAs:MgB")]
StructuredBuffer<float2> BlockMgBIn;
[ls_resource_tags("Access:WriteOnly SameAs:MgB")]
RWStructuredBuffer<float2> BlockMgBOut;

StructuredBuffer<float2> BlockVecSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> BlockVecDstOut;
RWStructuredBuffer<float2> BlockVecRW;

// Cross-level block2 bindings (bound explicitly by ClimateGpuOps).
StructuredBuffer<float4> FineBlockDiagIn;
StructuredBuffer<float4> FineBlockOff00_03In;
StructuredBuffer<float4> FineBlockOff00_47In;
StructuredBuffer<float4> FineBlockOff11_03In;
StructuredBuffer<float4> FineBlockOff11_47In;
StructuredBuffer<uint4> FineBlockOff00HIn;
StructuredBuffer<uint4> FineBlockOff11HIn;
StructuredBuffer<float2> FineBlockRowScaleIn;
StructuredBuffer<float2> FineBlockMgBIn;
StructuredBuffer<float2> FineBlockMgXIn;
StructuredBuffer<float2> CoarseBlockMgXIn;

// =============================================================================
// Shared coarsest inverse, BiCGStab vectors, outer Dekker state, and reductions
// =============================================================================
[ls_resource_tags("Access:WriteOnly SameAs:DirectInverse")]
RWStructuredBuffer<float> DirectInverseOut;
[ls_resource_tags("SameAs:DirectInverse")]
StructuredBuffer<float> DirectInverseIn;

[ls_resource_tags("SameAs:BicgScalars")]
RWStructuredBuffer<float> BicgScalarsRW;
[ls_resource_tags("SameAs:BicgScalars")]
StructuredBuffer<float> BicgScalarsIn;

// Compensated Dekker double-float dot product partials.
[ls_resource_tags("Access:WriteOnly SameAs:PartialDot")]
RWStructuredBuffer<float2> PartialDotOut;
[ls_resource_tags("SameAs:PartialDot")]
StructuredBuffer<float2> PartialDotIn;

// Generic dot-product input slots (bound per pass).
StructuredBuffer<float> ScalarDotAIn;
StructuredBuffer<float> ScalarDotBIn;
StructuredBuffer<float2> BlockDotAIn;
StructuredBuffer<float2> BlockDotBIn;

// BiCGStab fine-level vectors (scalar).
[ls_resource_tags("SameAs:BiR")]
StructuredBuffer<float> ScalarBiRIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiR")]
RWStructuredBuffer<float> ScalarBiROut;
[ls_resource_tags("SameAs:BiV")]
StructuredBuffer<float> ScalarBiVIn;
[ls_resource_tags("SameAs:BiP")]
RWStructuredBuffer<float> ScalarBiPRW;
[ls_resource_tags("SameAs:BiS")]
StructuredBuffer<float> ScalarBiSIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiS")]
RWStructuredBuffer<float> ScalarBiSOut;
[ls_resource_tags("SameAs:BiT")]
StructuredBuffer<float> ScalarBiTIn;
[ls_resource_tags("SameAs:BiPh")]
StructuredBuffer<float> ScalarBiPhIn;
[ls_resource_tags("SameAs:BiSh")]
StructuredBuffer<float> ScalarBiShIn;
[ls_resource_tags("SameAs:BiX")]
RWStructuredBuffer<float> ScalarBiXRW;
[ls_resource_tags("SameAs:BiX")]
StructuredBuffer<float> ScalarBiXIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiX")]
RWStructuredBuffer<float> ScalarBiXOut;
[ls_resource_tags("Access:WriteOnly SameAs:BiB")]
RWStructuredBuffer<float> ScalarBiBOut;

// Outer Dekker double-float solution and RHS (scalar).
[ls_resource_tags("SameAs:OuterX")]
RWStructuredBuffer<float2> ScalarOuterXRW;
[ls_resource_tags("SameAs:OuterX")]
StructuredBuffer<float2> ScalarOuterXIn;
[ls_resource_tags("SameAs:OuterB")]
StructuredBuffer<float> ScalarOuterBIn;
[ls_resource_tags("Access:WriteOnly SameAs:OuterB")]
RWStructuredBuffer<float> ScalarOuterBOut;

// BiCGStab fine-level vectors (2x2 block).
[ls_resource_tags("SameAs:BiR")]
StructuredBuffer<float2> BlockBiRIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiR")]
RWStructuredBuffer<float2> BlockBiROut;
[ls_resource_tags("SameAs:BiV")]
StructuredBuffer<float2> BlockBiVIn;
[ls_resource_tags("SameAs:BiP")]
RWStructuredBuffer<float2> BlockBiPRW;
[ls_resource_tags("SameAs:BiS")]
StructuredBuffer<float2> BlockBiSIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiS")]
RWStructuredBuffer<float2> BlockBiSOut;
[ls_resource_tags("SameAs:BiT")]
StructuredBuffer<float2> BlockBiTIn;
[ls_resource_tags("SameAs:BiPh")]
StructuredBuffer<float2> BlockBiPhIn;
[ls_resource_tags("SameAs:BiSh")]
StructuredBuffer<float2> BlockBiShIn;
[ls_resource_tags("SameAs:BiX")]
RWStructuredBuffer<float2> BlockBiXRW;
[ls_resource_tags("SameAs:BiX")]
StructuredBuffer<float2> BlockBiXIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiX")]
RWStructuredBuffer<float2> BlockBiXOut;
[ls_resource_tags("Access:WriteOnly SameAs:BiB")]
RWStructuredBuffer<float2> BlockBiBOut;

// Outer Dekker double-float solution (x0_hi, x0_lo, x1_hi, x1_lo) and RHS (2x2 block).
[ls_resource_tags("SameAs:OuterX")]
RWStructuredBuffer<float4> BlockOuterXRW;
[ls_resource_tags("SameAs:OuterX")]
StructuredBuffer<float4> BlockOuterXIn;
[ls_resource_tags("SameAs:OuterB")]
StructuredBuffer<float2> BlockOuterBIn;
[ls_resource_tags("Access:WriteOnly SameAs:OuterB")]
RWStructuredBuffer<float2> BlockOuterBOut;
