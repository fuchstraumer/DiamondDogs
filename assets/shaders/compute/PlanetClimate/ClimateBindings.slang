implementing ClimateSphere;
import LodestoneAttributes;
import LodestoneBuffers;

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
        out_n03 = ScalarLevel.Nbr03In[idx];
        out_n47 = (stencil > 4u) ? ScalarLevel.Nbr47In[idx] : uint4(0u, 0u, 0u, 0u);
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
        out_n03 = ScalarCross.FineNbr03[fs];
        out_n47 = (stencil > 4u) ? ScalarCross.FineNbr47[fs] : uint4(0u, 0u, 0u, 0u);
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
// Scalar operator, cross-level, and BiCGStab binding groups
// =============================================================================
struct ScalarLevelBuffers
{
    [ls_resource_tags("SameAs:Diag")]
    ReadBuffer<float> DiagIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Diag")]
    ReadWriteBuffer<float> DiagOut;

    [ls_resource_tags("SameAs:Nbr03")]
    ReadBuffer<uint4> Nbr03In;
    [ls_resource_tags("Access:WriteOnly SameAs:Nbr03")]
    ReadWriteBuffer<uint4> Nbr03Out;

    [ls_resource_tags("SameAs:Nbr47")]
    ReadBuffer<uint4> Nbr47In;
    [ls_resource_tags("Access:WriteOnly SameAs:Nbr47")]
    ReadWriteBuffer<uint4> Nbr47Out;

    [ls_resource_tags("SameAs:Off03")]
    ReadBuffer<float4> Off03In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off03")]
    ReadWriteBuffer<float4> Off03Out;

    [ls_resource_tags("SameAs:Off47")]
    ReadBuffer<float4> Off47In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off47")]
    ReadWriteBuffer<float4> Off47Out;

    [ls_resource_tags("SameAs:OffH")]
    ReadBuffer<uint4> OffHIn;
    [ls_resource_tags("Access:WriteOnly SameAs:OffH")]
    ReadWriteBuffer<uint4> OffHOut;

    [ls_resource_tags("SameAs:RowScale")]
    ReadBuffer<float> RowScaleIn;
    [ls_resource_tags("Access:WriteOnly SameAs:RowScale")]
    ReadWriteBuffer<float> RowScaleOut;

    [ls_resource_tags("SameAs:ActiveMask")]
    ReadBuffer<uint> ActiveMaskIn;
    [ls_resource_tags("Access:WriteOnly SameAs:ActiveMask")]
    ReadWriteBuffer<uint> ActiveMaskOut;

    [ls_resource_tags("SameAs:MgB")]
    ReadBuffer<float> MgBIn;
    [ls_resource_tags("Access:WriteOnly SameAs:MgB")]
    ReadWriteBuffer<float> MgBOut;

    ReadBuffer<float> VecSrcIn;
    [ls_resource_tags("Access:WriteOnly")]
    ReadWriteBuffer<float> VecDstOut;
    ReadWriteBuffer<float> VecRW;
};

struct ScalarCrossBuffers
{
    ReadBuffer<float> FineDiag;
    ReadBuffer<uint4> FineNbr03;
    ReadBuffer<uint4> FineNbr47;
    ReadBuffer<float4> FineOff03;
    ReadBuffer<float4> FineOff47;
    ReadBuffer<uint4> FineOffH;
    ReadBuffer<float> FineRowScale;
    ReadBuffer<uint> FineActiveMask;
    ReadBuffer<float> FineMgB;
    ReadBuffer<float> FineMgX;
    ReadBuffer<float> CoarseMgX;
};

struct BlockLevelBuffers
{
    [ls_resource_tags("SameAs:Diag")]
    ReadBuffer<float4> DiagIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Diag")]
    ReadWriteBuffer<float4> DiagOut;

    [ls_resource_tags("SameAs:Off00_03")]
    ReadBuffer<float4> Off00_03In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off00_03")]
    ReadWriteBuffer<float4> Off00_03Out;

    [ls_resource_tags("SameAs:Off00_47")]
    ReadBuffer<float4> Off00_47In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off00_47")]
    ReadWriteBuffer<float4> Off00_47Out;

