# PlanetErosionPatch

The GPU erosion patch: a Loom graph that steps uplift, depression fill, drainage, stream power, hillslope, talus,
lateral, coastal and glacial passes on a regular grid (shaders in `assets/shaders/compute/PlanetErosion/Erosion`).
This file holds the rules that the code does not show.

| File | Holds |
|---|---|
| `erosion_main.cpp` | Boot and the cascade loop: per-level dt, diffusivity and noise. |
| `ErosionLevel.cpp` | `RunSingleLevel`: uploads, steps, readback, lakes, the level's output files. |
| `ErosionCascadeGpu.cpp` | The GPU start noise and the GPU upsample of a coarse level into a fine window. |
| `ErosionCascade.cpp` | CPU helpers: `PrepareOceanFloor`, the Priority-Flood, the signed distance field. |
| `ErosionAnchor.cpp` | The block-mean anchor of a fine level (`AnchorController`). |
| `ErosionGpu.cpp` | Loom and buffer helpers shared by every GPU graph (compile, supply, tick, readback). |
| `ErosionGraph.cpp` | The Loom graphs: the step graph and the one-shot noise, SDF and upsample graphs. |
| `ErosionAmplifyPrep.cpp` | Host inputs for the amplification pre-pass (volcano sites, reference scales). |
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
    `--fine-diffusivity` (default 0.002 m2/yr), a hillslope value; the level-0 `--diffusivity` stands in for relief that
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
  levels now erode more in total than level 0, so the land drops (L2 median 2.7 km -> 2.1 km). `--max-dev-m=300` holds
  it but takes most of the new relief. Known artifacts: straight 45-degree ridgelines and valleys from D8 and MFD
  routing, and planar facets at the talus angle.
- **Talus moves bedrock by the bedrock step only (fixed 2026-12-20).** It used the total height, so a steep sediment
  pile detached the bedrock under it each step. The bed sank up to 12 km below the pile, and sediment reached 13 km.
- **Diffusion uses face diffusivities (fixed 2026-12-20).** The flux between two cells uses `0.5 (D_i + D_j)`, with the
  stability clamp (0.20) on each face. Before, each cell used its own D, so a contact between rocks of different D lost
  or made `(D_i - D_j)(h_j - h_i)` each step. With only diffusion and talus on, level 0 land volume now changes by
  -0.01 % over 500 steps (some flux leaves into ocean cells).
- **Strata talus and scree pull toward `--talus-deg` and `--scree-deg` (fixed 2026-12-20)**, not toward fixed 40 and 35
  degrees, so the flags work with strata on. Found by the 2026-12-20 erosion-variation note.
- `--stream-n` accepts only 1: the implicit stream solve is linear in the slope.
- **Fine start noise** (`--fine-perturb-m`, default 40, divided by the level): four octaves at 1.5, 3, 6 and 12 cells,
  amplitude rising 2^0.8 per octave, peak-normalized, then times `clamp(0.3 + 5 S, 0.3, 2.5)` of the coarse slope `S`.
  Steep ground gets more relief and flats stay calm. Level 0 keeps its one-octave `--perturb-m` noise.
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
- **`--sediment-k-factor`** (default 4): K on a sediment-covered bed, times the rock K.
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

## Amplification bands (2026-12-20)

The L0 strike stripes and the pitted plains came from amplification (`scripts/erosion/band_check.py`, cand1 L0, 2-20 km
band on crops). Not from the old-belt K boost (no change with it at 0), and not from the sub-grid octave (power above
0.4 cycles per cell is 0.3 % with amplification on or off). Fixes in `Amplify.slang`:

- **Folds come in segments.** The segment mask is `smoothstep(-0.05, 0.25, n)`, so about half the belt has no fold
  fabric. The old `0.5 + 0.5 tanh(2 n)` stayed near 0.5 everywhere. The mask now gates the fold U, the U contrast and
  the K contrast together.
- **Basin fill buries folds.** The fold gate, the U contrast and the K contrast fall to 0 as basin fill goes from 0.2
  to 1, as the plains already did.
