implementing ContinuumSphere;
import LodestoneAttributes;

struct SphereUniforms
{
    uint CellCount;
    uint EdgeCount;
    uint Order;
    float PlanetRadiusKm;

    float CellAreaKm2;
    float InvCellAreaKm2;
    float DxKm;
    float DtMy;

    float T0Km;
    float EpsKm;
    float LcKm;

    float LminKm;
    float KgOverA0;
    float EdotYPerMy;
    float AFloor;

    float EdotDecayW;
    float SmoothK;
    float ThincBeta;
    float ThincSeaKm;

    float ChannelKSub;
    float ChannelOnsetKm;
    float ChannelHMaxKm;
    float ChannelRecvLoKm;

    float ChannelRecvHiKm;
    float TraitLog2Span;

    // Crust thinner than this is brittle through its whole depth and has no ductile stiffness (km).
    float RuptureKm;
    uint MantleSourceCount;
    float DamageHealDecayW;

    float DamageGainMy;
    float DamageW;
    float DamageMaxFactor;
    float RheologyN;

    float RheologyThickFloor;
    float ArcDepositRate;
    float FlexureLambdaKm2;

    float FlexureGain;
    float LipScale;
    uint MarkerPoolTiles;
    uint MarkerMigrateCap;

    float DynamicTopoScale;
    float HotspotScale;
    float ArcReturnRatio;
    // Wear of the land (Ocean.slang, WearStepCS): crust removed per step per km of height step to the neighbours (km/km).
    float WearFrac;
    // Share of the removed volume put back on submerged margin crust (DenudeDepositCS); the rest leaves the crust.
    float DenudeMarginShare;
    // Depth below the sea that margin deposits fill up to (km).
    float DenudeShelfKm;
    // Height above the sea that the sink relaxes land toward (km), so plains stay clear of dynamic topography dips.
    float DenudeFloorKm;
    // Share of the removed volume put into closed inland basins (DenudeDepositCS), up to each basin's fill target.
    float DenudeBasinShare;

    // Hotspot pulses (MantleDepositCS): share of large pulses on thin crust (ocean, islands), and the size of large
    // pulses on continent relative to the ocean ones.
    float EruptionOceanShare;
    float EruptionLandScale;
    // Slab-geometry volcanic arc band : dehydration depth (km), reference slab dip at 70 My ocean age
    // (degrees), Gaussian band half-width (km).
    float ArcSlabDepthKm;
    float ArcSlabDipDeg;

    float ArcBandWidthKm;
    // Surface height per unit of crust thickness, for crust that floats: 1 - crust density / mantle density.
    float CrustBuoyancy;
    // The host computes the reciprocal, because a division on the GPU can round to another value.
    float InvCrustBuoyancy;
    // Changes 1 - cos of a small angle on Earth to the same distance on this planet: (Earth radius / radius)^2.
    float DynamicTopoEpsScale;
    // Height above the sea (km) at which lava stops to pile up freely at a vent: rock strength / (crust density * gravity).
    float LavaStandKm;
    // 1 / the depth (km) over which wear brings up rock without cracks: rock breaks while it is cold, and flows when it is warm.
    float InvColdRockKm;
    // pi^2 times the thermal diffusivity (km^2/My): crust of thickness T cools in T^2 / this.
    float CrustCoolKm2PerMy;
    // Basaltic share of average crust. Rock with this share has the crust density of the planet file.
    float MeanMaficShare;
    // (basalt density - granite density) / crust density
    float RockDensitySpan;
    // log2 of how many times stiffer hot basalt is than hot granite
    float RockFlowLog2;
    // Radioactive heat of granite over average crust, as km of recent thickening per km^2 of crust thickness squared.
    float RockHeatPerKm;
    // Basalt below this depth (km) turns into eclogite.
    float EclogiteDepthKm;
    // (eclogite density - basalt density) / crust density
    float EclogiteDensitySpan;
    // Share of an eclogite root that breaks off and sinks into the mantle in one step
    float RootFallShare;
    // How far arcs and hotspot chains are separate volcanoes (VolcanoLavaIn): 0 = not, 1 = in full.
    float ArcGroups;
    float HotspotGroups;
    // How far the wear by waves goes with the rock of the coast: 0 = all rock alike, 1 = as in nature.
    float WaveRock;
    // Share of the weight of a sinking plate that pulls the arc toward the trench (SlabStepCS); 0 = off.
    float SlabPull;
    // Speed (km/My) at which the weight of a plate of 1 My, square to the plate, balances the mantle drag on one face.
    float SlabSpeedKmPerMy;
    // Length (km) that a plate falls before it lands on the boundary at the bottom of the upper mantle.
    float SlabLandKm;
    // Length (km) that a plate without a trench sinks out of reach in one step.
    float SlabLossKm;
    // Share of the mantle's push that a continent takes as one stiff plate (MantleDriveCS); 0 = off.
    float PlateDrift;
    // cell >> RainShift is the entry of RainIn.
    uint RainShift;
    // Share of the mud at a trench that is scraped off the plate and sticks under the coast (ScrapeGrowthAt); 0 = off.
    float TrenchScrape;
    // Height (km) that the friction of a plate could hold up if it sank straight down: friction / (crust density * gravity).
    float ScrapeStandKm;
    // How much more push (km/My) a quiet coast needs to start a trench than a trench needs to go on (SlabStepCS); 0 = no more.
    float QuietCoastKmPerMy;
};

