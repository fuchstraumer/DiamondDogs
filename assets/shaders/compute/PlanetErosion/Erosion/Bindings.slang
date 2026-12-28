implementing ErosionPatch;
import LodestoneAttributes;
import ddStrata;

static const uint k_FlagUseStrata = 1u;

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
    float BaseDiffusivity;

    float DefaultTalusTan;
    float DefaultScreeTan;
    float TalusRelax;
    float DepositionG;

    float FillEpsM;
    float SeaLevelOffsetM;
    float UpliftScale;

    float OriginXM;
    float OriginYM;
    uint FillLdsIters;
    uint AreaLdsIters;

    float MfdExponent;
    uint StreamLdsIters;
    float DiffuseDtYr;

    float CoastalStrength;
    float WindX;
    float WindY;
    float ChannelHeadCM2;

    float SeaSwingM;
    float SeaPeriodYr;
    float StepDtYr;
    float ChannelHeadAreaM2;

    float GlacialStrength;
    float SeaLevelTempC;
    float LateralStrength;
    float SedimentKFactor;

    float FrostKBoost;
    float FrostDiffBoost;
    float FrostTalusCut;

    float IceBalanceGradient;
    float IceMaxAccumulationMYr;
    float IceMaxAblationMYr;
    float IceSlidingFraction;

    float IceClimbFadeStart;
    float IceClimbMax;
    float HeadwaterM;
    // Cooling of the air with height (K/m), and 1 / that from the host: a division here can round to another value.
    float LapseKPerM;

    float InvLapseMPerK;
    // Shallow-ice deformation flux q_d = c S^3 H^5, c = 2 A (rho g)^3 / (n + 2), A = 7.57e-17 Pa^-3 yr^-1, n = 3.
    float IceDeformC;
    // Basal stress cap of 200 kPa: H <= 200e3 / (rho g S).
    float IceStressCapM;
    float IceMaxM;

    // (K multiplier, D multiplier, talus tangent, scree tangent) of each kind of lava; 0 is unused
    float4 LavaRock[5];
    // The same four numbers for slate, gneiss and granulite: made from metamorphic rock, then made from shale.
    float4 GradedRock[6];
    // 0 = the basement has one strength at every depth
    float BasementGrade;
    // the fastest that bare rock turns into soil (m/yr); 0 = creep moves rock like soil
    float SoilRateMYr;
    // 0 = cracks change nothing
    float Cracks;
    // power of the steepness in the river law, 1 = linear
    float StreamN;
    // the same four numbers for basin fill; 0 = the patch does not say what its cover is made of
    float4 FillRock;
};

// Per-step rates in the lateral and till rules were tuned at this step length; they scale with DtYr / k_RefDtYr.
static const float k_RefDtYr = 15000.0;

// ==== [static] Uniforms and read-only patch inputs ====
ConstantBuffer<ErosionUniforms> Uniforms;

[ls_resource_tags("SameAs:StrataModel")]
StructuredBuffer<StrataModel> StrataModelIn;
// The model of each cell in the low 16 bits. In the high ones: 1 + the model of its basin fill, or 0 for fill without layers.
[ls_resource_tags("SameAs:StrataIndex")]
StructuredBuffer<uint> StrataIndexIn;
// Band noise, metres to an old fault, lift of the cover's layers (m), share of the fault softness that is left.
[ls_resource_tags("SameAs:RockStructure")]
StructuredBuffer<float4> RockStructureIn;

// The thickness of the layered cover on the basement when the first level started (m).
[ls_resource_tags("SameAs:CoverThickness")]
StructuredBuffer<float> CoverThicknessIn;

// Rock that the planet wore off before the first level (km), and the metamorphic grade at the bottom of the crust (0 to 3).
// Then how deep the basin fill and the old lava under it reached at that time (m).
[ls_resource_tags("SameAs:RockDepth")]
StructuredBuffer<float4> RockDepthIn;

// log10 of the joints per metre in the basement.
[ls_resource_tags("SameAs:RockCracks")]
StructuredBuffer<float> RockCracksIn;

[ls_resource_tags("SameAs:UpliftRate")]
StructuredBuffer<float> UpliftRateIn;

