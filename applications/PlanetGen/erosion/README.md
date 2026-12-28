# PlanetGen Erosion (`PlanetErosionPatch`)

`PlanetErosionPatch` simulates multi-resolution landscape evolution on regular grids using a Loom GPU compute graph (`assets/shaders/compute/PlanetErosion/Erosion`) paired with host-side lake, rebound, anchor, and volcano controllers. It is Stage 2 (L1+) of the PlanetGen pipeline, consuming patch directories produced by [`PlanetPatchExtract`](../patch/README.md).

For parameter sweeps, rejected laws, precision bug post-mortems, and lake-solver optimization history, see [`HISTORY.md`](HISTORY.md).

---

## Quick Start, Dials, and Tests

**The defaults are the model.** Specify only the patch directory, optional parent directory, output directory, and cascade levels (or tile tree); scripts should not override physics defaults unless isolating a test. Every active parameter is written to `run.json`.

```powershell
PlanetErosionPatch.exe --patch-dir=<patch> --parent-dir=<parent> --out-dir=<out> --cascade-levels=4
```

### Active Dials (Earth-Reference Values)

Where a physical scaling law applies, the program scales these Earth values by the planet descriptor in `patch_meta.json`.

| Flag | Default | Role |
|---|---|---|
| `--base-k` | `4e-6` | Bedrock fluvial erodibility on Earth: the incision rate at a steepness of 250 m (scaled by $(g / g_\oplus)^n$ into `river_k`). Set together with `--stream-n`. |
| `--stream-n` | `2` | Power $n$ of the steepness in the river law (`1` = linear). |
| `--rebound` | `1` | Flexural isostatic rebound multiplier (`1` = physical, `0` = off). |
| `--rock-contrast`, `--fault-softness` | `1.8`, `1` | Lithology strength spread (pivoted at `0.5`) and old-fault softening scale. |
| `--basement-grade` | `0.5` | Depth-based metamorphic hardening of exhumed basement (`0` = off, `1` = full table). |
| `--cracks` | `0.5` | Fracture-density hardening of unstrained basement (`0` = off, `1` = full law). |
| `--soil-rate`, `--cliff-angles` | `1`, `1` | Soil-production limit (mm/yr; `0` = legacy bare-rock creep) and rock-type cliff angles (`0` = off). |
| `--fold-growth` | `0.6` | Fraction of tectonic shortening converted into growing fold uplift (`0..1`). |
| `--volcano-strength` | `1` | Volcanic eruption growth scale (`0` = off). |
| `--glacial-strength`, `--coastal-strength` | `1`, `1` | Glacial abrasion and wave-cut coastal erosion scales (`0` = off). |
| `--sea-level-offset-m`, `--sea-swing-m` | `0`, `0` | Static sea-level shift and sinusoidal sea-level oscillation amplitude. |
| `--layers` | all | Process mask for isolating subsystems during testing (`--help` lists test-only flags). |
| `--audit` | off | Per-pass GPU mass-conservation ledger (`audit.json`; slower, bit-identical output). |

### Coupled Dial Groups

Landscape equilibrium depends on four coupled ratios rather than individual dials. Tune one dial per group and hold the others fixed (the numbers were measured with the linear law, `--stream-n=1`):

1. **Master clock (`K`, uplift, creep, soil rate, span):** Halving all four rates while doubling runtime produces the same landscape (mean height within 0.4%).
2. **Net fluvial incision ($K / (1 + G)$):** Rivers re-erode deposited silt, so `K = 1.4e-5` with `G = 1`, `7e-6` with `G = 0`, and `2.1e-5` with `G = 2` match within 6–10%.
3. **Cascade duration (`--fine-response-times / river_k`):** Changing `K` also changes how many years fine levels simulate.
4. **Basin sediment clearing (`K * --sediment-k-factor`):** Changing `K` changes how rapidly basins empty or fill.

### Internal Model Constants (`ErosionOptions.cpp`)