// Exact 48-byte std430 layout (float4 first -> 0 padding bytes)
struct MarkerRecord
{
    float4 F;
    float2 OctPos;
    uint LipHalf;      // lo u16 = rockUplift (-2 to 4.55 km/My, steps of 0.0001), hi f16 = lipKm
    uint Meta;         // bits 0..3 rockFamily, bit 4 alive, bits 5..8 hotTime (low bits), bit 9 inOrogeny, bits 10..14 peakDamage (low bits), bit 15 exhumedMeta, bits 16..22 peakThickKm, bits 23..28 hotTime (high bits), bits 29..31 peakDamage (high bits)
    uint TerraneVolc;  // bits 0..15 terraneId (0..65535), bits 16..18 volcSource (0..4), bits 19..20 metaGrade (0..3 at the bottom of the crust), bits 21..31 wornKm (0..102.35 km, 0.05 km steps)
    uint VolcHalfs;    // lo f16 = lastEruptionTimeMy (-9999.0f when never erupted), bits 16..19 volcIntensity (0..1), bits 20..31 coldStrain (0..4.095, steps of 0.001)
    uint CoverHalfs;   // bits 0..10 warmCarbonateKm, bits 11..21 coolClasticKm (0..20.47 km, steps of 0.01), bits 22..31 landTime (My, 0 = land since the start, 1023 = under the sea)
    uint TectHalfs;    // lo f16 = lastOrogenyTimeMy (-9999.0f when never), bits 16..30 = peakExtension (1/4096 fixed-point, 0..8.0 ln(beta)), bit 31 = low ground, for life
};

// ==== [static] Mesh geometry: uploaded once, read by every step ====
// Precomputed spherical mesh geometry (constant for the whole run). The SameAs roots let BindByName find each
// multigrid level's copy under "<level prefix><root>".
[ls_resource_tags("SameAs:CellPos")]
StructuredBuffer<float4> CellPosIn;        // xyz = unit r_i, w = invArea (1 / A_i)
[ls_resource_tags("SameAs:CellEdges")]
StructuredBuffer<uint4> CellEdgesIn;       // 4 edge indices per cell; bit 31 = 1 if cell is cellB (inward normal)
[ls_resource_tags("SameAs:EdgeCells")]
StructuredBuffer<uint2> EdgeCellsIn;       // x = cellA, y = cellB
[ls_resource_tags("SameAs:EdgeNormalLen")]
StructuredBuffer<float4> EdgeNormalLenIn;  // xyz = unit outward normal from A to B, w = edge length L_e (km)
[ls_resource_tags("SameAs:EdgeMidDist")]
StructuredBuffer<float4> EdgeMidDistIn;    // xyz = unit edge midpoint m_e, w = geodesic distance d_AB (km)
// Level 0 only: the cell across edge slot k of CellEdges, and the Laplacian weight invArea * L_k / d_k of that slot
[ls_resource_tags("SameAs:CellNbrs")]
StructuredBuffer<uint4> CellNbrsIn;
[ls_resource_tags("SameAs:CellNbrW")]
StructuredBuffer<float4> CellNbrWIn;

// ==== [step] Simulation state, drive and per-step scratch: written and read every step ====
// Level 0 only, written each step after PrepCells: bit 0 = the cell is land, bit 1 + k = neighbour k is land
[ls_resource_tags("Access:WriteOnly SameAs:CellLand")]
RWStructuredBuffer<uint> CellLandOut;
[ls_resource_tags("SameAs:CellLand")]
StructuredBuffer<uint> CellLandIn;

// Persistent state & drive buffers
[ls_resource_tags("SameAs:Thickness")]
RWStructuredBuffer<float> ThicknessRW;
[ls_resource_tags("SameAs:Thickness")]
StructuredBuffer<float> ThicknessIn;

[ls_resource_tags("SameAs:Volc")]
RWStructuredBuffer<float> VolcRW;
[ls_resource_tags("SameAs:Volc")]
StructuredBuffer<float> VolcIn;

[ls_resource_tags("SameAs:Trait")]
RWStructuredBuffer<float> TraitRW;
[ls_resource_tags("SameAs:Trait")]
StructuredBuffer<float> TraitIn;

[ls_resource_tags("SameAs:Damage")]
RWStructuredBuffer<float> DamageRW;
[ls_resource_tags("SameAs:Damage")]
StructuredBuffer<float> DamageIn;