// Basin fill supply in m/yr of sediment (host: max(-U, 0) where the planet filled the basin).
[ls_resource_tags("SameAs:SedSupply")]
StructuredBuffer<float> SedSupplyIn;
// Block-mean anchoring: the host adds this U correction on fine levels (zero elsewhere).
[ls_resource_tags("SameAs:AnchorU")]
StructuredBuffer<float> AnchorUIn;
// S2 lakes: the host water balance writes the water surface (LakeWater) for the step whose StepState equals
// LakeEpoch[0], and the cell state (LakeState: 0 dry, 1 open lake, 2 closed lake, 3 the dry floor of a closed basin).
[ls_resource_tags("SameAs:LakeWater")]
StructuredBuffer<float> LakeWaterIn;
[ls_resource_tags("SameAs:LakeState")]
StructuredBuffer<float> LakeStateIn;
// One receiver cell index for each outlet and the spillway past it (D8, one outlet per lake); -2 = inside a lake, MFD to
// lake cells only; -1 = MFD.
[ls_resource_tags("SameAs:LakeRecv")]
StructuredBuffer<int> LakeRecvIn;
// Water a closed basin loses (m3/yr), on its last cell before the outlet; 0 elsewhere.
[ls_resource_tags("SameAs:LakeLoss")]
StructuredBuffer<float> LakeLossIn;
// The sediment of a closed basin. The deposit pass adds what the basin keeps to LakeSed on that same cell (as the height of
// one cell, m). The host spreads it over the basin floor, and the uplift pass of the step in LakeEpoch adds LakeFill.
[ls_resource_tags("SameAs:LakeSed")]
RWStructuredBuffer<float> LakeSedRW;
[ls_resource_tags("SameAs:LakeFill")]
StructuredBuffer<float> LakeFillIn;
// The eps flood of the ground without its ice, from the last lake update (the start ground before the first one). The next
// lower cell on it is the way out of a hollow.
[ls_resource_tags("SameAs:BareWater")]
StructuredBuffer<float> BareWaterIn;
[ls_resource_tags("SameAs:LakeEpoch")]
StructuredBuffer<uint> LakeEpochIn;

[ls_resource_tags("SameAs:KMult")]
StructuredBuffer<float> KMultIn;

[ls_resource_tags("SameAs:Precip")]
StructuredBuffer<float> PrecipIn;
[ls_resource_tags("SameAs:Precip Access:WriteOnly")]
RWStructuredBuffer<float> PrecipRW;

[ls_resource_tags("SameAs:PrecipBase")]
StructuredBuffer<float> PrecipBaseIn;

// < 0.0 on land; >= 0.0 on ocean (value is ocean base level elevation in metres, or encoded via OceanMaskIn)
// We store signed base level: finite elevation in metres on ocean, -1e30f on land.
[ls_resource_tags("SameAs:OceanBase")]
StructuredBuffer<float> OceanBaseIn;

// Water (m2 of drainage area) and sediment (m3/yr) that enter across the patch border, in the cells one in from it. On a
// border cell, negative water closes it: the coarse level sends water in there, so none leaves. The second value is the level
// of the coarse level's lake there, far below any ground without one (PinnedWater).
[ls_resource_tags("SameAs:EdgeInflow")]
StructuredBuffer<float2> EdgeInflowIn;

// Ice (m3/yr) that enters across the patch border, in the cells one in from it.
[ls_resource_tags("SameAs:IceInflow")]
StructuredBuffer<float> IceInflowIn;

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

// How far the rock of a cell rose since the first level started (m). BedrockH minus this is a height in the rock itself.
[ls_resource_tags("SameAs:RockRise")]
StructuredBuffer<float> RockRiseIn;
[ls_resource_tags("SameAs:RockRise")]
RWStructuredBuffer<float> RockRiseRW;

// Volcanoes (README): what the host pours on each cell, as metres per year and the kind of lava.
[ls_resource_tags("SameAs:LavaFlux")]
StructuredBuffer<float2> LavaFluxIn;
// Lava on top of the old rock: metres left, WearH when this was last brought up to date, metres worn off so far, kind.
[ls_resource_tags("SameAs:Lava")]
StructuredBuffer<float4> LavaIn;
[ls_resource_tags("SameAs:Lava")]
RWStructuredBuffer<float4> LavaRW;

[ls_resource_tags("SameAs:OceanBase")]
RWStructuredBuffer<float> OceanBaseRW;

// Packed 8-channel fp16 sediment provenance weights (LD5) and mean transport distance (km)
[ls_resource_tags("SameAs:SedProvenance")]
RWStructuredBuffer<uint4> SedProvenanceRW;

[ls_resource_tags("SameAs:TransportDist")]
RWStructuredBuffer<float> TransportDistRW;
// Read before it is written in a step, so it has one binding: Loom puts readers of a binding of its own after the writer.
[ls_resource_tags("SameAs:SiltDrop")]
RWStructuredBuffer<float> SiltDropRW;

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

// Steady ice flux in m^3 of ice per year, from ErosionIceFluxJacobiTileCS.
[ls_resource_tags("SameAs:IceFlux")]
StructuredBuffer<float> IceFluxIn;

[ls_resource_tags("SameAs:Receiver")]
StructuredBuffer<int> ReceiverIn;
[ls_resource_tags("SameAs:Receiver Access:WriteOnly")]
RWStructuredBuffer<int> ReceiverRW;