| Parameter | Default | Basis |
|---|---|---|
| Steps × `dt` | `500 × 15,000 yr` (7.5 My) | Baseline run span (`--fine-response-times` = `2.6`: 0.65 My per level on Earth, so a 6-level tile tree needs 3.9 My). |
| Diffusivity (L0 / fine) | `0.3` / `0.01 m²/yr` | L0 proxies unresolved sub-1 km hillslopes; fine uses upper physical soil-creep range. |
| Channel head (`--channel-head-c-m2` / `-km2`) | `4500 m²` / `1 km²` | Montgomery & Dietrich threshold plus plain-river area floor. |
| MFD exponent / `--sediment-k-factor` / `--deposition-g` | `1.1` / `4` / `1` | Flow split, loose-sediment erodibility, Yuan et al. (2019) settling number. |
| Ice balance (gain/m, max gain, max melt) / sliding `f_s` | `0.007`, `2`, `10` / `0.5` | Cordonnier et al. (2023); to be replaced by climate snow input. |
| Glacial adverse-bed cutoffs | `0.014`–`0.020` | `1.2–1.7×` reference ice surface slope `0.012` (Alley et al. 2003). |
| Frost factors at -2 °C (`K`, `D`, talus) | `1.25`, `0.60`, `0.15` | Periglacial weakening and solifluction. |
| Orographic rain / anchor / `LakeMud` | `1` / `8 cells, ±2 mm/yr` / `1` | Smith & Barstad (2004); block-anchor cadence; lake-mud diffusion scale. |
| `--start-relief-m`, `--level-bend`, `--headwater-m` | `20 m`, `1`, `156.25 m` | Patch start relief, upsample domain warp, sub-cell headwater lane width. |
| `--area-passes`, `--lake-min-depth`, `--lake-evap-m`, `--shelf-width-km` | `256`, `10 m`, `1.2 m/yr`, `80 km` | Jacobi routing passes, inherited-lake cutoff, evaporation reference, shelf width. |

### Verification

- **Fast sanity check (18 s):** `py -3.13 applications/PlanetGen/scripts/erosion/quick_check.py "<label>"` (verifies `dt`, cell-size, directional, and thin-soil invariance).
- **Pass test suite (~30–100 s):** `py -3.13 applications/PlanetGen/scripts/erosion/test_erosion_passes.py` (pass IDs like `t7 t43` to filter; covers mass balance, exact 1D/lake/rebound solutions, symmetry, the steepness power (T48), layered basin fill (T47), and defaults). Tests that compare against a linear law pass `--stream-n=1`.
- **C++ unit tests:** `planet_erosion_tests` (includes bit-exact lake-solver parity against `ReferenceLakes.cpp` on 1500 random terrains, `test_erosion_rebound.cpp`, `test_erosion_inherited_lakes.cpp`, `test_erosion_volcanoes.cpp`, anchor, mud, and fold tests).
- **FFT self-test:** `PlanetErosionPatch --fft-selftest=<dir> [--validation-full]`, then `py -3.13 applications/PlanetGen/erosion/fft_check.py <dir>`.

---

## Technical Layout

| File(s) | Responsibility |
|---|---|
| `erosion_main.cpp`, `ErosionOptions.*` | Entry point, CLI parsing, cascade orchestration, and `DefaultOptions`. |
| `ErosionLevel.cpp`, `ErosionTileTree.*` | `RunSingleLevel` (upload, step loop, host updates, readback, outputs) and `--tile-tree` branching runner. |
| `ErosionGraph.cpp`, `ErosionGpu.*` | Loom step graph plus one-shot noise, SDF, and upsample graphs; shared compile/tick/readback helpers. |
| `ErosionCascadeGpu.cpp`, `ErosionCascade.cpp`, `ErosionFlood.hpp` | GPU start noise and upsampling, `ConnectToParent`, `PrepareOceanFloor`, template Priority-Flood, double-precision SDF. |
| `ErosionLakes.*`, `ErosionInheritedLakes.*` | Every-step fill-spill-merge host lake solver, `SpreadBasinSediment`, `SpreadLakeMud`, and cross-level `LakeBedController`. |
| `ErosionAnchor.*`, `ErosionRebound.*` | Block-mean `AnchorController` and spectral cosine flexural `PlateSolver`. |
| `ErosionVolcanoes.*`, `ErosionAmplifyPrep.*`, `ErosionRocks.*`, `ErosionPlanet.*` | Volume-exact lava/caldera controller, amplify pre-pass prep, graded rock table, planet gravity/density scaling. |
| `ErosionFft.*` (`Fft.slang`) | Standalone in-place radix-4 float32 complex 2D FFT (256 / 512 / 1024; matches `numpy.fft.fft2`). |
| `ErosionLedger.*`, `ErosionTimers.*`, `ErosionIo.*`, `ErosionTypes.hpp` | `--audit` mass ledger, per-stage host timers, `.npy`/`run.json` I/O, shared data structs. |