// Thickness x recent thickening (ln), which heats the lower crust and fades as the crust cools.
[ls_resource_tags("SameAs:CrustHeat")]
RWStructuredBuffer<float> CrustHeatRW;
[ls_resource_tags("SameAs:CrustHeat")]
StructuredBuffer<float> CrustHeatIn;

// Basaltic rock in the column (km); the rest is granitic. It moves with the crust.
[ls_resource_tags("SameAs:Mafic")]
RWStructuredBuffer<float> MaficRW;
[ls_resource_tags("SameAs:Mafic")]
StructuredBuffer<float> MaficIn;

[ls_resource_tags("SameAs:Lip")]
RWStructuredBuffer<float> LipRW;
[ls_resource_tags("SameAs:Lip")]
StructuredBuffer<float> LipIn;
[ls_resource_tags("SameAs:LipDeposit")]
StructuredBuffer<float> LipDepositIn;

// Basin infill record (km of thickness put into closed inland basins by the denudation sink), carried with the crust
// like Volc; the sink strips it first when it denudes a cell. Markers read it to stamp clastic families.
[ls_resource_tags("SameAs:BasinFill")]
RWStructuredBuffer<float> BasinFillRW;
[ls_resource_tags("SameAs:BasinFill")]
StructuredBuffer<float> BasinFillIn;

[ls_resource_tags("SameAs:Edot")]
RWStructuredBuffer<float> EdotRW;
[ls_resource_tags("SameAs:Edot")]
StructuredBuffer<float> EdotIn;

// Oceanic age (x, My) and subduction trench depth (y, km), plus bathymetric ocean elevation (km)
[ls_resource_tags("SameAs:OceanState")]
RWStructuredBuffer<float2> OceanStateRW;
[ls_resource_tags("SameAs:OceanState")]
StructuredBuffer<float2> OceanStateIn;
[ls_resource_tags("SameAs:OceanStateScratch Access:WriteOnly")]
RWStructuredBuffer<float2> OceanStateOut;

// The plate that sinks under a margin cell: xy = pull (km/My of drive, in BuildTangentBasis), z = mantle drag on the plate in
// units of the basal drag, w = length sunk (km), negative on the cells next to a margin, which only pass it on.
[ls_resource_tags("SameAs:Slab")]
StructuredBuffer<float4> SlabIn;
[ls_resource_tags("Access:WriteOnly SameAs:Slab")]
RWStructuredBuffer<float4> SlabOut;
[ls_resource_tags("SameAs:SlabNext")]
StructuredBuffer<float4> SlabNextIn;
[ls_resource_tags("Access:WriteOnly SameAs:SlabNext")]
RWStructuredBuffer<float4> SlabNextOut;

[ls_resource_tags("SameAs:OceanElev Access:WriteOnly")]
RWStructuredBuffer<float> OceanElevOut;
[ls_resource_tags("SameAs:OceanElev")]
StructuredBuffer<float> OceanElevIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> ArcOut;
StructuredBuffer<float4> ArcIn;

// Per-step arc deposition & forearc crust sink reduction (float2: x = sumT, y = sumForearcW)
[ls_resource_tags("SameAs:ArcPartial Access:WriteOnly")]
RWStructuredBuffer<float4> ArcPartialOut;
[ls_resource_tags("SameAs:ArcPartial")]
StructuredBuffer<float4> ArcPartialIn;

// Persistent 1-element arc/forearc budget (x = stepArcT, y = stepForearcW, z/w = Kahan hi/lo cumulative removed T)
[ls_resource_tags("SameAs:ArcBudget")]
RWStructuredBuffer<float4> ArcBudgetRW;
[ls_resource_tags("SameAs:ArcBudget")]
StructuredBuffer<float4> ArcBudgetIn;

// Elastic lithospheric flexure scratch & output elevation offset (km)
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> FlexStateOut;
StructuredBuffer<float2> FlexStateIn;

[ls_resource_tags("SameAs:FlexBase Access:WriteOnly")]
RWStructuredBuffer<float> FlexBaseOut;
[ls_resource_tags("SameAs:FlexBase")]
StructuredBuffer<float> FlexBaseIn;

[ls_resource_tags("SameAs:FlexureOffset Access:WriteOnly")]
RWStructuredBuffer<float> FlexureOffsetOut;
[ls_resource_tags("SameAs:FlexureOffset")]
StructuredBuffer<float> FlexureOffsetIn;

// Dynamic topography vertical deflection from mantle plumes (+) and downwellings (-) in km
[ls_resource_tags("Access:WriteOnly SameAs:DynamicTopo")]
RWStructuredBuffer<float> DynamicTopoOut;
[ls_resource_tags("SameAs:DynamicTopo")]
StructuredBuffer<float> DynamicTopoIn;

// x = the sea level of the last capture's solve (km), y = the sphere mean of dynamic topography then (km; the sea
// solve and the atlas remove it), z = the largest MudShareIn. The CPU writes them after each solve. The sink measures against them.
[ls_resource_tags("SameAs:SeaState")]
StructuredBuffer<float4> SeaStateIn;