    [ls_resource_tags("SameAs:Off11_03")]
    ReadBuffer<float4> Off11_03In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off11_03")]
    ReadWriteBuffer<float4> Off11_03Out;

    [ls_resource_tags("SameAs:Off11_47")]
    ReadBuffer<float4> Off11_47In;
    [ls_resource_tags("Access:WriteOnly SameAs:Off11_47")]
    ReadWriteBuffer<float4> Off11_47Out;

    [ls_resource_tags("SameAs:Off00H")]
    ReadBuffer<uint4> Off00HIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Off00H")]
    ReadWriteBuffer<uint4> Off00HOut;

    [ls_resource_tags("SameAs:Off11H")]
    ReadBuffer<uint4> Off11HIn;
    [ls_resource_tags("Access:WriteOnly SameAs:Off11H")]
    ReadWriteBuffer<uint4> Off11HOut;

    [ls_resource_tags("SameAs:RowScale")]
    ReadBuffer<float2> RowScaleIn;
    [ls_resource_tags("Access:WriteOnly SameAs:RowScale")]
    ReadWriteBuffer<float2> RowScaleOut;

    [ls_resource_tags("SameAs:MgB")]
    ReadBuffer<float2> MgBIn;
    [ls_resource_tags("Access:WriteOnly SameAs:MgB")]
    ReadWriteBuffer<float2> MgBOut;

    ReadBuffer<float2> VecSrcIn;
    [ls_resource_tags("Access:WriteOnly")]
    ReadWriteBuffer<float2> VecDstOut;
    ReadWriteBuffer<float2> VecRW;
};

struct BlockCrossBuffers
{
    ReadBuffer<float4> FineDiag;
    ReadBuffer<float4> FineOff00Lo;
    ReadBuffer<float4> FineOff00Hi;
    ReadBuffer<float4> FineOff11Lo;
    ReadBuffer<float4> FineOff11Hi;
    ReadBuffer<uint4> FineOff00H;
    ReadBuffer<uint4> FineOff11H;
    ReadBuffer<float2> FineRowScale;
    ReadBuffer<float2> FineMgB;
    ReadBuffer<float2> FineMgX;
    ReadBuffer<float2> CoarseMgX;
};

struct SolverSharedBuffers
{
    [ls_resource_tags("Access:WriteOnly SameAs:DirectInverse")]
    ReadWriteBuffer<float> DirectInverseOut;
    [ls_resource_tags("SameAs:DirectInverse")]
    ReadBuffer<float> DirectInverseIn;

    [ls_resource_tags("SameAs:BicgScalars")]
    ReadWriteBuffer<float> BicgScalarsRW;
    [ls_resource_tags("SameAs:BicgScalars")]
    ReadBuffer<float> BicgScalarsIn;

    [ls_resource_tags("Access:WriteOnly SameAs:PartialDot")]
    ReadWriteBuffer<float2> PartialDotOut;
    [ls_resource_tags("SameAs:PartialDot")]
    ReadBuffer<float2> PartialDotIn;

    ReadBuffer<float> ScalarDotAIn;
    ReadBuffer<float> ScalarDotBIn;
    ReadBuffer<float2> BlockDotAIn;
    ReadBuffer<float2> BlockDotBIn;
};