---

## Core Physics and Math

### Planet and Gravity Scaling (`ErosionPlanet.hpp`)

Reads the planet descriptor from `patch_meta.json` (absent = Earth; parent and patch must share one planet):

- **Rivers:** Both `river_k` and `G` scale with $(g / g_\oplus)^n$, where $n$ is `--stream-n` (for $n = 1$, incision $\propto \tau^{3/2} \propto g q S$; scaling $G$ with `K` keeps coarse-bedload capacity $K / G$ gravity-independent per Meyer-Peter & Müller). Fine-level durations scale as `--fine-response-times / river_k` so low-gravity worlds reach equal equilibrium progress.
- **Ice, atmosphere, and crust:** Ice deformation scales as $g^3$; stress and 2000 m caps scale as $1 / g$. Rebound densities (2800 kg/m³ crust, 2200 kg/m³ sediment vs. mantle), flexural rigidity ($T_e$), and lapse rate (driving snowline, frost band, and lake evaporation) come from the descriptor.

### Cascade Levels, Borders, Anchoring, and Tile Trees

- **Unified parent coupling (`ConnectToParent`):** A level initializes either from a patch folder (`--parent-dir` runs as level 0 without amplification, `--patch-dir` as level 1) or via GPU upsampling (`UpsampleCascadeLevel`: Catmull-Rom for bedrock, non-overshooting cubic B-spline for all other fields). Both paths couple to their parent identically.
- **Cascade time rule:** Every level finishes at the same timestamp. Level $l \ge 1$ simulates the last $(\text{levels} - l) \times \text{fine\_response\_times} / \text{river\_k}$ years starting from the parent's snapshot at that time (`RecordNextStart`), inheriting evolved seafloor, final coastline, `SeaLevelTempC`, and `IceH`.
- **Border trajectory, inflows, and walls (`BuildEdgeHistory`, `BuildEdgeInflow`):** Border cells never erode; instead, `AnchorU` steers border bedrock along the parent's recorded 25-step elevation trajectory (floored at 0.5 m to prevent spurious ocean flooding). Ring-1 interior cells receive parent MFD water, sediment, and ice inflows every 25 steps. Border cells where parent net outflow does not exceed inflow within 4 coarse cells are walled (`k_BorderWallM`) so rivers cannot immediately exit through inlets.
- **Block-mean anchoring (`AnchorController`):** Every 25 steps, a deadbeat controller over $8 \times 8$ coarse-cell blocks (clamped ±2 mm/yr per block and per cell, bilinearly interpolated) cancels fine-level elevation drift relative to the parent's final state. With `lakes` enabled, it targets **bedrock only** (preventing silt-fill feedback loops), weights corrections toward high ground ($0.1 + (h - \text{low})/(\text{high} - \text{low})$, fading to uniform 1 below 300 m relief), and yields inside blocks that are $\ge 25\%$ inherited lake.
- **Anti-grid-alignment (`--level-bend`, `--start-relief-m`):** Upsampling warps sample coordinates horizontally using world-space `StrataBend` noise (wavelengths 8 parent cells down to 2.5 fine cells, ~0.5 parent cell RMS shift, tapering to 0 over 4 parent cells at borders; terrane edges and lava kind shift via `GroundShiftM`). Patches (not parents) also add equal-slope `--start-relief-m` noise (20 km down to 4 cells) and slope-modulated 4-octave `--fine-perturb-m` noise.
- **Tile trees (`--tile-tree=<json>`):** Runs parent and patch once, then traverses an arbitrary JSON tree of child tiles (512–2048 cells, 2× finer than parent, 384 central valid cells with `0.3125` / `0.6875` child centers) from in-memory parent state. `RunOptions::WorldNoise` aligns start noise to plane coordinates. Sibling tiles do not communicate (`scripts/tile_viewer/seams.py`).