// Packed 8x uint8 MFD flow weights (sum = 255 on land with downhill neighbors, 0 on ocean/border)
[ls_resource_tags("SameAs:MfdWeights")]
StructuredBuffer<uint2> MfdWeightsIn;
[ls_resource_tags("SameAs:MfdWeights Access:WriteOnly")]
RWStructuredBuffer<uint2> MfdWeightsRW;

// Per-step fluvial cut (m) written by ErosionStreamPowerApplyCS so glacial abrasion applies max(fluvial, glacial).
[ls_resource_tags("SameAs:FluvialCut")]
StructuredBuffer<float> FluvialCutIn;
[ls_resource_tags("SameAs:FluvialCut Access:WriteOnly")]
RWStructuredBuffer<float> FluvialCutRW;

// Per-step lateral bank loss (m) that leaves the cell as sediment flux; ErosionLateralCS adds to it each pass.
[ls_resource_tags("SameAs:LateralCut")]
StructuredBuffer<float> LateralCutIn;
[ls_resource_tags("SameAs:LateralCut")]
RWStructuredBuffer<float> LateralCutRW;

// Sediment flux Qs (m3/yr) out of each cell (S1, Yuan et al. 2019). Persistent: each step starts its gather from the
// last step's flux.
[ls_resource_tags("SameAs:SedFlux")]
StructuredBuffer<float> SedFluxIn;

// xyz = (K_eff, D_eff, tan_talus_eff), w = tan_scree_eff
[ls_resource_tags("SameAs:RockProps")]
StructuredBuffer<float4> RockPropsIn;
[ls_resource_tags("SameAs:RockProps Access:WriteOnly")]
RWStructuredBuffer<float4> RockPropsRW;

[ls_resource_tags("SameAs:RockLayer Access:WriteOnly")]
RWStructuredBuffer<uint> RockLayerRW;

// ==== [amplify] Optional one-shot GPU amplification pre-pass uniforms and buffers ====
struct ErosionAmpUniforms
{
    uint Seed;
    uint BlurRadiusPx;
    float BlurSigmaPx;
    float FoldShare;
    float PlainsURel;
    float PlainsURefMYr;
    float Pad0;
    float Pad1;
};

ConstantBuffer<ErosionAmpUniforms> AmpUniforms;

[ls_resource_tags("SameAs:AmpBandStrength")]
StructuredBuffer<float> AmpBandStrengthIn;

// how fast the folds of the rock layers rise and sink, if all of the squeeze of the crust went into folds, m/yr
[ls_resource_tags("SameAs:AmpFoldGrowth")]
StructuredBuffer<float> AmpFoldGrowthIn;

[ls_resource_tags("SameAs:AmpBasinFill")]
StructuredBuffer<float> AmpBasinFillIn;

// ==== [perturb] Optional one-shot GPU initial relief perturbation ====
[ls_resource_tags("SameAs:PerturbAccum")]
StructuredBuffer<float> PerturbAccumIn;
[ls_resource_tags("SameAs:PerturbAccum")]
RWStructuredBuffer<float> PerturbAccumRW;

[ls_resource_tags("SameAs:PerturbStats")]
StructuredBuffer<float> PerturbStatsIn;
[ls_resource_tags("SameAs:PerturbStats Access:WriteOnly")]
RWStructuredBuffer<float> PerturbStatsRW;

[ls_resource_tags("SameAs:PerturbMaxBits")]
StructuredBuffer<uint> PerturbMaxBitsIn;
[ls_resource_tags("SameAs:PerturbMaxBits")]
RWStructuredBuffer<uint> PerturbMaxBitsRW;

// ==== [cascade] Optional one-shot GPU exact Euclidean SDF & cubic B-spline upsample ====
[ls_resource_tags("SameAs:CascadeEdtV")]
RWStructuredBuffer<int> CascadeEdtVRW;

[ls_resource_tags("SameAs:CascadeEdtZ")]
RWStructuredBuffer<float> CascadeEdtZRW;

[ls_resource_tags("SameAs:CascadeDistA")]
StructuredBuffer<float> CascadeDistAIn;
[ls_resource_tags("SameAs:CascadeDistA Access:WriteOnly")]
RWStructuredBuffer<float> CascadeDistARW;

[ls_resource_tags("SameAs:CascadeDistB")]
StructuredBuffer<float> CascadeDistBIn;
[ls_resource_tags("SameAs:CascadeDistB Access:WriteOnly")]
RWStructuredBuffer<float> CascadeDistBRW;

[ls_resource_tags("SameAs:UpliftRate")]
RWStructuredBuffer<float> UpliftRateRW;