struct ScalarBicgBuffers
{
    [ls_resource_tags("SameAs:BiR")]
    ReadBuffer<float> BiRIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiR")]
    ReadWriteBuffer<float> BiROut;
    [ls_resource_tags("SameAs:BiR0")]
    ReadBuffer<float> BiR0In;
    [ls_resource_tags("SameAs:BiV")]
    ReadBuffer<float> BiVIn;
    [ls_resource_tags("SameAs:BiP")]
    ReadWriteBuffer<float> BiPRW;
    [ls_resource_tags("SameAs:BiS")]
    ReadBuffer<float> BiSIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiS")]
    ReadWriteBuffer<float> BiSOut;
    [ls_resource_tags("SameAs:BiT")]
    ReadBuffer<float> BiTIn;
    [ls_resource_tags("SameAs:BiPh")]
    ReadBuffer<float> BiPhIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiPh")]
    ReadWriteBuffer<float> BiPhOut;
    [ls_resource_tags("SameAs:BiSh")]
    ReadBuffer<float> BiShIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiSh")]
    ReadWriteBuffer<float> BiShOut;
    [ls_resource_tags("SameAs:BiX")]
    ReadWriteBuffer<float> BiXRW;
    [ls_resource_tags("SameAs:BiX")]
    ReadBuffer<float> BiXIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiX")]
    ReadWriteBuffer<float> BiXOut;
    [ls_resource_tags("Access:WriteOnly SameAs:BiB")]
    ReadWriteBuffer<float> BiBOut;

    [ls_resource_tags("SameAs:OuterX")]
    ReadWriteBuffer<float2> OuterXRW;
    [ls_resource_tags("SameAs:OuterX")]
    ReadBuffer<float2> OuterXIn;
    [ls_resource_tags("SameAs:OuterB")]
    ReadBuffer<float> OuterBIn;
    [ls_resource_tags("Access:WriteOnly SameAs:OuterB")]
    ReadWriteBuffer<float> OuterBOut;
};

struct BlockBicgBuffers
{
    [ls_resource_tags("SameAs:BiR")]
    ReadBuffer<float2> BiRIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiR")]
    ReadWriteBuffer<float2> BiROut;
    [ls_resource_tags("SameAs:BiR0")]
    ReadBuffer<float2> BiR0In;
    [ls_resource_tags("SameAs:BiV")]
    ReadBuffer<float2> BiVIn;
    [ls_resource_tags("SameAs:BiP")]
    ReadWriteBuffer<float2> BiPRW;
    [ls_resource_tags("SameAs:BiS")]
    ReadBuffer<float2> BiSIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiS")]
    ReadWriteBuffer<float2> BiSOut;
    [ls_resource_tags("SameAs:BiT")]
    ReadBuffer<float2> BiTIn;
    [ls_resource_tags("SameAs:BiPh")]
    ReadBuffer<float2> BiPhIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiPh")]
    ReadWriteBuffer<float2> BiPhOut;
    [ls_resource_tags("SameAs:BiSh")]
    ReadBuffer<float2> BiShIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiSh")]
    ReadWriteBuffer<float2> BiShOut;
    [ls_resource_tags("SameAs:BiX")]
    ReadWriteBuffer<float2> BiXRW;
    [ls_resource_tags("SameAs:BiX")]
    ReadBuffer<float2> BiXIn;
    [ls_resource_tags("Access:WriteOnly SameAs:BiX")]
    ReadWriteBuffer<float2> BiXOut;
    [ls_resource_tags("Access:WriteOnly SameAs:BiB")]
    ReadWriteBuffer<float2> BiBOut;

    [ls_resource_tags("SameAs:OuterX")]
    ReadWriteBuffer<float4> OuterXRW;
    [ls_resource_tags("SameAs:OuterX")]
    ReadBuffer<float4> OuterXIn;
    [ls_resource_tags("SameAs:OuterB")]
    ReadBuffer<float2> OuterBIn;
    [ls_resource_tags("Access:WriteOnly SameAs:OuterB")]
    ReadWriteBuffer<float2> OuterBOut;
};

[ls_resource_tags("solver")]
BindingGroup<ScalarLevelBuffers> ScalarLevel;

[ls_resource_tags("solver")]
BindingGroup<ScalarCrossBuffers> ScalarCross;

[ls_resource_tags("solver")]
BindingGroup<BlockLevelBuffers> BlockLevel;

[ls_resource_tags("solver")]
BindingGroup<BlockCrossBuffers> BlockCross;

[ls_resource_tags("solver")]
BindingGroup<SolverSharedBuffers> SolverShared;

[ls_resource_tags("solver")]
BindingGroup<ScalarBicgBuffers> ScalarBicg;

[ls_resource_tags("solver")]
BindingGroup<BlockBicgBuffers> BlockBicg;