### Fluvial Incision, S1 Sediment, Hillslopes, and Coasts

- **Steepness-power incision (`--stream-n`, `NewtonStreamStep`):** With steepness $s = \sqrt{A}\,S$ in metres,

  $$\text{cut} = K\,s \left(\frac{s}{250\text{ m}}\right)^{n - 1}$$

  so `K` is the rate at $s = 250$ m for any $n$. Each cell takes one Newton step per solver sweep. The cut is convex, so the steps come down to the answer; taking the power from the start of the step would limit a cliff to one cell of retreat per step. $n = 1$ is the linear law, bit-exact with the earlier solver.
- **Single-`K` stream power:** Uses one `river_k` across all resolutions with goSPL MFD weighting ($A^m w$, `--area-passes=256`). Above `--headwater-m` (156.25 m), `StreamAreaRoot` integrates sub-cell knickpoint crossing time $\int ds / (K\sqrt{A})$, distinguishing confined rivers from parallel `--headwater-m`-wide hillslope lanes using cross-flow neighbors.
- **Channel head & soil-vs-rock incision:** Incision ramps smoothly above $\max(A S^2 / C_\text{crit}, A / A_\text{crit})$ (`4500 m²`, `1 km²`). Loose sediment erodes at `4K` (`--sediment-k-factor`): each cell cuts to $\max(h_\text{soil}, h_\text{rock\_shifted})$, where the rock solve pre-lowers the surface by $s(1 - 1/4)$ so thin soil never accelerates bedrock cutting across the whole step. Lake cells are spared from cutting only where water depth exceeds prior-step `SiltDrop` (allowing rivers to cut through self-deposited silt dams).
- **S1 sediment transport (`--deposition-g`, Yuan et al. 2019):** Single-grain flux routes down the MFD graph via warm-started Jacobi (`ErosionSedFluxJacobiTileCS`):

  $$Q_{s,\text{out}} = \frac{Q_{s,\text{in}} + E a}{1 + G a / Q}, \qquad D a = (Q_{s,\text{in}} + E a) \frac{G a}{Q + G a}$$

  `ErosionSedDepositCS` adds non-negative $D\,dt$, offsetting same-step bedrock cut on the same cell first so net-erosional rivers run on bare rock ($k_{sn} = (1 + G) U / K$ with the linear law). Ocean and border cells act as sinks.
- **Roering nonlinear creep, soil limit, and talus (`ErosionDiffuseCS`):** Face flux follows Roering et al. (1999), $q = D S / (1 - (S/S_c)^2)$ capped at $r = S / S_c = 0.95$, using face-averaged diffusivity $0.5(D_i + D_j)$, zero-flux patch borders, and explicit substeps sized from the flux Jacobian $D(1+r^2)/(1-r^2)^2$ (CFL `0.20`). Small updates (< 64 ulps) apply unbiased stochastic rounding (`AddUnbiased`). With `--soil-rate > 0`, bare rock converts to soil at $\le \text{soil\_rate} \cdot D_\text{mult} \cdot e^{-s/0.5\text{ m}}$ and only soil creeps (one directional vector capped at 1/4 cell soil per substep); hard rock stands up to `--cliff-angles` (50° granite/sandstone, 55° limestone/welded ash, 58° basalt). Talus relaxes bedrock steps above $S_c$ independently of sediment.
- **Lateral, fans, and waves:** Lateral erosion acts on rivers $\ge 50\text{ km}^2$ (65% enters S1, 35% becomes floodplain; scaled by `dt / 15 kyr`). Alluvial fans (`ErosionCoastalCS`) spread sediment down surface height where slope $< 0.14$ (≤ 1/4 donor per face). Coastal waves cut ground $< 420$ m down to a `-5 m` wave base (submerged cells require $\ge 2$ open-ocean neighbors).
- **Basin fill supply (`ErosionUpliftCS`):** Subsiding basins from L0 receive sediment supply $\max(-U, 0)\,\text{smoothstep}(0.2, 1.0, \text{basin\_fill\_km})$ so they maintain surface elevation rather than excavating dry holes.