// Partial-infill target per cell of a closed inland basin, in DenudeHeight's measure (km); -1e9 elsewhere. The CPU
// writes it after each capture's depression solve.
[ls_resource_tags("SameAs:BasinTarget")]
StructuredBuffer<float> BasinTargetIn;

// Wear by rivers (km per My). The CPU writes it with the basin targets; 0 without --river-wear.
[ls_resource_tags("SameAs:RiverWear")]
StructuredBuffer<float> RiverWearIn;

// Rain, 1 = as the wear laws were measured in. Its cells are those of a lower order, or one for the whole planet. The CPU writes it with
// the basin targets; 1 without --rain-from-sea.
[ls_resource_tags("SameAs:Rain")]
StructuredBuffer<float> RainIn;

// Wear of coasts by waves (km per My). The CPU writes it with the basin targets; 0 without --wave-wear.
[ls_resource_tags("SameAs:WaveWear")]
StructuredBuffer<float> WaveWearIn;

// The share of its room that a margin cell fills in one step: mud stays on the piece of crust that sheds it. The CPU writes it
// with the basin targets.
[ls_resource_tags("SameAs:MudShare")]
StructuredBuffer<float> MudShareIn;

// Mud that the rivers bring to this cell of sea floor (km per My), below zero in a closed sea. The CPU writes it with the basin targets.
[ls_resource_tags("SameAs:SeaMudSource")]
StructuredBuffer<float> SeaMudSourceIn;
// Mud that rides on the sea floor (km)
[ls_resource_tags("SameAs:SeaMud")]
StructuredBuffer<float> SeaMudIn;
[ls_resource_tags("Access:WriteOnly SameAs:SeaMud")]
RWStructuredBuffer<float> SeaMudOut;
[ls_resource_tags("SameAs:SeaMudNext")]
StructuredBuffer<float> SeaMudNextIn;
[ls_resource_tags("Access:WriteOnly SameAs:SeaMudNext")]
RWStructuredBuffer<float> SeaMudNextOut;

// Lava of the separate volcanoes. x = arc crust (km/My), y = hotspot crust (km/My), z = height of the cone over what its rock can carry,
// w = hotspot index + 1. The CPU writes it with the basin targets; 0 without --arc-groups and --hotspot-groups.
[ls_resource_tags("SameAs:VolcanoLava")]
StructuredBuffer<float4> VolcanoLavaIn;

// Per cell: low 16 bits the terrane at the start, high 16 bits the province, a fixed place with bent borders
[ls_resource_tags("SameAs:TerraneSeed")]
StructuredBuffer<uint> TerraneSeedIn;

// Connected ocean mask at capture time (1.0 = below-sea cell connected to ocean, 0.0 = land or enclosed below-sea
// continental basin). Written by CPU FloodConnectedOceanSphere before RenderSheetCS.
[ls_resource_tags("SameAs:ConnectedOcean")]
StructuredBuffer<float> ConnectedOceanIn;

// Per-step non-LIP hotspot deposit (x = addedKm, y = source/pulse tag) for marker stamping
// The crust that wears off each cell in this step (km). The sink removes it, and the markers remember it.
[ls_resource_tags("Access:WriteOnly SameAs:WearStep")]
RWStructuredBuffer<float> WearStepOut;
[ls_resource_tags("SameAs:WearStep")]
StructuredBuffer<float> WearStepIn;
// A margin cell has no wear. DenudeDepositCS writes the rock that it lays there as a negative number.
[ls_resource_tags("SameAs:WearStep")]
RWStructuredBuffer<float> WearStepRW;

[ls_resource_tags("Access:WriteOnly SameAs:HotspotDeposit")]
RWStructuredBuffer<float2> HotspotDepositOut;
[ls_resource_tags("SameAs:HotspotDeposit")]
StructuredBuffer<float2> HotspotDepositIn;

[ls_resource_tags("SameAs:DriveA")]
StructuredBuffer<float4> DriveAIn;         // xyz = tangent drive velocity (km/My) at keyframe A
[ls_resource_tags("SameAs:DriveB")]
StructuredBuffer<float4> DriveBIn;         // xyz = tangent drive velocity (km/My) at keyframe B

// The mantle drive of this step: the keyframe blend plus the mantle sources (MantleDriveCS).
// xyz = tangent drive velocity (km/My), w = source map for the mantle panel (+1 upwelling, -1 downwelling).
[ls_resource_tags("Access:WriteOnly SameAs:Drive")]
RWStructuredBuffer<float4> DriveOut;
[ls_resource_tags("SameAs:Drive")]
StructuredBuffer<float4> DriveIn;
// The motion of the sea floor (MantleDriveCS): the drive, with the opening of each ridge on its line. xyz in km/My.
[ls_resource_tags("Access:WriteOnly SameAs:FloorFlow")]
RWStructuredBuffer<float4> FloorFlowOut;
[ls_resource_tags("SameAs:FloorFlow")]
StructuredBuffer<float4> FloorFlowIn;

