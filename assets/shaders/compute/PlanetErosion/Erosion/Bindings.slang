implementing ErosionPatch;
import LodestoneAttributes;
import ddStrata;

static const uint k_FlagUseStrata = 1u;
static const uint k_FlagExactArea = 2u;

struct ErosionUniforms
{
    uint Width;
    uint Height;
    uint CellCount;
    uint Flags;

    float DxM;
    float InvDxM;
    float CellAreaM2;
    float DtYr;

    float BaseK;
    float StreamM;
    float StreamN;
    float BaseDiffusivity;

    float DefaultTalusTan;
    float DefaultScreeTan;
    float TalusRelax;
    float DepositionG;

    float FillEpsM;
    float SeaLevelOffsetM;
    float UpliftScale;
    float PrecipScale;

    float OriginXM;
    float OriginYM;
    uint FillLdsIters;
    uint AreaLdsIters;

    float MfdExponent;
    uint StreamLdsIters;
    float DiffuseDtYr;
    float MaxDevM;

    float CoastalStrength;
    float WindX;
    float WindY;
    float CoastalPad;

    float SeaSwingM;
    float SeaPeriodYr;
    float StepDtYr;
    float SwingPad;

    float GlacialStrength;
    float SeaLevelTempC;
    float GlacialPad0;
    float GlacialPad1;
};

// ==== [static] Uniforms and read-only patch inputs ====
ConstantBuffer<ErosionUniforms> Uniforms;

[ls_resource_tags("SameAs:StrataModel")]
StructuredBuffer<StrataModel> StrataModelIn;

[ls_resource_tags("SameAs:UpliftRate")]
StructuredBuffer<float> UpliftRateIn;

[ls_resource_tags("SameAs:KMult")]
StructuredBuffer<float> KMultIn;

[ls_resource_tags("SameAs:Precip")]
StructuredBuffer<float> PrecipIn;

// < 0.0 on land; >= 0.0 on ocean (value is ocean base level elevation in metres, or encoded via OceanMaskIn)
// We store signed base level: finite elevation in metres on ocean, -1e30f on land.
[ls_resource_tags("SameAs:OceanBase")]
StructuredBuffer<float> OceanBaseIn;

[ls_resource_tags("SameAs:EdgeInflow")]
StructuredBuffer<float> EdgeInflowIn;

[ls_resource_tags("SameAs:CoarseRefH")]
StructuredBuffer<float> CoarseRefHIn;

// ==== [state] Persistent LD5 terrain state ====
[ls_resource_tags("SameAs:BedrockH")]
StructuredBuffer<float> BedrockHIn;
[ls_resource_tags("SameAs:BedrockH")]
RWStructuredBuffer<float> BedrockHRW;

[ls_resource_tags("SameAs:SedimentH")]
StructuredBuffer<float> SedimentHIn;
[ls_resource_tags("SameAs:SedimentH")]
RWStructuredBuffer<float> SedimentHRW;

[ls_resource_tags("SameAs:IceH")]
StructuredBuffer<float> IceHIn;
[ls_resource_tags("SameAs:IceH")]
RWStructuredBuffer<float> IceHRW;

[ls_resource_tags("SameAs:WearH")]
StructuredBuffer<float> WearHIn;
[ls_resource_tags("SameAs:WearH")]
RWStructuredBuffer<float> WearHRW;

// Packed 8-channel fp16 sediment provenance weights (LD5) and mean transport distance (km)
[ls_resource_tags("SameAs:SedProvenance")]
RWStructuredBuffer<uint4> SedProvenanceRW;

[ls_resource_tags("SameAs:TransportDist")]
RWStructuredBuffer<float> TransportDistRW;

// ==== [pingpong] Explicitly bound ping-pong state buffers ====
StructuredBuffer<float> ScalarSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ScalarDstRW;

StructuredBuffer<float> BedrockSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> BedrockDstRW;

StructuredBuffer<float> SedimentSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> SedimentDstRW;

StructuredBuffer<float> IceSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> IceDstRW;

StructuredBuffer<uint> ReadySrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<uint> ReadyDstRW;

// One word: the number of steps started. ErosionStepAdvanceCS is its only writer; the sea level reads it.
[ls_resource_tags("SameAs:StepState")]
StructuredBuffer<uint> StepStateIn;
[ls_resource_tags("SameAs:StepState")]
RWStructuredBuffer<uint> StepStateRW;

// ==== [step] Per-step scratch buffers ====
[ls_resource_tags("SameAs:TotalH")]
StructuredBuffer<float> TotalHIn;
[ls_resource_tags("SameAs:TotalH Access:WriteOnly")]
RWStructuredBuffer<float> TotalHRW;

[ls_resource_tags("SameAs:WaterH")]
StructuredBuffer<float> WaterHIn;

[ls_resource_tags("SameAs:DrainArea")]
StructuredBuffer<float> DrainAreaIn;

[ls_resource_tags("SameAs:Receiver")]
StructuredBuffer<int> ReceiverIn;
[ls_resource_tags("SameAs:Receiver Access:WriteOnly")]
RWStructuredBuffer<int> ReceiverRW;

// Packed 8x uint8 MFD flow weights (sum = 255 on land with downhill neighbors, 0 on ocean/border)
[ls_resource_tags("SameAs:MfdWeights")]
StructuredBuffer<uint2> MfdWeightsIn;
[ls_resource_tags("SameAs:MfdWeights Access:WriteOnly")]
RWStructuredBuffer<uint2> MfdWeightsRW;

// xyz = (K_eff, D_eff, tan_talus_eff), w = tan_scree_eff
[ls_resource_tags("SameAs:RockProps")]
StructuredBuffer<float4> RockPropsIn;
[ls_resource_tags("SameAs:RockProps Access:WriteOnly")]
RWStructuredBuffer<float4> RockPropsRW;

[ls_resource_tags("SameAs:RockLayer Access:WriteOnly")]
RWStructuredBuffer<uint> RockLayerRW;