### Ocean, Lakes (S2), and Inherited Lakes

- **Ocean (`ErosionOceanUpdateCS`):** Ocean membership is a live sea-level test (`OceanBase < CurrentSeaLevelM()`), where `StepState[1]` publishes one sea level per step to GPU and host. `PrepareOceanFloor` shapes initial ocean depth (80 km shelf to -120 m, 50 km slope to -3500 m, 400 km abyss to -4500 m, preserving deeper trenches) and computes initial marine spill height via Priority-Flood. Land draining to ocean below sea level lowers `OceanBase` monotonically (closed lakes below sea are protected as Dead Seas).
- **Fill-spill-merge lakes (`ErosionLakes.cpp`):** Runs every step on the host (Barnes, Callaghan & Wickert 2021) using order-independent tie-breaking (`SaddleBetter` + integer units), SIMD `FloatVector8` drains, pointer-jumping pool labels, `EpsFlood`, and dependency-ordered `FillLakesInOrder` (~9.5 ms at 768²). Any rule change must update `tests/unit_tests/planet_erosion/ReferenceLakes.cpp` first to keep bit-exact parity.
  - Water balance equates catchment precipitation + upstream spill to $(E + \text{seepage}) \times \text{area}$, with $E = \text{lake\_evap\_m} \cdot \max(T, 0)/20^\circ\text{C}$ (6.5 °C/km lapse at spill height) and rock-family seepage (limestone 2, mafic 1, sandstone/regolith 0.5, shale 0.005 m/yr; 5 m mud seals to 0.01).
  - Writes `LakeWater` (one global eps flood from sea/border, 2–3 ulp/cell routing slope), `LakeState` (0 dry, 1 open, 2 closed, 3 dry closed floor), `LakeRecv` (D8 outlet + up to 8 spillway cells; MFD fan-out inside lake weighted by `LakeRouteCost`), `LakeLoss`, and `LakeSed`.
  - Closed-basin trapped sediment spreads over the lowest basin floor cells (`SpreadBasinSediment` → `LakeFill`). Open-lake mud diffuses toward flat floors over shifted 20 km squares at 1/50 kyr (`SpreadLakeMud`). Cells under > 1 m ice never count as lake.
- **Inherited lakes (`ErosionInheritedLakes.cpp`):** Lakes deeper than `--lake-min-depth` (10 m) propagate to child levels: border cells beside an inherited lake pin `PinnedWater` to the lake level, `LakeBedController` tracks parent bedrock height (±2 mm/yr every 25 steps), and `AnchorController` yields.

### Lithology, Tectonics, Volcanoes, Rebound, Glaciers, and Rain

- **Moving strata & 3-part cover (`ErosionStrataCS`):** Rock identity evaluates at material height `bedrock - RockRise` (`RockRise` integrates uplift, rebound, and anchor). Cover strips from top down (`WearH`): basin fill (`cover_fill_m.npy`; plain fill is layer 32 with K mult 1.2, and layered fill takes the rock of the stack in `fill_stack_id.npy`, `0` = plain) → flood basalt (`cover_lava_m.npy`, layer 18) → terrane stack (`strata_model.json`, `stack_id.npy`, `cover_m.npy`) → basement. Fill beds lie flat over the folds, because fill is younger. Layers (200–800 m) carry per-repeat hashed contrast (`0.15 + 0.85 h²`), world-noise depth jitter, 5-sample footprint anti-aliasing, and thin sub-beds (40–90 m, up to 1.7× contrast, fading when cell depth span exceeds bed thickness). `KMult` carries fracture/seam damage only; `--rock-contrast` pivots around `0.5`.
- **Basement metamorphic grade (`--basement-grade`, `ErosionRocks.cpp`):** Exhumation depth (`exhumation_km.npy` + run wear, capped at `bottom_grade.npy`) hardens basement at 10, 20, and 28 km (3 km blends):

  | Basement family (K mult before `--rock-contrast`) | < 10 km | Slate | Gneiss | Granulite |
  |---|---|---|---|---|
  | Shale | `1.40` | `0.70` | `0.55` | `0.35` |
  | Metamorphic | `0.55` | `0.55` | `0.40` | `0.30` |
  | Granite | `0.25` | `0.25` | `0.25` | `0.25` |