// The turn of the continent at each cell of HEALPix order 6: xyz = pole times speed (km/My), w = 1, or 0 without a continent.
// The CPU writes it with the basin targets; 0 without --plate-drift.
[ls_resource_tags("SameAs:PlateTurn")]
StructuredBuffer<float4> PlateTurnIn;

// Mantle sources, k_MantleSourceStride float4 records each (Mantle.slang has the layout).
[ls_resource_tags("SameAs:MantleSources")]
StructuredBuffer<float4> MantleSourcesIn;
// The sources that do something in this step (MantleAwakeCS). Entry 0: x = their number. Then, in the order of the
// sources: x = source, y = its first entry in MantleSamples.
[ls_resource_tags("Access:WriteOnly SameAs:MantleAwake")]
RWStructuredBuffer<uint2> MantleAwakeOut;
[ls_resource_tags("SameAs:MantleAwake")]
StructuredBuffer<uint2> MantleAwakeIn;
// xyz = place of a sample point of an awake source (unit vector), w = how strong the source is now.
[ls_resource_tags("Access:WriteOnly SameAs:MantleSamples")]
RWStructuredBuffer<float4> MantleSamplesOut;
[ls_resource_tags("SameAs:MantleSamples")]
StructuredBuffer<float4> MantleSamplesIn;

// Cell-centered 3D tangent velocity (xyz = v_i, w = 0)
[ls_resource_tags("SameAs:Vel")]
RWStructuredBuffer<float4> VelRW;
[ls_resource_tags("SameAs:Vel")]
StructuredBuffer<float4> VelIn;


// Solve coefficient and scratch buffers
[ls_resource_tags("Access:WriteOnly SameAs:CellCoeff")]
RWStructuredBuffer<float4> CellCoeffOut;   // x = m, y = a, z = C, w = gpe
[ls_resource_tags("SameAs:CellCoeff")]
StructuredBuffer<float4> CellCoeffIn;
// Which cells are land, one bit each (MgLandBitsCS). Most solver passes need no more of CellCoeff than this.
[ls_resource_tags("Access:WriteOnly SameAs:LandBits")]
RWStructuredBuffer<uint> LandBitsOut;
[ls_resource_tags("SameAs:LandBits")]
StructuredBuffer<uint> LandBitsIn;

[ls_resource_tags("SameAs:CellForce Access:WriteOnly")]
RWStructuredBuffer<float4> CellForceOut;   // xyz = f_rhs (tangent), w = 0
[ls_resource_tags("SameAs:CellForce")]
StructuredBuffer<float4> CellForceIn;

[ls_resource_tags("Access:WriteOnly SameAs:CellGrad")]
RWStructuredBuffer<float4> CellGradOut;    // 2x2 tangent velocity gradient (g11, g12, g21, g22) in local ONB
[ls_resource_tags("SameAs:CellGrad")]
StructuredBuffer<float4> CellGradIn;

// Two float4 per corner: the forces of its element on its four cells (Corner.slang)
[ls_resource_tags("Access:WriteOnly SameAs:CornerForce")]
RWStructuredBuffer<float4> CornerForceOut;
[ls_resource_tags("SameAs:CornerForce")]
StructuredBuffer<float4> CornerForceIn;
[ls_resource_tags("SameAs:CornerCells")]
StructuredBuffer<uint4> CornerCellsIn;      // the cells round a corner in order, k_NoCell where only three meet
[ls_resource_tags("SameAs:CellCorners")]
StructuredBuffer<uint4> CellCornersIn;      // corner index, with the cell's slot in it in bits 30 and 31
[ls_resource_tags("Access:WriteOnly SameAs:CornerPower")]
RWStructuredBuffer<float> CornerPowerOut;
[ls_resource_tags("SameAs:CornerPower")]
StructuredBuffer<float> CornerPowerIn;


// Strain smoothing, advection, and channel-flow scratch buffers
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> SmoothOut;
StructuredBuffer<float2> SmoothIn;

[ls_resource_tags("SameAs:AdvectGrad Access:WriteOnly")]
RWStructuredBuffer<float4> AdvectGradOut;  // xyz = limited 3D tangent grad(T), w = minNb
[ls_resource_tags("SameAs:AdvectGrad")]
StructuredBuffer<float4> AdvectGradIn;

[ls_resource_tags("SameAs:AdvectRange Access:WriteOnly")]
RWStructuredBuffer<float2> AdvectRangeOut; // x = minNb, y = maxNb
[ls_resource_tags("SameAs:AdvectRange")]
StructuredBuffer<float2> AdvectRangeIn;

[ls_resource_tags("SameAs:EdgeFlux Access:WriteOnly")]
RWStructuredBuffer<float> EdgeFluxOut;
[ls_resource_tags("SameAs:EdgeFlux")]
StructuredBuffer<float> EdgeFluxIn;
// 1 where the lower crust flowed in the last substep (ChannelStepCS)
RWStructuredBuffer<uint> ChannelMoved;

