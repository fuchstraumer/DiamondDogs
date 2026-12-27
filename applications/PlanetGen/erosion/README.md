# PlanetErosionPatch

The GPU erosion patch: a Loom graph that steps uplift, depression fill, drainage, stream power, hillslope, talus,
lateral, coastal and glacial passes on a regular grid (shaders in `assets/shaders/compute/PlanetErosion/Erosion`).
This file holds the rules that the code does not show.

| File | Holds |
|---|---|
| `erosion_main.cpp` | Boot and the cascade loop: each level's inputs, time span, diffusivity and noise. |
| `ErosionLevel.cpp` | `RunSingleLevel`: uploads, steps, readback, lakes, the level's output files. |
| `ErosionCascadeGpu.cpp` | The GPU start noise, the GPU upsample of a coarse level into a fine window, and `ConnectToParent`. |
| `ErosionCascade.cpp` | CPU helpers: `PrepareOceanFloor`, the Priority-Flood, the signed distance field. |
| `ErosionAnchor.cpp` | The block-mean anchor of a fine level (`AnchorController`). |
| `ErosionRebound.cpp` | The isostatic rebound: the plate solver and the controller that turns erosion into uplift. |
| `ErosionGpu.cpp` | Loom and buffer helpers shared by every GPU graph (compile, supply, tick, readback). |
| `ErosionGraph.cpp` | The Loom graphs: the step graph and the one-shot noise, SDF and upsample graphs. |
| `ErosionAmplifyPrep.cpp` | Host inputs for the amplification pre-pass (reference scales). |
| `ErosionVolcanoes.cpp` | Volcanoes that grow during the run: where the lava of each window goes. |
| `ErosionIo.cpp`, `ErosionOptions.cpp` | Patch load, `.npy` and `run.json` output; the command line. |

## Ocean: a sea-level test, not a mask (2026-12-19)

Before this change, ocean cells were a fixed mask with their bed held at sea level. So the sea-level swing could not
move the shore, and sediment could not settle offshore.

- **Seafloor.** `PrepareOceanFloor` (in `ErosionCascade.cpp`) gives each initial ocean cell a depth from its distance to
  the coast: a shelf from -10 m to -120 m over `--shelf-width-km` (default 80), a 50 km slope to -3500 m, then the abyss
  to -4500 m over 400 km. Where the input seafloor is deeper (a trench), the input wins. Ocean age is not used.
- **Marine spill height.** A Priority-Flood from the ocean cells gives each cell the lowest sea level that floods it
  through connected cells. The GPU reads it as `OceanBase`. `IsOceanCell` is `OceanBase < CurrentSeaLevelM()`.
- **Flooding during the run.** `ErosionOceanUpdateCS` runs after the fill. A land cell whose water drains to the ocean
  below sea level (a subsided coast, a drowned valley) gets `OceanBase = water`. `OceanBase` only goes down, so a cell
  keeps the lowest level at which it joined the ocean. Limit: a sill that rises later does not cut the cell off again.
- Ocean cells keep their bed and sediment and get no uplift. `ocean.npy` uses `OceanBase` against the last step's sea
  level.
- `--shelf-fill-m` is removed (2026-12-19): the sea-level test replaces it.

## Cascade levels (2026-12-19)

- A fine level takes its coastline from the coarse level's last step (`LevelOutputs::Ocean`), not from the coarse
  start mask. Coast that flooded during the coarse run stays ocean.
- A fine level keeps the coarse level's evolved seafloor (`PrepareOceanFloor` with `shape_floor` false). Shaping again
  had no coast to measure from in an all-ocean window and set every cell to -4500 m.
- A fine level copies `SeaLevelTempC` from the coarse level. Before, it was 0 C, so 81 to 99 % of each fine window was
  under ice, lowland at 250 m included.
- **Fine levels: time, diffusivity, upsample, channel head (2026-12-20).** The 125 m level was soft (slope p50/p90
  6.8/16 degrees with glaciers off) because it only copied its parent. Four causes, all fixed:
  - **Time (cascade time rule, 2026-12-20; replaces `--fine-time-scale`).** Every level ends at the same time. A
    knickpoint crosses one coarse cell (width L, A ~ L^2, m = 0.5) in L / (K A^m) = 1 / K at every scale, so a fine
    level needs a few 1 / K to grow its valleys inside each coarse cell. Level l >= 1 covers the last
    (levels - l) x `--fine-response-times` / `--base-k` years (default 3 response times: 1 My at L1, 0.5 My at L2 with
    K = 6e-6), and starts from the coarser level's state at that time. The coarse level keeps that state when it gets
    there (`RecordNextStart`, `LevelStart`, files in `level_N/snapshot`). Before, fine levels reran the whole uplift history from the coarse end
    state and overwrote the coarse valleys.
  - **Open: block means still rise** (cand1: +373 m at L1, +366 m at L2 over the coarse level). At L0, 94 % of land
    cells drain more than the 1 km2 channel head, so the river law erodes everywhere and stands in for hillslopes. At
    L1 and L2 only 16 % and 7 % do; the rest lose rock only by talus at the threshold angle and by 0.002 m2/yr
    diffusion, so uplift wins until slopes reach the talus angle. A hillslope law that carries U off resolved
    hillslopes is the missing physics.
  - **Diffusivity.** `D (dx / dx0)^2` still smoothed across about 2 cells at every level. Fine levels now use
    `FineDiffusivity` (0.01 m2/yr), a hillslope value; the level-0 `--diffusivity` stands in for relief that
    1 km cells do not resolve. Its default is now 0.3 m2/yr: 3 held the level-0 slope p50 at 4.8 degrees (now 12).
  - **Upsample.** The plain cubic B-spline approximates and took about 25 % of the relief in the band of 2 to 4 coarse
    cells. Bedrock now uses Catmull-Rom (interpolating); the other fields keep the B-spline, which cannot overshoot.
  - **Channel head (slope-aware since 2026-12-20).** A cell cuts where `A S^2` passes `--channel-head-c-m2` (default
    4500 m2; Montgomery and Dietrich), or where `A` passes `--channel-head-km2` (default 1 km2), whichever is larger,
    each through a smooth ramp. S is the steepest D8 descent of the step's start height. The area term keeps large
    rivers cutting on gentle plains: `A S^2` alone stops a 1000 km2 river at S = 0.001. Effect on the mountain ROI
    (glaciers off): gentle uplands stay smooth hillslope, steep flanks keep dense gullies, L2 slope p50 34 -> 25
    degrees. On slopes steeper than about 0.5 one cell already passes C, so the comb on steep flanks stays.
  Result on the mountain ROI, glaciers off: L2 slope p50/p90 32/50 degrees, 5.8x the 250-500 m relief. Cost: the fine
  levels now erode more in total than level 0, so the land drops (L2 median 2.7 km -> 2.1 km). Known artifacts: straight 45-degree ridgelines and valleys from D8 and MFD
  routing, and planar facets at the talus angle.
- **Talus moves bedrock by the bedrock step only (fixed 2026-12-20).** It used the total height, so a steep sediment
  pile detached the bedrock under it each step. The bed sank up to 12 km below the pile, and sediment reached 13 km.
- **Diffusion uses face diffusivities (fixed 2026-12-20).** The flux between two cells uses `0.5 (D_i + D_j)`, with the
  stability clamp (0.20) on each face. Before, each cell used its own D, so a contact between rocks of different D lost
  or made `(D_i - D_j)(h_j - h_i)` each step. With only diffusion and talus on, level 0 land volume now changes by
  -0.01 % over 500 steps (some flux leaves into ocean cells).
- **Strata talus and scree pull toward `--talus-deg` and `--scree-deg` (fixed 2026-12-20)**, not toward fixed 40 and 35
  degrees, so the flags work with strata on. Found by the 2026-12-20 erosion-variation note.
- The river law has a power of the steepness since 2026-12-27; see "The steepness power".
- **Fine start noise** (`--fine-perturb-m`, default 40, divided by the level): four octaves at 1.5, 3, 6 and 12 cells,
  amplitude rising 2^0.8 per octave, peak-normalized, then times `clamp(0.3 + 5 S, 0.3, 2.5)` of the coarse slope `S`.
  Steep ground gets more relief and flats stay calm. The levels with their own folder keep the one-octave `--perturb-m` noise, and the
  patch also gets "Start relief" (below).