- **Cracks (`--cracks`):** Uses `log_joints_per_m.npy` on basement relative to young-belt reference (≥ 10 joints/m = unchanged): $K \propto \sqrt{\text{joints}}$ and cliff angles gain 11.4° per decade of fewer joints (capped at +8°; Neely et al. 2019). Only hardens unstrained basement.
- **Growing folds & plains swells (`Amplify.slang`):** One-shot pre-pass on the first sub-parent level that preserves mean land uplift. Adds `--fold-growth` × `fold_growth_m_per_yr.npy` (active on squeezed crust including basin fill) plus positive-only 60/140 km plains swells (faded out under basin fill and rough terrain).
- **Volcanoes (`VolcanoController`, `eruptions.json`):** Every 25 steps, flow-fills terrain reachable from each active vent up to an exact-volume summit profile (stratovolcano 31°–4°, shield 6°–3°, ash flow < 2° + caldera subsidence, dome, rift cones). Deposits `Lava` cap (4 floats/cell; andesite K mult 0.4; lithifies buried sediment 1:1). Rebound, anchor, and lake-bed controllers include upcoming lava load and caldera subsidence.
- **Flexural rebound (`PlateSolver`, `ErosionRebound.cpp`):** Every 25 steps, solves spectral cosine flexure on 20 km blocks ($\text{response} = (\rho_c/\rho_m) / (1 + D k^4 / (\rho_m g))$ using planet $T_e$, < 1% runtime) for net erosion/sediment load (sediment weighs 2200 vs. 2800 kg/m³ rock, conserving volume). Applies via `AnchorU`; fine levels combine parent rise with plate response to local erosion difference.
- **Steady-state glaciers (`ErosionIce*`, `--glacial-first-level=1`):** Computes steady glacier geometry each step (Hergarten 2021; Liebl et al. 2023; Cordonnier et al. 2023). Routes ice via MFD exponent 4 (`ErosionIceReceiverCS`), sums $b = \min(2, 0.007(z_s - \text{ELA}))$ (`ErosionIceFluxJacobiTileCS`), computes thickness $H = ((1-f_s) q / (c S^3))^{1/5}$ (200 kPa stress caps, $f_s=0.5$, $c=2.2\times 10^{-5}$), and abrades at $E = K_g f_s q / H$ ($K_g = 5\times 10^{-5}/\text{m}$, ≤ $H/8$/pass). Basin ice fill uses ice-free `BareWater` (updated every 5 lake steps) so ice cannot hold itself up; sub-ice rivers cannot cut below downstream ground; glacial cutting fades out at 14–20 m/km adverse bed slope (`1.2–1.7 × 0.012`). Parent ice flux enters across fine borders (`IceFluxFrames`, `IceRouteFrames`).
- **Orographic rain (`ErosionOrographicTransferCS`, `ErosionFft.*`):** Fine levels interpolate parent rain history (`BuildRainHistory`, every 25 steps) and add only high-pass orographic perturbation (`ParentM` excludes parent-resolved topography), renormalizing land mean to base rain.

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **Long-wear plateau retreat still depends on cell size:** While single-`K` matches short scarp retreat (T25), multi-tens-of-km plateau retreat slows on finer cells (80 → 35 km from 5 km to 312 m) due to interfluve valley spacing; a 5 km parent sits ~200 m lower than a 1.25 km child on terrain starting > 3 km.
- **Fine-level block means rise without anchoring:** At L0, 94% of land exceeds the 1 km² channel head; at L1/L2 only 16%/7% do, leaving hillslopes to steepen toward talus angle without a dedicated high-relief hillslope transport law.
- **Monotonic ocean mask:** `OceanBase` only decreases; rising sills never re-isolate flooded bays, and lava flowing into the sea disappears rather than building new land.
- **Glacier simplifications:** Steady-state (no glacial cycles), fixed 0.012 reference surface slope for overdeepening, crest ice remains ~80% of trough ice, and glacial mass balance uses lapse-rate ELA until climate snow replaces it.
- **Earth-tuned holdouts:** Channel head, lateral bank wear, volcano shapes, wave erosion, and orographic rain constants do not yet scale with planet gravity or atmosphere.
- **Orographic relief uses initial sea level** (ignores `--sea-swing-m`); suspended sediment gravity scaling (Braat et al. 2024) is omitted; strata datums between separate parent and patch `strata_model.json` files are not yet unified; `Amplify` zero-mean subtraction shifts land slightly (~3.5 m/7.5 My) depending on patch extent.
- **Minor float32 residuals:** On very high terrain at 156 m cells, diffuse stochastic rounding retains ~`1e-5` volume drift (1–3 cm over a run, occasionally tripping ledger bounds). Float coordinates have ~3 cm ulp at 440 km; `FillEpsM = 1e-3 m` warns when < 4 ulp at > 4 km elevation.
- **Lake & volcano edge limits:** Volcanoes lack craters and volcanic necks; faint seams can appear at parent lake-mask edges; near-flat lake floors under `SpreadLakeMud` slow `SolvePool` (~75 ms vs. 49 ms); individual shallow ponds (~4 m) on plains are chaotic across levels while total wet cover holds; closed-basin `LakeFill` lags by one step at fine-level start.
- **Border safety without `--parent-dir`:** Level 0 borders stay fixed at start elevation; inspect only inside `margin_px`.