[ls_resource_tags("SameAs:Scale Access:WriteOnly")]
RWStructuredBuffer<float> ScaleOut;
[ls_resource_tags("SameAs:Scale")]
StructuredBuffer<float> ScaleIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ThicknessOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> VolcOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> TraitOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> DamageOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> CrustHeatOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> MaficOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> LipOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> BasinFillOut;

// Stage-0 backup for SSP-RK2 Heun blend
StructuredBuffer<float> ThicknessBaseIn;
StructuredBuffer<float> VolcBaseIn;
StructuredBuffer<float> TraitBaseIn;
[ls_resource_tags("SameAs:Damage")]
StructuredBuffer<float> DamageBaseIn;
[ls_resource_tags("SameAs:CrustHeat")]
StructuredBuffer<float> CrustHeatBaseIn;
[ls_resource_tags("SameAs:Mafic")]
StructuredBuffer<float> MaficBaseIn;
StructuredBuffer<float> LipBaseIn;
StructuredBuffer<float> BasinFillBaseIn;

// ==== [frame] Capture output: written when a capture frame is due ====
// GPU map sheet output (RGBA8_UNORM) for FrameCapture
[ls_resource_tags("SameAs:SheetImage Access:WriteOnly")]
RWTexture2D<unorm float4> SheetImageOut;

// ==== [static] Uniforms: one block per multigrid level, uploaded once ====
[ls_resource_tags("SameAs:Params")]
ConstantBuffer<SphereUniforms> Uniforms;

// ==== [iteration] Multigrid V-cycle vectors: written and read in every V-cycle ====
// Multigrid-preconditioned GMRES (section 9). Per level, BindByName maps each name to "<level prefix><root>". The
// level 0 prefix is "Sphere.".
// The vectors have two numbers per cell, in the tangent frame of the cell.
RWStructuredBuffer<float2> MgX;            // correction on this level
[ls_resource_tags("SameAs:MgX")]
StructuredBuffer<float2> MgXIn;
[ls_resource_tags("SameAs:MgB")]
StructuredBuffer<float2> MgBIn;            // right-hand side on this level
[ls_resource_tags("Access:WriteOnly SameAs:MgB")]
RWStructuredBuffer<float2> MgBOut;
[ls_resource_tags("Access:WriteOnly SameAs:MgR")]
RWStructuredBuffer<float2> MgROut;         // residual b - A x on this level
// A sweep reads one of MgX and MgXMid and writes the other: the host binds them.
StructuredBuffer<float2> SweepXIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> SweepXOut;

// ==== [setup] Galerkin operators, transfer weights and smoother blocks: rebuilt once per step ====
// Galerkin operators (section 10). Each level's matrix is block-sparse (CSR) with 2x2 blocks in the tangent frames of
// its row and column cells (BuildTangentBasis), packed (m00, m01, m10, m11); the diagonal block is first in each row.
// Level 0's blocks are probed from the matrix-free operator; level k + 1's are R A_k P.
[ls_resource_tags("SameAs:GalRowStart")]
StructuredBuffer<uint> GalRowStartIn;
[ls_resource_tags("SameAs:GalCols")]
StructuredBuffer<uint> GalColsIn;
[ls_resource_tags("SameAs:GalBlocks")]
RWStructuredBuffer<float4> GalBlocksRW;
[ls_resource_tags("SameAs:GalBlocks")]
StructuredBuffer<float4> GalBlocksIn;
[ls_resource_tags("SameAs:GalColour")]
StructuredBuffer<uint> GalColourIn;        // level 0: probe colour (no two cells of a colour share a matrix row)
[ls_resource_tags("Access:WriteOnly SameAs:GalProbeX")]
RWStructuredBuffer<float4> GalProbeOut;    // level 0: probe vector
[ls_resource_tags("SameAs:GalProbeY")]
StructuredBuffer<float4> GalProbeYIn;      // level 0: the operator applied to the probe vector

// Levels that smooth with the assembled blocks: GalBlocks / GalRowScale as 4 halves per block (GalPackHalfCS), streamed
// by GalResidualCS. GalRowScale is the row's largest magnitude, so every half is in [-1, 1].
[ls_resource_tags("Access:WriteOnly SameAs:GalBlocksH")]
RWStructuredBuffer<uint2> GalBlocksHOut;
[ls_resource_tags("SameAs:GalBlocksH")]
StructuredBuffer<uint2> GalBlocksHIn;
[ls_resource_tags("Access:WriteOnly SameAs:GalRowScale")]
RWStructuredBuffer<float> GalRowScaleOut;
[ls_resource_tags("SameAs:GalRowScale")]
StructuredBuffer<float> GalRowScaleIn;