- **Strata benches (fixed 2026-12-19).** The stepped rings were strata benches from the K contrast alone (uniform
  layers and talus-only contrast gave none). The model repeats its layer sequence every 270 m of depth with near-flat
  dip, so every repeat cut the same pair of benches along the contours. `ErosionStrataCS` now:
  - gives each repeat of the sequence its own contrast, `0.15 + 0.85 h^2` from a hash, applied as `K^c`, `D^c` and a
    talus angle blended toward 40 degrees. A few repeats make strong cliff bands; most are mild.
  - jitters the depth by `0.6 x` the mean layer thickness with world-space noise (6, 2.4, 0.96 km; an octave finer
    than two cells fades out), so contacts wander and pinch out.
  - averages the rock properties over five depth samples across the cell's footprint, `0.15 x thickness +
    0.5 |grad h| dx`, so a layer thinner than the cell does not alias into one-cell steps.
  `ddStrata` itself is unchanged. This is look, not physics, like the amplification.

## Depression fill and lakes (2026-12-19)

Planchon-Darboux only lowers water, so it needs start water at or above the true fill. Before this change, the run
started with water at ground level, so no pit was ever filled. Rivers ended in hollows, and 85 % of the land in the
2026-12-19 `lateral_ab` OFF run was in closed hollows.

- The host seeds `WaterH` with an exact Priority-Flood (Barnes 2014, epsilon gradient) from the ocean and the border.
- Each step starts from the last step's water. The first fill pass (`ErosionFillTileWarmCS`) raises it by this step's
  uplift, so a rising sill keeps its lake full.
- Lake fill (`--lake-fill`) is removed (2026-12-20): it made 28 % of the L0 erosion volume from nothing. S1 sediment
  transport deposits instead; lakes that trap all inflow are S2.
- `lake_depth_m.npy` ignores cells under more than 1 m of ice. `water_surface_m.npy` is the GPU water surface.

Result on the `lateral_ab` patch (832 x 832, 1 km, 500 steps): lakes went from 85 % of the land (OFF) and 6.9 % (ON,
median depth 97 m, deepest 1006 m) to 0.3 % and 0.5 % (deepest 23 m OFF, 190 m ON). Subsiding basins (uplift down to
-0.25 mm/yr in the input) now fill as sediment plains or flood from the sea.

## Sediment transport S1 (`--deposition-g`, 2026-12-20)

Yuan et al. (2019), single grain. The fluvial cut and the lateral bank loss of the step are the source E (m/yr);
the flux Qs (m3/yr) runs down the same MFD graph as the water, and each cell keeps a share of what reaches it:

    Qs_out = (Qs_in + E a) / (1 + G a / Q)        D a = (Qs_in + E a) G a / (Q + G a)

Q is the drainage area of the step (precipitation-weighted, so the water flux at 1 m/yr), a is the cell area. With
a = 1.56e6 m2 (L0) and G = 1, a river with Q = 1e9 m2 passes 99.8 % of its load on, and a headwater cell with
Q = 3e6 m2 passes 66 %.

- `ErosionSedFluxJacobiTileCS` is the area gather with this source and factor (`--area-passes` passes, warm start from
  the last step's `SedFlux`). Ocean and border cells are sinks: their inflow is the export.
- `ErosionSedDepositCS` adds D dt to the sediment. It runs after Lateral (Lateral sends 65 % of the bank it cuts into
  Qs; 35 % stays as floodplain).
- D is never negative. A conservative form (D a = Qs_in + E a - Qs_out from one stored field) closes the mass exactly,
  but where a route changes in a step the gather lags, D went negative, and on cand1 that dug holes 640 km deep.
- Convergence check: the deposit pass stores |Qs_out - (Qs_in + E a) keep| in `TransportDist`; the host prints it
  against Qs at the end of each level. cand1, 8 passes: 0.04 % (L0), 0.09 % (L1), 0.001 % (L2) of the flux; worst 1 %
  of cells 0.4 %, 3 %, 0.02 %.
- G = 0 turns S1 off. Default 1. Sediment erodes at up to 4 K (full at 1 m of cover).
- **A deposit first makes good the rock cut of the same step and cell (2026-12-22).** A river that cuts more than it drops runs on
  bare rock: ksn = (1 + G) U / K (test T11). Before, the full cut and the full deposit were booked apart, so each step turned rock
  into loose sediment, nearly all rock wore at 4 K, and rock strength hardly counted.
- Output: `sed_flux_m3yr.npy`. Cost on cand1 L0: 1.76 -> 2.10 ms per step.

## Below-sea lakes, Roering creep and cascade calibration (2026-12-20, round 3)

- **Below-sea lakes.** A closed basin whose filled water surface is under the sea traps all sediment that enters it
  until it is full to the spill height (`SedOutflowM3Yr`); the rest passes on. The depth is measured from the ground
  before this step's cuts, because the surface was filled before the cuts. Only below-sea basins trap: trapping every
  pit filled hillside pits flat and made sediment tables (L1 slope mode 24.5 to 5.5 deg). Land that drains to the ocean
  below sea level already floods (`ErosionOceanUpdateCS`).
- **Roering creep** (Roering et al. 1999) in `ErosionDiffuseCS`: per face q = D S / (1 - (S/S_c)^2), S from the normal
  step and the mean tangential step over the diagonals, S_c the lower talus tangent of the two cells, r = S/S_c capped
  at 0.95. Talus stays as the landslide stage for S > S_c. The explicit limit follows the flux Jacobian
  D (1 + r^2) / (1 - r^2)^2 (x200 at r = 0.95), not D / (1 - r^2): the host substep count uses it. T12 tests it
  against the closed-form 1-D profile.
- **Soil on a river bed (`--sediment-k-factor`, default 4).** Loose sediment wears 4 times as fast as the rock. Soil of thickness s takes the time of
  s / 4 of rock, and the rest of the step cuts rock at the speed of rock. In the solve a cell cuts to the higher of two heights: the one for soil alone, and the one
  for rock with the ground lowered by s (1 - 1 / 4) first. Both agree where the cut just reaches the rock. Before 2026-12-25 a metre of soil made the whole cut of the
  step 4 times as fast, also in the rock below it: creep brings a little soil in every step, so the land stood a third too low in T46, and its height depended on the time step.
- **A river cuts through its own silt.** In one step a river drops metres of silt, and that dams its valley. Such a hollow is no lake: a lake cell is spared from the cut
  only where the water is deeper than the silt that fell there in the last step (`SiltDrop`, one float per cell). Without this rule a dam stopped the river for a whole step,
  and the land stood higher the longer the step was: 20 % between 15 and 5 ky at K 1.4e-5, now 2 %.
- **No K per level (2026-12-22).** `--level-k-scale` is gone; see "One K for every cell size".
- **T10 compares the solvers with D8.** fastscapelib cuts with (A w)^m per receiver, we cut with A^m w (the goSPL
  form, kept so that one channel's cut does not depend on how the grid splits its flow). With one receiver they are
  equal. The reference also uses zero-flux diffusion at the border, as ours: fastscapelib's fixed border took about
  260 m of mean height. Result: run C +2.7 %; the MFD law alone gives +69 %.

## Basin fill supply (2026-12-20)

The patch U is the basement rate. Where the planet filled a sinking basin (`basin_fill_km`), its surface held because
sediment arrived as fast as the basement sank; erosion got the subsidence without the fill and dug dry holes (cand1 NE
basin: start 2.3 km, U -0.61 mm/yr, end -2.2 km median, -7 km deepest). Now each cell gets a sediment supply
`max(-U, 0) smoothstep(0.2, 1.0, basin_fill_km)` in m/yr (`PatchData::SedSupply`, upsampled to the fine levels like U),
added as sediment in `ErosionUpliftCS`. The ledger's Uplift contract is "sediment gain = supply dt" (audit field
`SupplyExpected`). cand1: NE basin ends at 2.0 km on 3.6 km of sediment; land below -100 m 78632 -> 299 cells.

## Diffuse rounding bias (2026-12-20)

A creep loss far below one float ulp of the bedrock height rounds to no change, while the matching gain lands exactly
in the thin sediment layer of the neighbour. With many substeps this made mass: +1.4e6 m3 per step at 156.25 m cells
and D = 1 (499 ledger breaks per run). It grows with the substep count and with height (each power of two doubles the
ulp). `ErosionDiffuseCS` now applies small changes (under 64 ulps) to bedrock and sediment with stochastic rounding
(`AddUnbiased`): whole ulps, the last one with probability equal to the remainder. The hash must change every substep
(it mixes the step and the change itself). A hash of the cell's own values alone repeated the same draw while the
value stayed stuck, and kept most of the bias. After the fix: 0 breaks at D = 0.002, 0.25 and 1 on cand1, +1.3e4 m3 per
step at L2 with D = 1. A float32 numpy copy of the pass (rounding off: +1.3e5 m3 per step on a 256 x 256 block, on:
about 1e2) confirmed the cause.

On very high ground at 156 m cells a small gain stays: 1e-5 of the volume moved, in every step. It can pass the ledger's limit (1 to 24 breaks at site C). Over a run it adds 1 to 3 cm.

## Growing folds and plains swells (layer `amplify`, 2026-12-23)

`Amplify.slang` runs once before the first step, on the first level below the parent. It changes the uplift only, and it keeps the mean uplift.

- **Folds grow where the crust is squeezed** (`--fold-growth`, 0.6). The planet gives the squeeze (`vel_div` below zero). The arches and troughs are those of the rock layers, so
  a ridge that rises has an arch in the rock below it. A belt that is dead gets nothing: its ridges come from hard and soft layers alone. The patch tool writes the rate
  (`fold_growth_m_per_yr.npy`, patch README "Growing folds").
- `--fold-growth` is the share of the squeeze that goes into folds. 1 is the upper limit, because crust that is squeezed also gets thicker. At the squeezed test coast a ridge stands
  83 m above its troughs at 0, 112 m at 0.3, 146 m at 0.6, 160 m at 0.8 and 190 m at 1 (mean of four). Troughs near the shore go under the sea, and the arches stay as long islands.
- **Why not `edot`:** the strain rate does not say if the crust is squeezed or stretched. The old rule used it with percentiles of the patch, so parent and patch disagreed about the same ground.
- **What this replaced:** fold waves of its own (Gabor noise) in the uplift and in the rock strength, with a boost for old belts. The rock layers already do that. Without it the maps were
  nearly the same.
- **Basin fill folds too.** The old drawn folds faded out under basin fill. Growing folds must not: the crust under the fill and the fill itself are squeezed together, as in the Zagros.
  The squeezed test coast lies on 2 to 4 km of fill, and with the old rule it had no folds at all (T34 has such a basin). The plains swells still fade out there.
- **Zero mean:** a local mean over 25 km is taken off the folds, then the exact mean of the whole land. The second step moves all ground a little (3.5 m in 7.5 My at the test coast), and it
  depends on the patch. Neighbour tiles need one agreed value.
- **Plains swells** are broad rises: the positive part of 60 km + 140 km noise, after the local mean, with a soft gate on roughness and band strength. Swells with two signs sank plains by up to
  700 m and drowned their coasts. Their size still follows the uplift of the patch's own plains.
- Tests: T34, `FoldsGrowOnlyWhereTheCrustIsSqueezed`.

**Waves cut to a wave base of -5 m** (`Coastal.slang`), not to +1 m. The +1 m stop left flat remnant islets that nothing removed. Below the sea a cell is cut only with at least two open-ocean
neighbours, so closed basins below the sea are not deepened. Islets, bars and shoals made of sediment need marine transport (S2).
Only ground below 420 m is cut. Test T7: a low island, where the shore that faces the wind loses the most.

## Block-mean anchoring (2026-12-20)

The coarse level is the truth at its scale; a fine level adds detail. Without a tie, a fine level with more resolved
relief and its own K drifts away from the coarse mean (+343 / +304 m on L1 / L2 with the `fill_cal25_frt12` flags).
A clamp on the heights made plateaus. Anchoring corrects U instead:

- Target: the coarse level's final height (bed + sediment), held constant over each coarse cell. The fine level starts
  from the coarse snapshot, so the target is where the coarse level ends, not where the fine level starts.
- Blocks of N x N coarse cells (N = 8: 32 fine cells on L1, 16 on L2). Every 25 steps the host reads bed and sediment
  and takes the land mean of (height - target) in each block. Ocean cells, the border and blocks under 1/4 land skip.
- Deadbeat control per block: drift = (e - e_prev) / W - rate_prev, rate = -drift - e / W, bound +-2 mm/yr (W is the
  window, 25 steps). The correction removes this window's error over the next one and cancels the drift it measured.
- Bilinear weights between block centres spread the rate over the cells (no block edges in U). The host writes it to
  `AnchorU` (a host-visible buffer, written only after a readback has waited for the graph), and the uplift pass,
  the fill start and the audit all use U + AnchorU. The ledger books it as uplift, so it adds no breaks.
- The bound of 2 mm/yr holds for each cell too. On a few high cells the weight below is about 10, and the bed there fell
  by 2 km in 30 steps. The cost: such a block follows the coarse level more slowly.
- It moves mass up or down only at the block scale. Inside a block the fine physics shapes the valleys and basins.
- Inside a block the correction goes mostly to high ground: weight 0.1 + (h - low) / (high - low), scaled to a block
  mean of 1. A uniform correction moved valley floors too, and dammed valleys into lakes up to 650 m deep on L1. The
  block low, span and scale are interpolated between block centres like the rate: taken per block, the weight
  jumped at block edges and printed the blocks into the terrain as flat rectangles and square lakes.
- **The anchor follows the rock (2026-12-25).** With a mean of bed + silt, a basin that fills with silt passes the target,
  so the anchor pushed its rock down, and the deeper hole took more silt. That made most of the lakes that a parent does not have (`coast`: 2,153 cells, 128 without an anchor). So the mean and the target count only rock, as for held lakes.
  Which cells are land, and which ground is high in a block, still come from the ground. Without the layer `lakes` it holds the ground: the parent's rock through time comes with its lakes. Unit test `SiltDoesNotPushTheRockDown`.
- **On plains the correction is even.** Under 300 m of relief in a block the weight fades to 1 for all cells (`AnchorWeight`). The highest cells of a plain are
  bumps of a few metres: with the whole correction they grew into lumps with square pits between them (156 m cells, site N).

## Lakes S2 (layer `lakes`, 2026-12-20)

A hollow holds a lake only if its water balance says so. Every step the host reads the terrain and solves
fill-spill-merge (Barnes, Callaghan and Wickert 2021) on it:

- **Pools.** Each cell drains to its steepest lower neighbour. A flat drains breadth first to its lower edge, and a flat
  with no lower edge is one pit. Every cell joins the pool of the pit (or the ocean) it drains to. Two pools touch at
  a saddle, the lowest max(g_i, g_j) over their shared edge.
- **Balance.** A pool fills until its inflow equals its loss, (E + seepage) x lake area. Inflow is the precipitation
  on its catchment plus what full pools upstream pass on (their inflow minus their own loss). If the loss at the
  lowest saddle is still smaller, the pool is full and spills there. Two full pools that spill into each other merge
  into one lake and are solved again.
- **Evaporation** E = `--lake-evap-m` x max(T, 0) / 20 C (default 1.2 m/yr), T from the sea-level temperature and a
  lapse rate of 6.5 C/km at the pool's spill height (an approximation: the lake surface is lower). No humidity term.
  `--lake-evap-m=0` with `--lake-seep-scale=0` keeps every hollow full; a dry world sets both high.
- **Seepage** per rock family of the floor (`k_FamilySeepMYr`: limestone 2 m/yr, mafic volcanic 1, sandstone and
  regolith 0.5, shale 0.005), times `--lake-seep-scale`. Lake mud seals the floor: 5 m of sediment brings it to 0.01.
- **Output to the GPU.** `LakeWater` is the water surface for the warm fill pass of the next step (`LakeEpoch` names
  that step), and `LakeState` is 0 dry, 1 open lake, 2 closed lake, 3 the dry floor of a closed basin.
  `LakeWater` stands at the spill level of an open lake and at the rim of a closed basin. From the outlet it steps up two
  float ulp per straight cell and three per diagonal one, close to the smallest slope that the float surface holds (a few
  cm over 100 cells at 2 km). Dry land gets the usual eps routing fill.
- **Sediment.** Only marked cells (state 1 to 3) trap; eps water on a dry flat is not a lake. A lake fills to its surface
  and a closed basin to its rim, and the rest goes over the outlet. No cell keeps all it gets: that rule made towers of
  up to 2,700 km, where one cell took a whole river.
- **Water of a closed basin.** `LakeLoss` holds what the basin loses when it is full, on its last cell before the outlet,
  and the drainage gather takes it off there. So a closed basin sends no water on, and a river that it cannot take
  goes over the rim. The river cut works on dry floor (3), but the route there goes up to the rim, so it cuts little.
- **Sediment of a closed basin.** The cell that loses the water keeps the same share of the sediment (`LakeSed`). After the
  step the host spreads it over the floor of that basin, lowest cells first (`SpreadBasinSediment`), and the next uplift
  pass adds it (`LakeFill`; the ledger books it as supply). Before, it all settled on that one cell, and the pile raised
  the rim. A river still builds a delta to the rim on its way. The start state of a finer level misses one step of it. T22.
- **Ocean.** Closed lakes (2, 3) below the sea are not flooded by the ocean update (a Dead Sea).
- Test T13: a bowl (lake area = Q / (E a), exact) and two bowls in a chain (the lower lake holds all the inflow less
  what the upper lake loses, exact). The first version took one branch of the flood tree as the inflow (-24 %).
- Ice: a cell under more than 1 m of ice is never lake and adds no loss, so a hollow in a glacier surface fills and
  spills. Counting ground with ice made 1 to 3 cell "lakes" up to 700 m deep on L1 and L2.
- Output `lake_state.npy` (the last update). `scripts/erosion/lake_map.py <level dir> --out X.png --contour-m N` draws a
  topographic map: hillshade, hypsometric tint, contours, open lakes blue and closed lakes teal by depth, the bed's
  shading fading as exp(-depth / 25 m).

## How the lake solver stays fast (2026-12-22)

The host solves the lakes in every step, so this is most of the time of a run. On cand1 at 768 x 768 a solve took 107 ms, and now
9.5 ms. `tests/unit_tests/planet_erosion/ReferenceLakes.cpp` has the same rules as plain loops. `planet_erosion_tests`
compares every output of both, bit for bit, on 1500 random terrains. Change the reference first when you change a rule.

- **Order-free rules.** `SaddleBetter` is a total order (1 mm height bins, then kept, drop, hash, height, cell), and the sums use
  whole units (`k_SeepUnitMYr`, `k_SourceUnitM3Yr`). So the result does not depend on the order of the cells or the containers.
- **Drains.** Eight cells at a time (`math::FloatVector8`). Only cells with no lower neighbour go to the flat search.
- **Labels.** A cell holds its pool or a pointer down its water path. Each pass replaces pointers by what they point at, with
  gathers, so the paths halve. Following each path cell by cell spent its time on mispredicted branches.
- **Saddles.** A pair of cells is looked at once, for both pools. Most pairs lose against the best height without more work.
- **Wet cells.** The cells of a pool below a level come from a search up the drains from its pit, not from a list of the pool's
  cells. A merged pool goes on from the rim that its parts reached (`CountPoolBelow`).
- **The fast flood** (`EpsFlood`). A cell takes max(ground, lowest neighbour + eps). When its ground is one diagonal step or more
  above *any* neighbour with water, that is its ground, whatever the order. So wide sweeps and then a queue settle the slopes, and
  only cells beside ground that the flood can raise go through the heap.
- **Lakes before the flood.** A lake's level needs only the water of the cell it spills into. Where that cell runs down to the
  ocean or another lake on such slopes, the lake fills in dependency order with no flood (`FillLakesInOrder`). About ten lakes
  per solve need the flood; the lakes that wait for one fill right after it.
- **Transfers.** The state comes back in buffers that stay mapped, in cached memory, and all copies start together. Uplift is read
  once, precipitation after each orographic update, ice only on a level with glaciers.
- **Tried, no gain:** more slope sweeps, a second set of sweeps after a big lake fills, a queue loop with no branches, streaming
  stores to the mapped buffers (`memcpy` reaches the PCIe limit, and the pointers are only 16-byte aligned).
- **Timers.** Each level prints its host time by stage (`ErosionTimers.hpp`). "gpu wait" is the wait for the step's GPU work.

## Host precision (batch A, 2026-12-20)

- **One Priority-Flood** (`ErosionFlood.hpp`, a template on the height type). The step is eps on a side and eps x sqrt(2)
  on a diagonal, as in the GPU fill. With `float` the arithmetic is the GPU's, so a fill that starts the GPU
  Planchon-Darboux passes is at or above their own fill (they only lower). The start fill used a flat eps before, so
  a diagonal could start under the GPU fill.
- **Lake output.** The lake solver works in double, but its routing flood runs in `float` on the GPU's ground sum
  (bed + sed + ice, in that order), and each seed is at least its float ground. A level rounded to nearest could fall
  half an ulp under the spill cell before. The solver's cell area is `DxM^2` in double, not the float uniform.
- **Signed distance (`ComputeSignedDistanceField`)** is in double (f + q^2 is exact past 2^24), leaves cells with no
  target out of the envelope (a 1e20 stand-in gave noise), and subtracts half a cell: the coast lies between the
  last ocean and the first land centre. A shelf width of 0 has no shelf.
- **Ledger floor** is 4 ulp of the highest height per cell (at least 1e-3 m), and lateral, coastal and glacial count
  their 2 passes.
- **Fill eps check.** The run warns when `FillEpsM` is under 4 ulp of the highest ground. At 1e-3 m it is: about 2
  ulp at 4 km and 1 ulp at 8.9 km (L0 of cand1).

## Shader precision (batch B, 2026-12-20)

- **One sea level.** `ErosionStepAdvanceCS` computes the sea level of each step once (sin of the fraction of a period
  only) and stores its float bits in `StepState[1]`. `CurrentSeaLevelM()` and the host lake solver read that value,
  so the GPU coast and the lake seeds agree on every cell. The start fill, its seeds and its land sources all use
  `MarineSpillH < sea` (the land sources used the input sentinel before).
- **GPU distance field** (`ErosionEdt1DCS`) as the CPU one: +inf for no target and left out of the envelope,
  q^2 - v^2 as an exact integer product, half a cell off each side. The combined value is capped at 1e6 cells,
  because the Catmull-Rom upsample has negative weights and inf would give NaN.
- **Frost** factors (K 1.25, D 0.60, talus 0.15) come from the uniforms; the host CFL reads the same D factor.
- **Amplify roughness** sums heights relative to the centre cell (float cancellation in E[h^2] - E[h]^2).
- **Orographic** spacing is per axis when a patch larger than the FFT is resampled; a zero wind prints a warning.
  Still open: the orographic relief uses the start sea level, not the swing.
- **Deferred to planet scale:** float origins (3 cm ulp at 440 km; a patch-local origin needs a periodic noise hash,
  or levels and seams lose continuity) and a per-patch height datum (gains 1 bit here: heights are from sea level).
  The diffusion CFL stays 0.20: Roering diffusivity grows with slope inside a step.

## Rates per step

Some rules were tuned per step at `dt = 15000 yr`. They now scale with `DtYr / k_RefDtYr`: the lateral bank cut and
the glacial till. The glacial cut already used `dt`.

## Rules for the passes

- **Glacial (steady ice, 2026-12-20).** A glacier adjusts in about a century and a step is 1875 to 15000 yr, so
  each step computes the steady glacier, not ice motion through time (the shallow-ice flow needed about 10^5 substeps).
  - `ErosionIceReceiverCS` routes ice on the filled surface with its own MFD exponent (4: ice gathers into valleys).
    `ErosionIceFluxJacobiTileCS` sums the mass balance b = min(2, 0.007 (z_s - ELA)) m/yr down that graph, clamped at
    0 (the terminus is where the flux has melted). The ELA is the 0 C level of the lapse-rate temperature. Output:
    `ice_flux_m3yr.npy`.
  - Thickness carries the flux by deformation: H = ((1 - f_s) q / (c S^3))^(1/5), f_s = 0.5, c = 2.2e-5, S from the
    smoothed ice surface. Caps: 200 kPa on the surface slope and on the steepest bed drop (crests keep thin ice). Ice
    fills closed basins of the filled surface: without that, a trough the ice deepened lost its ice below the snowline
    and became a lake, so the ice sat on the spurs.
  - Abrasion E = K_g u_s, u_s = f_s q / H, K_g = 5e-5 /m times `--glacial-strength` (default 1). The cut fades in over
    5 to 50 m of ice and is at most H/8 per pass.
  - Diffusion and talus act on bed + sediment.
  - **River under ice.** A river still cuts under ice, but not below the lowest ground that it flows to. The stream power
    solve works on the surface with ice, and the ice refills each cut, so without this limit a river cut a whole valley
    860 m below its outlet (test T23).
  - **How deep a glacier digs.** Its bed may climb toward the outlet by 20 m per km at most, and the cut fades out from 14. Real
    glaciers stop where the bed climbs 1.2 to 1.7 times as steeply as the ice surface falls: meltwater freezes on its way up and
    leaves the debris as a cover (Alley et al. 2003). One surface slope of 0.012 stands for every glacier: the slope of our
    ice surface is bumpy, and each bump let the bed go deeper for good. A glacier dug a valley 3 km down to the sea without
    the limit (test T24), and pits of 2 km behind the patch border, which never erodes.
  - The way to the outlet (`BareWater`) is an eps flood of the ground without its ice, on the host, every fifth lake update
    (about 2 ms per step). The ice routing does not do: over a hollow full of ice it is flat, so bumps turn the flow back
    into the hollow, and the deepest bed then counts as the way out.
  - `--glacial-first-level` (default 1): late glaciation. Glaciers over the whole cascade cut the peaks down to the
    snowline (the glacial buzzsaw) and then mostly melt away. Level 0 builds the river valleys; the glaciers carve
    into them.
  - **Ice must not hold itself up (2026-12-25).** The rule for closed basins read the filled surface, and that has the ice on it. So the ice was never thinner than
    it had been: at 98 % of the icy cells the rule and not the flux set the thickness. Usual runs give glaciers little time, and there it stays small. In a tree of six levels the first one has 6.9 My, and half of `coast` lay under 1.9 km of ice with sheer walls, at 16 C.
    Now the rule reads the flood of the ground without its ice (`BareWater`). Same tile: median 61 m in place of 1992 m, 942 m at most, in the deep troughs. Test T42.
  - **Ice across the border (2026-12-25).** A level got water and sediment from its parent at the border and no ice, so each glacier ended there. The parent keeps its ice flux and the ice's own
    weights at each window (`IceFluxFrames`, `IceRouteFrames`). `BuildEdgeInflow` sums what crosses the border, and the cells one in from it start with that flux (`IceInflow`). The first level with glaciers has a parent without ice, so none enters there.
  - Open: crest ice is still about 80 % of trough ice. Glacial cycles (an ELA swing over 100 kyr) are future work.
  - Model and sources: Hergarten 2021 (esurf 9, 937), Liebl et al. 2023 (GMD 16, 1315), Cordonnier et al. 2023.
- **Lateral.** Major rivers only (50 km2 of drainage area). The playa rule is removed: it added up to 0.35 m of
  sediment per step from nowhere. 65 % of the bank it cuts goes into the S1 flux.
- **Diffuse border.** No flux crosses the patch border (2026-12-20). Border cells never uplift or erode, so as fixed
  walls they fed mass into the interior every step (cand1 L0: +7,938 km3). Ocean neighbours stay sinks at sea level.
- `run.json` records `glacial_strength`, `sea_level_temp_c`, `lateral_strength`, `shelf_width_km`,
  `cascade_levels` and `gpu_amplify`.

## One K for every cell size (2026-12-22)

K is a property of the rock, so all levels use `--base-k` (default 4e-6, see "The dials"). Factors per level hid two faults of the
law, and they were fitted for one rock and one uplift rate. A wall must wear back by the same distance at every cell size (test
T25: 1250 against 312 m cells; it was 3.0 and 2.6 times faster on the large ones, now 1.26 and 1.26). The two faults:

- Rock that turned into loose sediment (section "Sediment transport S1").
- **Headwaters inside a cell** (`StreamAreaRoot`, `--headwater-m`, default 156.25). A cut moves up a stream at K sqrt(A), and A is
  small near the divide. A large cell used the area at its outlet for the whole crossing, so it skipped the slow part. Now it takes the
  crossing time, the integral of ds / (K sqrt(A)). A river and a wall differ: on a wall the water runs in lanes that are one cell
  wide at every cell size, so a large cell stands for several small streams side by side. The two cells beside the way of the water
  tell which case it is. A cell no larger than `--headwater-m` uses the plain law.
  A lane is `--headwater-m` wide at every cell size. Until 2026-12-25 its width followed the distance between streams, up to the size of the cell, so large cells
  cut 1.4 to 1.5 times faster; the old rule for soil on a river bed hid it. In a hollow no neighbour is lower, and the cell counts as a river. Before, it
  looked east for its neighbours, and the land depended on its direction (T44).

Steady block uplift, coarse mean against fine mean: 11 to 24 % too high at 1250 m (with the old law 55 to 74 % too low).
`--fine-response-times` / K is the time span of a fine level, so a higher K shortens it: at 4e-6 the 312 m level covers the last 1.3 My, the 156 m level 0.6 My.
A lower K also gives a planet with higher mountains (6.2 against 5.1 km for the high ground of the test area), for example one with low gravity.

**Limit: long wear of a high plateau.** T25 wears a wall back by a few km. When a wall wears back by tens of km, the wear still depends on
the cell size: 80, 75, 66, 50 and 35 km at 5000, 2500, 1250, 625 and 312 m. The main rivers cut back at much the same pace. The ground between
them does not, because a grid puts valleys two cells apart. The cause of the slower wear on fine cells is not known. It is not small relief on the plateau (tested), the
split of the flow over several neighbours, the channel head, the sediment or the time step. In a real patch the 5 km parent stands about 200 m
lower than its 1250 m child, almost all of it on ground that started above 3 km.

## Rain of a fine level (2026-12-22)

- **It follows the parent through time** (`BuildRainHistory`, a frame every 25 steps). Before, a fine level kept the rain of its start. At site C
  the parent's rain went from 0.31 to 0.58 while the wall wore down, and the wall of the fine level stayed high because it got half
  the water.
- **Only ground that the parent does not resolve makes new rain** (`ParentM` in `ErosionOrographicTransferCS`): the transfer function
  leaves out what a blur of one parent cell keeps. Before, the large mountains counted twice (correlation with the parent's rain 0.48, now 0.97).
  The rain strength is the same at every level.
- The land mean of a level's rain still equals that of its base rain. With only small ground in it, that correction is close to 1.
- Test T26.

## Inherited lakes (`--lake-min-depth`, 2026-12-22)

A level takes the large lakes of the level above. Without this a lake that crosses the border drained there: the border stands on the
coarse level's ground, which is the lake's bed. In the test area L0 kept 12 km2 of a lake that covers 34,000 km2 of its window.
The loss fed itself: no lake, no trapped sediment, no weight, so the crust did not sink and there was no basin.

- **What counts.** A lake whose deepest point is at least `--lake-min-depth` (10 m), with all its cells (`LargeLakeLevels`). A smaller one is
  a seasonal pond: it stays in the water routing, and the next level does not get it. `lake_kind.npy`: 0 dry, 1 seasonal, 2 lake.
- **The water level on the border.** A border cell beside such a lake stands at the lake's level: for the fill on the GPU (`PinnedWater`),
  the lake solver, and the first flood. The level goes in the second value of `EdgeInflow`, which a border cell does not use.
  Its ground still follows the coarse ground, so nothing slides off it.
- **The basin and the rim.** `LakeBedController` compares the mean top of the rock in each coarse cell of the lake and its rim with the coarse
  level's, every 25 steps, and sets the uplift that closes the gap, by 2 mm/yr at most. The ledger books it as uplift.
- **The rock, not the ground.** With the ground as the target, each new delta pushed the floor down: the lake took 838 m of sediment, against
  536 m on the coarse level, and got holes 1,200 m deep. With the rock it takes 525 m, and the level's own rivers fill the basin.
- **The block anchor steps aside** inside a held lake (`Share`), and leaves out each of its blocks that is a quarter lake or more. (Until 2026-12-23 one lake
  cell was enough. On a low coast the block then sank below the sea, a square bay, and the cells at its edge rose without a limit, a square ring of hills.) It follows the ground and moves high spots most, so the two
  controllers fought over the lake floor: 148 m rms off at 312 m cells, against 25 m, and the lake broke up into pits and islands.
- **Result in the test area**, with "Mud under lakes": the same water level, 93 % of the lake cells shared,
  sediment 658 against 664 m, lake volume 3,600 against 2,400 km3. The next two levels share 81 and 86 % of the lake cells.
- A closed lake counts up to its highest wet cell, because the solver's surface over it is the rim of the basin.
- `--lake-min-depth=1000000` hands no lake down. Tests: T30, `test_erosion_inherited_lakes.cpp`.

## Rock layers move with the rock (2026-12-22)

The rock at a cell comes from a height IN the rock, not above the sea: the bedrock height minus how far the rock rose (`RockRise`). The first
version took the height above the sea. In the test area a quarter of the land rises by more than 10 km in a run, so ranges rose through layers that
stood still, and a range that had lost 13 km of rock still showed the same sandstone.

- `ErosionUpliftCS` adds the uplift, the rebound and the anchor to `RockRise`. A finer level gets it from its parent. Uneven uplift tilts the layers.
- **The cover has a bottom.** `CoverThickness` comes from the patch (`cover_m.npy`; 3 km everywhere without that file). Where more rock is gone than that (`WearH`), the
  basement shows. So worn ranges get a core of gneiss or granite with the cover on both flanks. The `basement_depth_m` of the model does not count here.
- **One stack for each terrane and kind of cover** (patch README, "Rock of a terrane"): `StrataModel` is an array, `StrataIndex` says which one a cell has (`stack_id.npy`).
- **Bands, faults and folds are fields** of the patch (`RockStructure`; patch README, "Fields along the folds"). Finer levels interpolate them. Without the files there are none.
- **The layers alone say how hard the rock is** (the author's decision, 2026-12-22). `KMult` is damage: crushed rock and seams. Before that, granite counted as hard twice.
- **Thick groups, thin beds.** The layers are 200 to 800 m thick, so L0 can show them. Beds of 40 to 90 m inside them make a layer up to 1.7 times harder or softer.
  They fade out where a cell spans more depth than one bed. That depth counts the slope of the ground against the dip of the layers.
- `--rock-contrast` sets how much the rocks differ in strength: 0 = all rock alike, 1 = our rock table as it stands, 1.8 = the default (the author's choice, for now). It turns around a
  middle rock of 0.5 that keeps its strength (`ContrastedStrength`; the rock at the surface of the two test places has a geometric mean of 0.47 and 0.55). So `--base-k` alone sets how high the land stands.
  A plain exponent made all land harder too: from 1 to 2.3 the mean height of the coast rose by 30 %. Now it falls by 13 % from 1 to 2.1, and at the first patch by 5 %.
  Above 1.8 single granite peaks of the 5 km level pass 14 km. `--fault-softness` scales the old faults (default 1).
- Outputs `rock_rise_m.npy`, `cover_m.npy`, `rock_layer.npy`, `rock_family.npy`, `strata_index.npy`. Tests T31, T32. The rock pass reads `WearH` as it was at the start of the step (`BindFrameStart`): the rivers write it later.

## The cover knows its rock (`cover_fill_m.npy`, `cover_lava_m.npy`, 2026-12-24)

The cover has three parts, from the top: basin fill, flood basalt, and the layers of the terrane. The planet wears them off in this order. Without the two files the layers of the terrane are all of the
cover, and at the place `old` 1.9 km of basalt wore like shale.

- The shader compares the rock that is gone since the start (`WearH`) with the bottom of each part (`FillAndLavaShare`). A cell on a slope sees more than one part, so it takes a share of each.
- **Basalt** is the lava rock of the volcanoes. **Basin fill** is the middle of sandstone and shale in the rock table (K multiplier 1.2): our choice, no source.
- **Fill with layers** (`fill_stack_id.npy`): the fill takes its rock from the layers of that stack, as red beds do in dry basins (patch README). Its beds lie flat over the folds, because fill is younger. 0 or no file = plain fill.
- `rock_layer.npy`: 18 = basalt, 32 = plain basin fill, 33 and more = layer 0 and up of the stack of the fill. `rock_family.npy` calls plain fill sandstone.
- Tests T39 and T47. A patch without the files keeps its bits.

## Basement rock by depth (`--basement-grade`, 2026-12-24)

Rock from deeper crust is harder. Where enough rock is gone, slate, then gneiss, then granulite come to the surface (`GradedRockProps` in `Core.slang`, table in `ErosionRocks.cpp`).

- **Depth** = what the planet wore off (`exhumation_km.npy`) + the wear of this run. So a range that rivers cut down gets a harder core while they cut.
- **The steps are at 10, 20 and 28 km**, each blended over 3 km, for crust that warms by 25 to 30 degrees per km. The rock never passes the grade at the bottom of the crust (`bottom_grade.npy`).
- It changes the basement only, never the cover. The two rocks of a basement change apart, so the bands along the folds stay, with less contrast the deeper the rock:

| K multiplier, before `--rock-contrast` | Above 10 km | Slate | Gneiss | Granulite |
|---|---|---|---|---|
| Shale | 1.4 | 0.70 | 0.55 | 0.35 |
| Metamorphic rock | 0.55 | 0.55 | 0.40 | 0.30 |
| Granite | 0.25 | 0.25 | 0.25 | 0.25 |

- Slate and gneiss are inside the ranges of Zondervan et al. 2020. Granulite has no source: it is our estimate.
- `--basement-grade` scales the change: 0.5 = the default (the author's choice, 2026-12-24), 1 = the table with the full `--rock-contrast`, 0 = one strength at every depth.
  At 0.5 with a contrast of 1.8, gneiss wears at 75 % of the rock that it was made from. The table without any contrast says 73 %.
- Test T37. `rock_family.npy` does not name the grades yet.

## Cracks (`--cracks`, 2026-12-25)

Basement that no mountain building has cracked wears more slowly and stands steeper. The patch says how cracked it is (`log_joints_per_m.npy`; patch README, "Cracks").

- **The reference is the rock of a young belt, 10 joints per metre and more.** There nothing changes, because `--base-k` and the cliff angles were set for such rock. So cracks only make rock harder, never softer.
  The first version took 3 joints per metre as normal: belts wore 2.9 times faster, `base` fell from 8.6 to 5.1 km, and `coast` lost a third of its land.
- **Wear:** K goes with the square root of the joints. Neely et al. 2019 have 5 times the joints with 2 to 5 times the wear, from one pair of places, so an exponent of 0.43 to 1. Massive rock (0.1 per metre) is far outside that range.
- **Cliffs:** 11.4 degrees more for each tenth of the joints, at most 8 degrees. That is Neely's range (49 and 57 degrees), and nothing beyond it.
- It acts on the basement only. The cover has its own table, and its layers hold their bedding already.
- **Not counted twice:** young faults, seams and `K_mult` make belts softer, and this makes the rest harder. Deep rock is harder through `--basement-grade`, and the depth rule of the cracks touches 1 % of the land.
- 0 = off, 0.5 = the default, 1 = our law. Mountains keep their height, and quiet shields become smooth tableland with a few deep canyons. Test T40.

## Only soil creeps (`--soil-rate`, `--cliff-angles`, 2026-12-24)

Creep is the slow slide of soil. `ErosionDiffuseCS` also moved bare rock, so it rounded every wall: at 156 m cells in `base` 1 % of the granite stood over 45 degrees.

- **`--soil-rate`** (mm/yr, 0 = off): bare rock turns into soil no faster than this, times the creep multiplier of the rock, and more slowly under soil (e-fold 0.5 m). Creep moves only soil.
  So hills that wear slowly keep their soft shape, and ground that rivers or ice cut faster goes bare and steep, until talus takes it.
- The soil flows as one arrow down the slope, at most a quarter of what the cell has per substep, and each face takes the part of the arrow that points through it. That keeps the mass exact with no extra pass.
  A straight ridge has two open faces, so its crest wears at half of the rate.
- **Fixed 2026-12-25:** the limit was one for each face, without the direction. A round cone lost 6.7 m along the rows of the grid and nothing on the diagonals. At 300 m cells it hardly shows, but at 80 m and finer
  steep faces stood along the grid. Test T41.
- **`--cliff-angles`** (0 = off): how steep hard rock may stand. 1 = the table in our research note: granite and sandstone 50 degrees, limestone and welded ash 55, basalt 58. Shale and metamorphic rock keep their angle.
- At `base` 0.1 to 0.3 mm/yr all give the same craggy ground, because the range wears faster than that. 1 (the default, the author's choice) keeps steep peaks with softer hills, and 3 is close to no limit.
- Without the limit the shader runs the old formula in a path of its own, so old runs keep their bits. Test T38.

## Volcanoes (`eruptions.json`, `--volcano-strength`, 2026-12-23)

The patch tool lists the eruptions of the planet (patch README, "Volcanoes"): place, kind, start, end, volume. Every level reads the same list. They grow DURING
the run, so rivers go round a young cone, and an old one ends as a stump.

- **Where the lava goes** (`VolcanoController`, on the host, once per window of 25 steps). Each kind has a surface shape: how far the ground falls from the
  summit with distance. Lava fills the ground under that surface, low ground first, and only where it can flow to from the vent. The summit height that holds
  exactly the volume of the window is found by sorting. So a cone has the same volume at every cell size, fills the valleys beside it, and heals its own gullies while it is active.
- **Kinds:** stratovolcano (31 degrees at the top, 4 at the foot), shield (6 to 3), ash flow (under 2), dome, small cones on rifts. Slopes and reach are our numbers.
- **Calderas:** the ash spreads first, then the ground over the magma chamber sinks by about the depth of the lost volume. Later domes fill part of the hole.
  Sinking ground is booked as uplift below zero, and the rock layers sink with it.
- **Lava is its own rock on top** (`Lava`, four floats per cell: metres left, a mark of `WearH`, metres worn, kind). The layers below keep their place. Lava also
  turns the loose sediment that it buries into rock, one metre per metre of lava.
- **Strength** comes from the rock table (`LavaRockProps`). A cone of ash and rubble at 0.8 was gone 1.5 My after its last eruption, so a cone has the 0.4 of andesite.
- `rock_layer.npy` has 16 + kind on lava, `lava_m.npy` the metres left. The ledger books lava with the uplift and prints it.
- The weight of lava pushes the crust down (rebound). The anchor and the lake bed controller know the lava and the sinking of the next window. Without that they took a
  caldera's fall for a trend and pushed back, inside the blocks of their masks: straight steps of 80 m in the floor.
- **Limits.** Lava that runs into the sea is lost: no new land (the ocean mask only grows). A faint straight step can stay where the mask of a parent's lake ends. No craters yet, and no hard necks in old stumps.
- Tests: T33, `test_erosion_volcanoes.cpp`.

## Mud under lakes (2026-12-22)

A lake cell traps sediment until it is full, then passes the rest on. Alone, that rule builds walls: flat causeways up to the water level, and pits
up to 960 m deep beside them where the floor sinks fast. So the mud of an open lake also moves toward a flat floor (the author's idea).

- `LakeSolver::SpreadLakeMud` takes squares of 20 km. In each one, the mud of one lake moves part of the way to a flat floor, lowest rock first.
  The mass stays exact, dry cells do not change, and the floor stays under water. The host adds the change through `LakeFill`, before it solves the lakes.
- The rate is 1 / 50 kyr, as a diffusion of about 700 m2/yr. It is our choice. A step takes up to 8 passes with shifted squares: one strong pass
  left its squares in the floor.
- **A rate, not a flat floor at once:** then the deep part would take all that a river brings, and no delta could grow. The factor `LakeMud` is 1; 5 silts the test lake up.
- Closed basins are left out: their floor is mostly dry, and `SpreadBasinSediment` fills it.
- Two levels agree better with it: the lake floor of the 312 m level differs from L0's by 52 m rms, against 177 m.
- Cost: on a fine level that is half lake, a step takes 75 ms, not 49. A nearly flat floor has many small rounding pits, and `SolvePool` goes through
  all links of the lake again for each pit that merges (todo-perf). Tests: `MudLevelsOutUnderEachLake`, T22.

## The planet (2026-12-24)

The erosion takes the planet from `patch_meta.json` (`descriptor/README.md`). A patch without one is a piece of Earth, and Earth gives the same bytes as before. A patch and its parent must be from the same planet.

| From the planet | Changes |
|---|---|
| Gravity | cutting and settling of the rivers (next section), thickness of the ice (deformation goes as g^3, the stress cap and the 2000 m limit as 1/g), stiffness of the plate against its load |
| Crust and mantle density | share of the worn rock that comes back, weight of sediment |
| Lapse rate (from gravity and the air) | snow line, frost band, evaporation of lakes |
| Elastic thickness | the plate that spreads the rebound |

Still tuned to Earth, whatever the planet: the channel head and the bank wear of the rivers, the shapes of volcanoes, waves, and the numbers of the orographic rain.

## The steepness power (`--stream-n`, 2026-12-27)

`cut = K x s x (s / 250 m)^(n - 1)`, with the steepness `s = sqrt(A) x S` in metres. So K is the rate at a steepness of 250 m, whatever n is. The default is n = 2 with K = 4e-6; n = 1 is the linear law, bit for bit as before.

- **Why.** With the linear law one K cannot fit both ends. K 1.4e-5, set by eye on young ranges, took 119 to 699 m per My off ice-free land at 16 places; the planet itself wears the same land by 3 to 40 m per My.
- **How it was set.** Eight parents without ice, first My, and a range 160 km wide in balance with its uplift (middle rock, no ice, no rebound; peaks = 99.5th percentile):

  | n, K | Mean wear | Median cell | Peaks at 1 mm/yr | Peaks at 3 mm/yr |
  |---|---|---|---|---|
  | 1, 1.4e-5 | 499 m | 212 m | 2.6 km | 7.3 km |
  | 2, 8.8e-6 | 445 m | 107 m | 3.4 km | 5.5 km |
  | **2, 4e-6** | 284 m | 21 m | 4.7 km | 8.2 km |
  | 2, 2e-6 | 186 m | 6 m | 6.4 km | 11.5 km |
  | 2.5, 3e-6 | 282 m | 15 m | 4.8 km | 7.2 km |

  What is left is the retreat of the steep edges of plateaus. The aim of 10 to 100 m per My for flat land and the power near 2 are from memory of field studies, with no source checked.
- **How it is solved.** Each cell takes a Newton step in every sweep (`NewtonStreamStep`). The cut is convex, so the steps come down to the answer. A power taken from the start of the step would let a cliff move by one cell per step at most.
- **Test T48:** four times the uplift gives a river twice as steep, and a wall wears back the same way with steps of 1, 5 and 20 ky (0.97 and 0.93). T25 holds with n = 2 (1.12 and 1.10). Tests that compare with a linear law set `--stream-n=1`.
- `--fine-response-times` went from 9 to 2.6, so the finer levels cover the same years.

## Rivers and gravity (2026-12-24)

`--base-k` and `--deposition-g` are the values at Earth. The program multiplies both by the gravity of the planet in Earths (`ErosionPlanet.hpp`). `run.json` has both: `base_k` as given, `river_k` as used.

- **K goes as g.** The stress of the water on its bed is `rho (f/8)^(1/3) (g q S)^(2/3)`, with `f` the friction, `q` the water per metre of width and `S` the slope. With a linear law a river cuts as stress^(3/2), so as `g q S`. With a steepness power n, K and G both go as g^n.
  Other assumptions give a power of 0.7 (cut goes as stress, Manning friction) to 1.2 (rivers also get wider at low gravity).
- **G goes as g.** The load that a river can carry goes as K / G. Coarse gravel far above its threshold of motion has a load that does not depend on gravity (Meyer-Peter and Mueller), so G must follow K.
  Sand and mud in suspension travel more easily at low gravity (Braat et al. 2024). That is not in the law.
- **Time.** A fine level covers `--fine-response-times` / `river_k` years, so it runs longer at low gravity and reaches the same share of its balance. The first level and the parent keep their years.
- **Not scaled: the channel head** (`--channel-head-c-m2`). Loose grains make it go as g, roots and clay as 1 / g^2.
- At 0.47 g the great range of our test area stands 2.3 km high on average, against 2.1 km with the rivers of Earth, and its high ground 5.3 against 4.3 km.

## Isostatic rebound (2026-12-22)

The crust floats on the mantle. When erosion takes rock off it, it rises by 2800 / 3300 = 0.85 of what is gone (crust over mantle density, the
planet's own values). So 1 km of erosion lowers the land by only 150 m, and valleys and peaks go up together.

- **A stiff plate spreads the rise** (`PlateSolver`; the elastic thickness of the planet, 40 km for Earth). A load of one wavelength rises by 0.85 / (1 + D k^4 / (mantle density x g)).
  With 40 km the plate carries everything narrower than about 200 km by itself. 0 lifts each cell alone: peaks then run away to 34 km.
  The solver takes the load on blocks of 20 km and sums cosines, so the plate goes on as a mirror image past the border. Cost: under 1 % of a run.
- **Sediment weighs less than rock:** 2200 against 2800 kg/m3, so a metre of it sinks the crust by 0.67 m, not 0.85. Volume is what the
  erosion keeps: a metre of worn rock settles as a metre of sediment, with no gain from the pores.
- **When:** every 25 steps the host adds up what erosion took (the ground against uplift, basin supply and the host's own part), and sets
  the uplift that brings the plate to its balance at the end of the next window. `AnchorU` carries it, so the ledger books it as uplift.
- **A finer level** takes its parent's rise, plus what the plate does for the difference between its own erosion and its parent's. With the
  parent's rise alone, L0 was lifted for rock that it never lost: the gap to the parent on high ground was 2,080 m, now 864 m (447 m without rebound).
- **`--rebound` is a dial for the author:** 0 = off, 1 = physical. Ground that keeps rising gets amplified by 1 / (1 - 0.85 x rebound): 1.7 times at 0.5, 3.1 at 0.8, 6.6 at 1.
- The start is taken as balanced. Ocean cells do not move, and sediment that leaves for the sea is no load there yet.
- The uplift must be real. The height change in a fixed place also counts ranges that move, and with rebound that made 11 km mountains. The patch tool keeps only
  the uplift that lasts (patch README, "Lasting uplift").
- Tests: `test_erosion_rebound.cpp` (the exact answer for a wave, steady erosion, a finer level) and T28.

## The dials

**A run with no flags is the model.** Name only the patch, its parent, the output and the levels. Nothing else needs a flag, so no script may carry a set of its own. `run.json` records every number.
The value of a dial is the one on Earth. The planet scales it where a law says how.

| Dial | Default | Where the number comes from |
|---|---|---|
| `--base-k` | 4e-6 | With `--stream-n` 2. The two were set together on 2026-12-27; see "The steepness power". Before: 1.4e-5 with a linear law. |
| `--rebound` | 1 | Physical. See "Isostatic rebound". |
| `--rock-contrast`, `--fault-softness` | 1.8, 1 | The author's choice, and our tables. See "Rock layers move with the rock". |
| `--basement-grade` | 0.5 | The author's choice. See "Basement rock by depth". |
| `--cracks` | 0.5 | Our choice; 1 = our law. See "Cracks". |
| `--soil-rate`, `--cliff-angles` | 1, 1 | The author's choice, and our research table. See "Only soil creeps". |
| `--fold-growth` | 0.6 | The author's choice. See "Growing folds and plains swells". |
| `--volcano-strength` | 1 | Our choice. See "Volcanoes". |
| `--glacial-strength`, `--coastal-strength` | 1, 1 | Our choice. 0 = none. |
| `--sea-level-offset-m`, `--sea-swing-m` | 0, 0 | For drowned valleys and ice ages. |

**`--layers`** picks the processes. A test leaves out what it does not look at. The group "For tests" of `--help` has the numbers that a test may set to look at one process alone.

### Dials that belong together

The land does not depend on each number alone, but on a few ratios (measured on 256 x 256 cells, no ice, 2026-12-25).

- **K, uplift, creep, soil rate and time are one clock.** Half of all four rates for twice the time gives the same land (mean height 0.4 % apart). K alone at half gives 91 % more height.
  So K has no meaning without the uplift rate and the span of the run.
- **K and the settling of silt G work as K / (1 + G)** (measured with the linear law, as is the rest of this list). A river that drops silt cuts it again. K 1.4e-5 with G 1, K 7e-6 with G 0 and K 2.1e-5 with G 2 stand within 6 % after 3 My and 10 % after
  24 My. K at twice the value stands 45 % lower.
- **`--fine-response-times` / K is a time.** A new K also changes how many years a finer level sees. This goes with the shared history.
- **Silt wears at K x `--sediment-k-factor`.** A new K also empties or fills basins.
- Tune one dial of a group, and leave the others.

## Numbers in the code

They stay in `DefaultOptions` (`ErosionOptions.cpp`), and only a change of the model changes them.

| Number | Value | Where it comes from |
|---|---|---|
| Steps, years per step | 500, 15,000 | 7.5 My. No reason on record for this span. |
| Creep of finer levels | 0.01 m2/yr | The upper end of measured soil creep (0.002 to 0.01). Until 2026-12-25 our runs had 0.25, with no reason on record. |
| Creep of the first level | 0.3 m2/yr | Chosen by the slopes it gives: it stands for hills smaller than a cell. |
| Channel head | 4500 m2, 1 km2 | Montgomery and Dietrich; our choice. |
| Split of the flow, wear of loose sediment | 1.1, 4 | No source on record. |
| Settling of sediment | 1 | The law of Yuan et al. 2019; the value is our choice. |
| Ice gain per metre, most gain, most melt | 0.007, 2, 10 | Cordonnier et al. 2023. The snow of the climate model replaces them. |
| Sliding share of the ice | 0.5 | Our choice. |
| Slopes where the ice stops cutting | 0.014, 0.02 | 1.2 and 1.7 times a surface slope of 0.012. The two factors: Alley et al. 2003, from memory, not checked in the paper. The slope is our choice. |
| Frost at -2 C: weaker rock, more creep, gentler scree | 1.25, 0.6, 0.15 | Our choice. |
| Rain on slopes | strength 1 | The law of Smith and Barstad 2004. No source on record for its numbers. The rain of the climate model replaces it. |
| Anchor | 8 cells, 2 mm/yr | Our choice. Goes with the shared history of the levels. |
| Mud under lakes | 1 | Our choice. |
| Start relief, bend of the ground | 20 m, 1 | Our choice. |
| Time of a finer level | 9 / K | Our choice. The span grows with the count of levels, so six levels need 8 or less. |

Ice physics (the flow law, the 200 kPa stress limit) and numerical guards are constants in the shaders. So is the ice routing exponent: the
compiler makes a power of 4 cheap only when it knows the 4.

## Audit ledger (`--audit`, 2026-12-20)

`--audit` measures mass per pass. It is slower, and it does not change the result.

- After each pass that changes the terrain (amplify, uplift, fluvial, diffuse, talus, lateral, transport, coastal,
  glacial),
  `ErosionAuditCS` compares bedrock, sediment and ice with a snapshot (`AuditPrev`), then refreshes the snapshot. One
  snapshot covers in-place, ping-pong and iterated passes alike; an iterated pass is audited as one pass.
- Each 16x16 group sums 26 fields into `AuditPartial`: the change of bed, sediment and ice on land, ocean and border
  cells; ground made and removed on land; the change on land cells beside the border and beside the ocean; U dt and
  U over land; counts of negative sediment or ice, NaN, and raised cells; and the largest rise and fall.
  `ErosionAuditReduceCS` sums the partials (Kahan) into one ledger row per step (row 0 is the amplify pre-pass).
- The host reads the ledger once per level, sums in double, checks each pass against its contract, prints the totals
  (km3) and the first break of each pass, and writes `audit.json` beside `run.json` (totals and per-step series in m3).
- Contracts checked today: all passes keep values finite and sediment and ice >= 0. Uplift: land bedrock gain = sum of
  U dt, nothing else changes. Fluvial: no ground rises. Transport: the deposit is at most what fluvial and lateral
  removed in the same step. Diffuse,
  talus, lateral, coastal, glacial: the ground volume never grows. Diffuse, talus, glacial: bedrock never rises.
  Amplify: the sum of U over land is kept to 0.1 %; the ground is unchanged.
- Limit: the passes never write ocean or border cells, so mass that leaves the land is gone, not moved. The ledger
  cannot tell export from a sink; it sees only the net change. The ring fields show where a gain enters.
- The step ends with a copy back to the persistent buffers (`ErosionCopyScalarCS`) when an odd count of ping-pong
  writes left a field in scratch. Without it (8 talus passes, 2026-12-20), each step lost its last pass.

## FFT module

`Fft.slang` (`ErosionFftRowsCS`, `ErosionFftColumnsCS`) and `ErosionFft.hpp/.cpp` are a float32 complex 2D FFT. It is
a module for later use (orographic precipitation). The erosion steps do not call it.

- Data: `RWStructuredBuffer<float2>` (real, imaginary), row-major, square N x N, N = 256, 512 or 1024. Both passes work
  in place.
- Direction: forward is e^-i and has no scale. Inverse is e^+i and scales by 1/N per axis, so inverse(forward(x)) = x.
  The spectrum layout is the same as `numpy.fft.fft2`.
- Use: `AddFft2D(seq, graph, key, size, direction, prefix)` adds a row pass and a column pass to an open sequence. The
  caller imports the buffer and opens the pass group.
- Method: radix-4 decimation in time, based on the OceanFft FFT (the header of `Fft.slang` lists the changes). A group
  has 256 threads and 4 lines (8 KB per line at N = 1024, 32 KB LDS). A thread loops over N / 256 butterflies per
  stage, so one group shape serves all sizes. The 1024 case has 256 butterflies per line, so one line uses 256 threads.
- Self-test: `PlanetErosionPatch --fft-selftest=<dir> [--validation-full]` runs forward then inverse for a random
  complex field and a real terrain-like field at each size, and writes `<case>_<N>_{in,fwd,roundtrip}.npy` (float32,
  shape N x 2N: view as complex64). Then run `python fft_check.py <dir>`. It compares with numpy and exits 1 above
  1e-5 error.

## Lake outlets

Each lake and closed basin has one outlet. The host picks it and writes one receiver cell (`LakeRecv`) for the outlet and
up to 8 spillway cells past it, which the GPU routes D8. Inside the lake (`LakeRecv` -2) the flow is MFD to lake cells
nearer the outlet.

- **Deltas.** Each lake cell fills before it passes sediment on, and the flow fans out, so a river fills the lake from its
  mouth. One receiver per lake cell drew straight causeways across it.
- **Routes through a lake.** A step costs 2 (straight) or 3 (diagonal), times 1 to 4 from a smooth fixed pattern
  (`LakeRouteCost`). The pattern stands in for an uneven lake bed, which the model does not have. With an equal cost,
  rivers crossed lakes in ruled lines at 45 degrees and built straight deltas along them.

- **Tie-break.** Saddles within 1 mm (or one float ulp) count as equal. Then: the last outlet, the steeper exit, a hash.
- **Levels.** One eps flood goes up from the sea and the border, and gives the whole routing surface. A lake fills when
  the flood reaches the cell it spills into, at its own level or one float step above that cell. Its surface rises by
  half the route cost, in float steps, away from the outlet. So every land cell has a lower neighbour, and a river
  cannot end on land. Before, each lake got its level alone: where the next lake stood one float step higher, the
  river stopped (66,000 km2 in one cell in one trial).
- **Closed basins that spill into each other.** The flood reaches none of their outlets. The one with the lowest other
  rim then opens there.
- **Pits with their rim below the sea** belong to the sea: the solver opens such a pool, also when its water budget would
  close it. Before, a coast cell that subsided in a dry climate was a closed basin, which the ocean update skips. It sank
  alone to -300 m, a land speck below the sea. A basin with its rim above the sea stays closed (a Dead Sea).
- **Guard.** The GPU uses a host receiver only when it is strictly lower on the current water, so no cycle can form.
- **Ground.** The host solves the lakes on the next step's ground (uplift, anchor and fill supply included). The fill
  adds no lift on that step. Uplift is many meters per 15 kyr step, and a per-cell lift tilted the lakes.
- **Interval.** The solver runs after every step. Between updates uplift tilts the lakes again and the guard drops most
  host receivers. Lakes with >= 90 % of the flow through one cell: 53-60 % at 25, 63-71 % at 5, 92-95 % at 1.
- **One lake.** Full pools that spill in a ring, or into a lake at the same level, merge, with no limit on the count.
  The old limit of 256 rounds left pits unmerged. The route to the outlet crosses cells that stand at the water level
  (a saddle as high as the outlet); without that, half a lake had no route.
- **Flow passes.** With an update per step rivers switch path often, and the sediment gather starts from the last step's
  flux, so `--area-passes` is 256 by default. One pass moves water by one tile (16 x 8 cells). With 64, a third of the
  water of L2 at site D was missing at its border. Cost on L0: 17 ms of GPU time per step, against 6 with 64. Test T21.
- **Rise check.** The ledger balances even when one cell takes a whole river. `per_step_max_raise_m` in `audit.json`
  shows it: 0.9 to 1.8 km at worst on L0 in three runs. Look at `lake_map.py` too: no number showed the causeways.
- **The patch edge** dams rivers when it stands too high: see "The border of a fine level".
- Tests: T14, a bowl with two sills. T15, two bowls that meet at the water level, with a dry pit beside them. T19, a coast
  cell that subsides. T20, a lake 3 mm above a wide lake that it spills into.

## A level is its own inputs plus a parent (`--parent-dir`, 2026-12-22)

A level (a node) has its own start height, uplift, rock and ocean. They come from a patch folder, or `UpsampleCascadeLevel` makes them from
the level above. `ConnectToParent` then adds what comes from the parent through time: the ground under the border, the water and
sediment that cross it, the rain, and the target of the anchor. It is the same call for both kinds.

- `--parent-dir=<folder>` names a patch with larger cells around `--patch-dir`. It runs first, as level 0. The patch is then level 1, and the
  upsampled levels follow. `--cascade-levels` counts all of them: 4 gives 5 km, 1250 m, 312 m and 156 m.
- The parent and the patch both cover the whole run. The parent keeps a frame after its first step and then every 25 steps.
- `origin_x_m` and `origin_y_m` in `patch_meta.json` say where the patch lies. Both patches must use one frame. The program stops when the patch
  does not lie inside its parent with one parent cell to spare. The extract tool writes 0 for every patch, so set the parent's by hand:
  for two patches with one centre it is minus half of the difference in size.
- The parent runs without amplification. The amplification subtracts its own mean over 25 km, so the plain U is already the mean of the
  amplified U. On 5 km cells it would also stretch the folds to 20 km and make other folds than the patch.
- Each folder has its own `strata_model.json`, with its own datum. The layers of a parent and its patch do not match yet.
- `--glacial-first-level` and the start noise count from the patch, so they mean the same with and without a parent.
- Test T27.

## Rivers leave the grid (`--level-bend`, `--start-relief-m`, 2026-12-23)

Rivers ran in ruled lines, mostly at 45 degrees. The router is not the cause: on tilted planes the rivers follow the dip within 3 degrees at every angle
to the grid (with D8 a dip of 34 degrees gives rivers at 45). A new level had nothing that bends a river, for two reasons.

- **Bent ground** (`--level-bend`). A parent holds a river as straight pieces between its own cells, and the upsample copied them. At the dead belt,
  85 % (312 m) and 94 % (156 m) of the ruled river cells lay on a river of the parent that ran the same way; by chance it is 25 %. Now each fine cell
  reads all its fields from a place moved sideways by noise (`StrataBend` in ddStrata, the same noise that bends the edges between terranes), with
  waves from 8 parent cells down to 2.5 fine cells. The typical shift is half a parent cell. It needs no scale for steep or flat ground and adds no height.
  Terrane edges and the kind of lava move with the ground (`GroundShiftM`). The shift grows from 0 at the border over 4 parent cells, so
  rivers still enter where the parent sends them. The noise depends on the place in the world.
- **Start relief** (`--start-relief-m`). The planet has cells of 25 km, so an old plain starts as a smooth ramp, and the rivers take their courses in the first
  0.3 My. The start noise had one wave of about two cells, too short for a river to follow. The patch now also gets waves of 20 km, 10 km and so on, down to
  4 cells, all equally steep. The number is the rms height of the 20 km wave. Not for the parent: there it drained a lake that is wide and only
  13 m deep, and the patch then had none to inherit.
- 0 switches each of them off. The lakes and rivers of a run take other places with them, as with any change of the start. Bent flanks have more
  gullies: the test cone of T33 loses 14 % more lava on the fine level.
- Tests: T35. Measure with `grid_dir.py` (share of the river length in runs of 8 or more equal steps).

## A tree of tiles (`--tile-tree=<json>`, 2026-12-25)

`RunCascade` follows one chain of levels. With `--tile-tree` the program runs the parent and the patch once, and then every tile of a tree, each from the state of its parent in memory (`ErosionTileTree.*`, `RunTiles`).

- **The file:** `{"tiles": [{"id": "t0", "parent": "", "x": 0.4, "y": 0.4}, {"id": "t03", "parent": "t0", "x": 0.6875, "y": 0.6875}]}`. A parent comes before its children, and x and y are the centre in the parent. The id is the output folder.
- **Shape:** 512 cells (`"cells"`, up to 2048), twice as fine as the parent. The tile answers for the 384 in the middle, and centres at 0.3125 and 0.6875 give four children that cover exactly that.
- **Time:** the rule of the cascade, with the depth of the tree as the count of levels. The deepest chain must fit into the run: depth x `--fine-response-times` / K years. Six levels fit into 7.5 My with 8 in place of 9.
- **One start noise for the whole world** (`RunOptions::WorldNoise`). A single level counts the cells of its noise from its own corner and scales it by its own peak. Tiles beside each other need the same bumps, so they count from the origin of the plane and
  use a computed scale. Without a tree nothing changes.
- **Neighbours do not talk to each other.** They share a parent, a border that follows it, and block means. They agree on the wide shape and not on each gully. `scripts/tile_viewer/seams.py` measures how well.

## The border of a fine level

The border cells are the base level of every river that leaves the patch, and no erosion pass changes them.

- **Fine levels follow the coarse run** (`BuildEdgeHistory`). The coarse level keeps its ground from the step where
  the fine level starts, then every 25 steps, and at its end. `BuildEdgeHistory` makes a path for each border cell from
  its start height to the coarse level's final ground. Every 25 steps the host turns the path into a rate and writes it into
  the border cells of `AnchorU`; `ErosionUpliftCS` adds it to the bedrock. The ledger books it with the uplift.
- A held border stood 1.2 to 2 km too high (mean) on L1 along the scarps, and dammed lakes on up to 76 % of a patch (7 % now).
- **The start.** `UpsampleCascadeLevel` keeps the ground of land above 0.5 m, not the bedrock. Under a deep basin fill the
  bedrock top is below the sea; a floor on it lifted the whole ground, by 2.4 km on average on one L2 patch.
- **Water and sediment.** The coarse level also keeps its drainage area, sediment flux and MFD weights in each frame.
  `BuildEdgeInflow` adds up what each coarse cell outside the window routes into a cell inside it. The fine land cells one
  in from the border, inside that coarse cell, share it. The host updates `EdgeInflow` every 25 steps. The sediment joins
  the flux in `SedSourceM3Yr`, and the ledger books it (`ImportExpected`).
- The old rule gave the full drainage area of every higher cell outside, and never changed. A river that runs beside the
  border counted once per cell: 71,500 km2 went in at D (0.28, 0.25), where about 20,000 cross. That false river ran along the
  border of L1, and the real one did not form. L1's main river now follows the path of L0's.
- **Outlets and walls.** A border cell lets water out only where the coarse level sends more water out than comes in within 4
  coarse cells. Elsewhere it is closed: its water surface is a wall (`k_BorderWallM`), so the fill, the routing, the lakes
  and the ice avoid it. The host marks a closed cell with negative water in `EdgeInflow`. Without walls, a big river that
  entered at the lowest point of the border went straight back out there (70,000 km2 at A (0.12, 0.12)).
- **Limits.** The path stays above 0.5 m, because the ocean update floods a border cell below the sea. It follows the
  ground; the level of a large lake comes on top ("Inherited lakes"). A coarse pond that crosses the border drains there.
- **The first level** has no parent: its border keeps the start height. Without `--parent-dir`, keep sites inside the patch margin
  (`margin_px` in `patch_meta.json`, 128 of 768 cells on cand1).
- **The ice comes along** (2026-12-22). An upsampled level starts with its parent's ice (`LevelStart::IceH`). Before, it started with bare glacier
  hollows, which filled with lakes. Site C, 156 m level: 6.0 -> 1.75 km3 of lake; the 312 m level has 0.03 in the same window. Test T29.
- **Ponds do not repeat, wet areas do.** On a plain, lakes are about 4 m deep and the ground of two levels differs by 10 m rms. Two runs of one
  level with a tiny difference share 18 % of their lake cells, the same as two levels do (16 %). The cover (3.0 %), the volume and the place within 8 cells hold.
- Test T18. A river enters in a valley and meets a sill inside: it must go over the sill, not back out.
- Test T17. On a tilted plane, the water that enters equals the MFD flux across the window's sides, computed in numpy.
- Test T16. A held border must equal the coarse start, a moving one the coarse end. The second check alone passes with a
  wrong start, because the path corrects it.

## Alluvial fans

The fan term in `ErosionCoastalCS` spreads sediment on land with a slope under 0.14, at any height. The flux follows the
surface height, and each face takes at most a quarter of the donor's sediment. Until 2026-12-21 it followed the
sediment thickness. That moved thick valley fill uphill onto thin banks, and it made most of the thin channel lakes on
L0 (106-215 in a run, 6-11 after the fixes).