---

## Data Contracts and Audit Ledger

### Outputs (per level folder)

`run.json`, `ocean.npy`, `water_surface_m.npy`, `lake_depth_m.npy`, `lake_state.npy`, `lake_kind.npy` (`0` dry, `1` seasonal, `2` inherited lake), `sed_flux_m3yr.npy`, `ice_flux_m3yr.npy`, `rock_rise_m.npy`, `cover_m.npy`, `rock_layer.npy` (`16+kind` lava, `18` flood basalt, `32` plain basin fill, `33+` = layer 0 and up of the fill's stack), `rock_family.npy` (plain fill reports as sandstone; grades not yet distinguished), `strata_index.npy`, `lava_m.npy`, `audit.json` (with `--audit`). Use `scripts/erosion/lake_map.py <level dir> --out X.png --contour-m N` for shaded topographic + lake maps.

### Audit Ledger Contracts (`--audit`)

`ErosionAuditCS` snapshots bedrock, sediment, and ice after every modifying pass and `ErosionAuditReduceCS` sums 26 fields in Kahan precision (floor `max(4 ulp, 1e-3 m)`). Every pass must keep values finite and sediment/ice $\ge 0$:

| Pass | Contract |
|---|---|
| `Uplift` | Land bedrock gain = $\sum U\,dt$ (+ anchor/border/rebound/caldera); sediment gain = `SupplyExpected` + `LakeFill` + `ImportExpected`; lava tracked explicitly. |
| `Fluvial` | Ground never rises. |
| `Transport` | Deposited volume $\le$ fluvial + lateral cut in the same step. |
| `Diffuse`, `Talus`, `Lateral`, `Coastal`, `Glacial` | Total land volume never grows; `Diffuse`, `Talus`, and `Glacial` never raise bedrock. |
| `Amplify` | Mean land `U` conserved within 0.1%; terrain unchanged. |

*(Limitation: ocean and border cells are never written by erosion passes, so the ledger sees net land change rather than distinguishing ocean export from a sink; ring sums isolate boundary gains.)*