// Transfer tables. On a fine level: the 4 coarse cells each fine cell interpolates from (parent first) and their
// base weights 9/16, 3/16, 3/16, 1/16; the weight sum over land coarse cells. On a coarse level: for each coarse
// cell, the list of (fine cell, slot) pairs that name it (CSR).
[ls_resource_tags("SameAs:ProlongIdx")]
StructuredBuffer<uint4> ProlongIdxIn;
[ls_resource_tags("SameAs:ProlongW")]
StructuredBuffer<float4> ProlongWIn;
[ls_resource_tags("Access:WriteOnly SameAs:ProlongNorm")]
RWStructuredBuffer<float> ProlongNormOut;
[ls_resource_tags("SameAs:ProlongNorm")]
StructuredBuffer<float> ProlongNormIn;
[ls_resource_tags("SameAs:RestrictStart")]
StructuredBuffer<uint> RestrictStartIn;
[ls_resource_tags("SameAs:RestrictList")]
StructuredBuffer<uint> RestrictListIn;         // fine cell * 4 + slot

// ==== [setup] and [iteration] Cross-level reads ====
// Cross-level reads, named "Fine<root>In" or "Coarse<root>In". SphereGraph's bindOtherLevel binds each one to
// "<that level's prefix><root>". BindByName finds no key for these names, so a pass that forgets it fails (LM103).
StructuredBuffer<float4> FineCellCoeffIn;
StructuredBuffer<uint> FineLandBitsIn;
StructuredBuffer<uint> CoarseLandBitsIn;
StructuredBuffer<float2> FineMgRIn;
StructuredBuffer<float2> CoarseMgXIn;
StructuredBuffer<float4> FineProlongWIn;
StructuredBuffer<float> FineProlongNormIn;
StructuredBuffer<float4> CoarseCellPosIn;
StructuredBuffer<uint4> FineGalFrameWIn;
StructuredBuffer<uint> FineApRowStartIn;
StructuredBuffer<float4> FineApBlocksIn;
StructuredBuffer<uint> CoarseRestrictStartIn;
StructuredBuffer<uint> CoarseRestrictListIn;
StructuredBuffer<float> CoarseGalInverseIn;

// ==== [setup] R A P factors, smoother blocks and the coarsest inverse: rebuilt once per step ====
// A P on a fine level: block CSR, and the terms of each block (MultigridData in SphereTypes.hpp)
[ls_resource_tags("SameAs:ApRowStart")]
StructuredBuffer<uint> ApRowStartIn;
[ls_resource_tags("SameAs:ApEntry")]
StructuredBuffer<uint> ApEntryIn;              // row * 256 + the first term in the row
[ls_resource_tags("SameAs:ApTerms")]
StructuredBuffer<uint> ApTermsIn;              // four 8-bit terms: block in the row * 4 + slot
[ls_resource_tags("SameAs:RapTermStart")]
StructuredBuffer<uint> RapTermStartIn;
[ls_resource_tags("SameAs:RapTerms")]
StructuredBuffer<uint> RapTermsIn;             // two 16-bit terms: restriction entry in the row * 256 + block in the A P row
[ls_resource_tags("Access:WriteOnly SameAs:ApBlocks")]
RWStructuredBuffer<float4> ApBlocksOut;
[ls_resource_tags("SameAs:GalFrameW")]
StructuredBuffer<uint4> GalFrameWIn;

// R A P factors on a fine level: 4 per cell, the frame change to each prolongation target times its weight (PackTurn)
[ls_resource_tags("Access:WriteOnly SameAs:GalFrameW")]
RWStructuredBuffer<uint4> GalFrameWOut;
// The row of each block of this level's operator (the inverse of GalRowStart)
[ls_resource_tags("SameAs:GalRowOf")]
StructuredBuffer<uint> GalRowOfIn;
// The smoother's block per cell: the inverse of the diagonal block plus the l1 row sums of the off-diagonal blocks
[ls_resource_tags("Access:WriteOnly SameAs:GalSmoothInv")]
RWStructuredBuffer<float4> GalSmoothInvOut;
[ls_resource_tags("SameAs:GalSmoothInv")]
StructuredBuffer<float4> GalSmoothInvIn;
// The inverse of the coarsest matrix, row-major, 96 x 96
[ls_resource_tags("Access:WriteOnly SameAs:GalInverse")]
RWStructuredBuffer<float> GalInverseOut;
[ls_resource_tags("SameAs:GalInverse")]
StructuredBuffer<float> GalInverseIn;

// ==== [iteration] GMRES: 16 vectors of two numbers per cell, one after the other, and the state of the loop ====
RWStructuredBuffer<float2> GmresV;
[ls_resource_tags("SameAs:GmresV")]
StructuredBuffer<float2> GmresVIn;
[ls_resource_tags("Access:WriteOnly SameAs:GmresZ")]
RWStructuredBuffer<float2> GmresZOut;
[ls_resource_tags("SameAs:GmresZ")]
StructuredBuffer<float2> GmresZIn;
RWStructuredBuffer<float2> GmresW;
[ls_resource_tags("Access:WriteOnly SameAs:GmresW")]
RWStructuredBuffer<float2> GmresWOut;
[ls_resource_tags("SameAs:GmresW")]
StructuredBuffer<float2> GmresWIn;
RWStructuredBuffer<float> GmresScalars;
[ls_resource_tags("SameAs:GmresScalars")]
StructuredBuffer<float> GmresScalarsIn;
[ls_resource_tags("Access:WriteOnly SameAs:GmresStep3")]
RWStructuredBuffer<float4> GmresStep3Out;  // the V-cycle's result as a velocity, for the operator
[ls_resource_tags("Access:WriteOnly SameAs:GmresPartials")]
RWStructuredBuffer<float4> GmresPartialsOut;
[ls_resource_tags("SameAs:GmresPartials")]
StructuredBuffer<float4> GmresPartialsIn;