- **Plains swells are broad rises.** The local zero-mean blur is a high-pass near 25 km. It ran on the plains field
  too, and turned its 25 km + 60 km noise into 12 km pits. The plains pass now runs after the blur, with the positive
  part of 60 km + 140 km noise at amplitude 0.4 and a soft gate on roughness and band strength. Two-sided swells sank
  plains with no uplift of their own by up to 700 m and drowned their coasts. The exact global land mean of U is
  still removed after it.
- **Waves cut to a wave base of -5 m** (`Coastal.slang`), not to +1 m. The +1 m stop left flat remnant islets (70 on
  cand1, median 1 m high) that nothing removed. Below the sea a cell is cut only with at least two open-ocean
  neighbours, so closed below-sea basins are not deepened. Islets, bars and shoals made of sediment need marine
  transport (S2).

Basin crop, band rms / coherence: before 245 m / 0.51, amplification off 126 m / 0.15, now 158 m / 0.25. NW plain band
rms: 76, 28, 46 m. Small land pieces: 0 (amplification off: 4).

## Block-mean anchoring (`--anchor-block=N`, 2026-12-20)

The coarse level is the truth at its scale; a fine level adds detail. Without a tie, a fine level with more resolved
relief and its own K drifts away from the coarse mean (+343 / +304 m on L1 / L2 with the `fill_cal25_frt12` flags).
`--max-dev-m` clamped heights to stop this, which makes plateaus. Anchoring corrects U instead:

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

## Lakes S2 (`--lakes`, 2026-12-20)

A hollow holds a lake only if its water balance says so. Every `--lake-every` steps (default 1) the host reads the terrain and solves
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
  - Open: crest ice is still about 80 % of trough ice. Glacial cycles (an ELA swing over 100 kyr) are future work.
  - Model and sources: Hergarten 2021 (esurf 9, 937), Liebl et al. 2023 (GMD 16, 1315), Cordonnier et al. 2023.
- **Lateral.** Major rivers only (50 km2 of drainage area). The playa rule is removed: it added up to 0.35 m of
  sediment per step from nowhere. 65 % of the bank it cuts goes into the S1 flux.
- **Diffuse border.** No flux crosses the patch border (2026-12-20). Border cells never uplift or erode, so as fixed
  walls they fed mass into the interior every step (cand1 L0: +7,938 km3). Ocean neighbours stay sinks at sea level.
- **Amplification volcanoes.** The zero-mean step is clamped at 0 for volcano relief. A negative remainder was a
  closed moat around each cone.
- `run.json` records `glacial_strength`, `sea_level_temp_c`, `lateral_strength`, `shelf_width_km`,
  `cascade_levels` and `gpu_amplify`.

## One K for every cell size (2026-12-22)

K is a property of the rock, so all levels use `--base-k` (default 4.5e-6, chosen by eye). Factors per level hid two faults of the
law, and they were fitted for one rock and one uplift rate. A wall must wear back by the same distance at every cell size (test
T25: 1250 against 312 m cells; it was 3.0 and 2.6 times faster on the large ones, now 1.14 and 1.08). The two faults:

- Rock that turned into loose sediment (section "Sediment transport S1").
- **Headwaters inside a cell** (`StreamAreaRoot`, `--headwater-m`, default 156.25). A cut moves up a stream at K sqrt(A), and A is
  small near the divide. A large cell used the area at its outlet for the whole crossing, so it skipped the slow part. Now it takes the
  crossing time, the integral of ds / (K sqrt(A)). A river and a wall differ: on a wall the water runs in lanes that are one cell
  wide at every cell size, so a large cell stands for several small streams side by side. The two cells beside the way of the water
  tell which case it is. A cell no larger than `--headwater-m` uses the plain law.

Steady block uplift, coarse mean against fine mean: 11 to 24 % too high at 1250 m (with the old law 55 to 74 % too low).
`--fine-response-times` / `--base-k` is the time span of a fine level: change both together.

## Rain of a fine level (2026-12-22)

- **It follows the parent through time** (`BuildRainHistory`, a frame every 25 steps). Before, a fine level kept the rain of its start. At site C
  the parent's rain went from 0.31 to 0.58 while the wall wore down, and the wall of the fine level stayed high because it got half
  the water.
