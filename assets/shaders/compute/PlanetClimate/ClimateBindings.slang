implementing ClimateSphere;
import LodestoneAttributes;

// Per-level solver uniforms. Never named Params (Lodestone reserves Params for push constants).
struct ClimateSolverUniforms
{
    uint CellCount;
    uint CoarseCellCount;
    uint StencilSize;       // 4 or 8
    uint Flags;             // bit 0: UseActiveMask, bit 1: SharedOffDiagonal

    float CoarseOffScale;   // 0.5 for EBM, 1.0 for Stommel and LFPM
    float JacobiOmega;      // damped Jacobi relaxation factor (e.g. 0.8)
    uint PartialCount;      // ceil(CellCount / 256)
    uint Pad0;
};

internal static const uint k_FlagUseActiveMask = 1u;
internal static const uint k_FlagSharedOffDiagonal = 2u;
internal static const float k_ClimateTinyEps = 1e-30f;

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