// ==== [pass] Generic vector slots: the host binds a different buffer in each pass ====
// Generic vector slots: the host binds these per pass.
StructuredBuffer<float2> VecSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> VecDstOut;
StructuredBuffer<float4> OpXIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> OpOut;

// ==== [step] Marker-in-Cell buffers ====
// Sparse 8x8 tiled Marker-in-Cell buffers (LD1/LD2/LD3/LD6)
[ls_resource_tags("SameAs:MarkerPool")]
RWStructuredBuffer<MarkerRecord> MarkerPoolRW;
[ls_resource_tags("SameAs:MarkerPageTable")]
RWStructuredBuffer<uint> MarkerPageTableRW;
[ls_resource_tags("SameAs:MarkerPageTable")]
StructuredBuffer<uint> MarkerPageTableIn;
[ls_resource_tags("SameAs:MarkerTileCount")]
RWStructuredBuffer<uint> MarkerTileCountRW;
[ls_resource_tags("SameAs:MarkerTileCount")]
StructuredBuffer<uint> MarkerTileCountIn;
[ls_resource_tags("SameAs:MarkerAllocator")]
RWStructuredBuffer<int> MarkerAllocatorRW;
[ls_resource_tags("SameAs:MarkerAllocator")]
StructuredBuffer<int> MarkerAllocatorIn;
[ls_resource_tags("Access:WriteOnly SameAs:MarkerMigrateBuf")]
RWStructuredBuffer<MarkerRecord> MarkerMigrateBufRW;
[ls_resource_tags("SameAs:MarkerMigrateBuf")]
StructuredBuffer<MarkerRecord> MarkerMigrateBufIn;
[ls_resource_tags("Access:WriteOnly SameAs:MarkerMigrateCell")]
RWStructuredBuffer<uint> MarkerMigrateCellRW;
[ls_resource_tags("SameAs:MarkerMigrateCell")]
StructuredBuffer<uint> MarkerMigrateCellIn;
[ls_resource_tags("SameAs:MarkerTileNeed")]
RWStructuredBuffer<uint> MarkerTileNeedRW;
[ls_resource_tags("SameAs:MarkerTileNeed")]
StructuredBuffer<uint> MarkerTileNeedIn;

[ls_resource_tags("Access:WriteOnly SameAs:MarkerTraitRaw")]
RWStructuredBuffer<float> MarkerTraitRawOut;
[ls_resource_tags("SameAs:MarkerTraitRaw")]
StructuredBuffer<float> MarkerTraitRawIn;

[ls_resource_tags("Access:WriteOnly SameAs:RockFamily")]
RWStructuredBuffer<float> RockFamilyOut;
[ls_resource_tags("SameAs:RockFamily")]
StructuredBuffer<float> RockFamilyIn;
[ls_resource_tags("Access:WriteOnly SameAs:FoldField")]
RWStructuredBuffer<float4> FoldFieldOut;
[ls_resource_tags("Access:WriteOnly SameAs:MarkerHistory")]
RWStructuredBuffer<float4> MarkerHistoryOut;
[ls_resource_tags("Access:WriteOnly SameAs:VolcHistory")]
RWStructuredBuffer<float4> VolcHistoryOut;
[ls_resource_tags("Access:WriteOnly SameAs:TectHistory")]
RWStructuredBuffer<float4> TectHistoryOut;
[ls_resource_tags("Access:WriteOnly SameAs:RockTimes")]
RWStructuredBuffer<float4> RockTimesOut;    // x = rock uplift (km/My), y = My above the sea (-1 under it), z = My since the crust was hot

static const uint k_EdgeSignMask = 0x80000000u;
static const uint k_EdgeIdxMask = 0x7FFFFFFFu;
static const float k_SmallEps = 1e-9f;
static const float k_TinyEps = 1e-30f;
static const float k_ThincPhiEps = 1e-4f;
static const float k_ThincInactive = 1e30f;
static const float k_InvSqrt3 = 0.57735026919f;
static const float k_Gauss3Node = 0.77459666924f; // sqrt(3 / 5)
static const float k_TracerFloor = 1e-6f;
static const float k_Log2 = 0.69314718056f;
static const float k_Pi = 3.14159265359f;
static const float k_TwoPi = 6.28318530718f;
static const float k_InvHalfPi = 0.6366197723675814f;