- **Only ground that the parent does not resolve makes new rain** (`ParentM` in `ErosionOrographicTransferCS`): the transfer function
  leaves out what a blur of one parent cell keeps. Before, the large mountains counted twice (correlation with the parent's rain 0.48, now 0.97).
  The rain strength is the same at every level.
- The land mean of a level's rain still equals that of its base rain. With only small ground in it, that correction is close to 1.
- Test T26.

## Tuning knobs (2026-12-22)

These were constants in the code. They are options now, and the shaders read them from the uniform buffer. `run.json` records them.

| Switch | Default | Where the number comes from |
|---|---|---|
| `--ice-balance-gradient`, `--ice-max-gain`, `--ice-max-melt` | 0.007, 2, 10 | The mass balance law of Cordonnier et al. 2023. They set how much ice there is. |
| `--ice-sliding` | 0.5 | Our choice. More sliding: thinner ice that cuts more. |
| `--ice-climb-fade`, `--ice-climb-max` | 0.014, 0.02 | 1.2 and 1.7 times a surface slope of 0.012. The two factors: Alley et al. 2003, from memory in our research note, not checked in the paper. The slope 0.012 is our choice. Higher values: deeper hollows and lakes in glacier valleys. |
| `--frost-k`, `--frost-creep`, `--frost-talus` | 1.25, 0.6, 0.15 | Our choice. The effect of frost at its strongest, -2 C. |
| `--anchor-max` | 2 mm/yr | Our choice. How fast the anchor may pull a fine level back to its parent. |

Ice physics (the flow law, the 200 kPa stress limit) and numerical guards stay constants. So does the ice routing exponent: the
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
  Amplify: the sum of U over land is kept to 0.1 %; bedrock is unchanged unless volcanoes are on.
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
- **Interval.** `--lake-every=N` (default 1; 25 is a fast preview). Between updates uplift tilts the lakes again and the guard drops most
  host receivers. Lakes with >= 90 % of the flow through one cell: 53-60 % at 25, 63-71 % at 5, 92-95 % at 1.
- **One lake.** Full pools that spill in a ring, or into a lake at the same level, merge, with no limit on the count.
  The old limit of 256 rounds left pits unmerged. The route to the outlet crosses cells that stand at the water level
  (a saddle as high as the outlet); without that, half a lake had no route.
- **Flow passes.** At `--lake-every=1` rivers switch path often, and the sediment gather starts from the last step's
  flux, so `--area-passes` is 256 by default. One pass moves water by one tile (16 x 8 cells). With 64, a third of the
  water of L2 at site D was missing at its border. Cost on L0: 17 ms of GPU time per step, against 6 with 64. Test T21.
- **Rise check.** The ledger balances even when one cell takes a whole river. `per_step_max_raise_m` in `audit.json`
  shows it: 0.9 to 1.8 km at worst on L0 in three runs. Look at `lake_map.py` too: no number showed the causeways.
- **The patch edge** dams rivers when it stands too high: see "The border of a fine level".
- Tests: T14, a bowl with two sills. T15, two bowls that meet at the water level, with a dry pit beside them. T19, a coast
  cell that subsides. T20, a lake 3 mm above a wide lake that it spills into.

## The border of a fine level

The border cells are the base level of every river that leaves the patch, and no erosion pass changes them.

- **Fine levels follow the coarse run** (`--edge-follow`, default 1). The coarse level keeps its ground from the step where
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
  ground, not the water, so a coarse lake that crosses the border drains there.
- **Level 0** has no coarser level: its border keeps the start height. Keep sites inside the patch margin
  (`margin_px` in `patch_meta.json`, 128 of 768 cells on cand1).
- Test T18. A river enters in a valley and meets a sill inside: it must go over the sill, not back out.
- Test T17. On a tilted plane, the water that enters equals the MFD flux across the window's sides, computed in numpy.
- Test T16. A held border must equal the coarse start, a moving one the coarse end. The second check alone passes with a
  wrong start, because the path corrects it.

## Alluvial fans

The fan term in `ErosionCoastalCS` spreads sediment on land with a slope under 0.14, at any height. The flux follows the
surface height, and each face takes at most a quarter of the donor's sediment. Until 2026-12-21 it followed the
sediment thickness. That moved thick valley fill uphill onto thin banks, and it made most of the thin channel lakes on
L0 (106-215 in a run, 6-11 after the fixes).
