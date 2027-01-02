# PlanetGen: Benchmarks, Sweeps & Simulation History

Topic-indexed record of GPU benchmarks, optimization sweeps, rejected designs, and geophysical calibration measurements extracted from `README.md`. Read [`README.md`](README.md) first for the current architecture and CLI.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| PG-VERIFY-01 | Verification | Proven | Planted-fault contract tests for `distance`, `uplift`, `torque`, `live`, and `chain` reset; why orogeny/accretion checks stay exact | `PlanetGenCheck`, `RecordReset`, `PlateCellCount` |
| PG-PERF-01 | Fibonacci Bench | Baseline | Initial RTX 4080 baseline (2026-11-18): 100k step 339.5 us; `SumPlatesCS` 118.8 us dominated by wave atomic contention (49 us) | `PlanetGenBench`, `SumPlatesCS`, `NearestFrontPointCS` |
| PG-PERF-02 | Live Cell List | Adopted | Pass 3b live list (2026-11-18): 100k step 310-336 -> 148.2 us (2.1-2.3x); 10k 9% slower due to 4-5 us empty dispatch floor | `LiveCells.slang`, `CountLiveCellsCS`, `ScatterLiveCellsCS` |
| PG-PERF-03 | Front Search | Adopted | Groupshared 64-point tiling + 4 candidates (2026-11-18): `NearestFrontPointCS` 25.6 -> 18.4 us, step 127.1 us; WAIT 33% -> 12% | `NearestFrontPointCS` |
| PG-PERF-04 | Owners / Offsets | Adopted | Plate cone culling + 1-wave `WavePrefixSum` offsets (2026-11-19): `OwnersCS` 44.1 -> 27.8 us, step 129.9 -> 112.5 us (108.1 pass-only) | `PlateCapCenters`, `PlateCapSpread`, `OffsetLiveCellsCS` |
| PG-PERF-05 | Point Order | Rejected | HEALPix point-order-only (2026-11-19): cut plates/wave 7.96 -> 2.82 but tripled memory sectors (10 -> 28/wave), slowing 100k `OwnersCS` 28.8 -> 30.8 us | `HealpixPointOrder`, `OwnersOrder` |
| PG-PERF-06 | Packed Buffers | Adopted | Packed 8/16 B buffers + `SameAs:` aliasing + dot-max search (2026-11-19): 100k bench 106.5 us (3.18x over baseline); `MovePlates` & `RenderMapCS` | `SameAs:`, `CrustFlagsPackedIn`, `MovePlatesAndClearCountersCS` |
| PG-HEALPIX-01 | Native HEALPix | Locked | PlanetGen v2 Phase 1 (2026-11-20): unified Nested HEALPix `order 7` 146.4 us (0.745 ns/cell), `order 8` 443.4 us (0.564 ns/cell) | `HEALPix.slang`, `FrontDistanceAndUpliftCS`, `HealpixProbeCS` |
| PG-LOOM-01 | Loom Baseline | Measured | Loom trace & memory audit (2026-11-26, Runs 9-14): 300 us o7 / 902 us o8; `RenderOnTrigger` saved 507 us/step; reach-floor removal -9% o8; 752 MiB breakdown | `PlanetGenLoom`, `RenderOnTrigger`, `FrontDistanceAndUpliftCS` |
| PG-SIM-01 | Rifting | Adopted | Rifting (2026-11-26): 6.9 us o7; largest landmass 20.9% -> 10.1%, `coast_D` 1.26 -> 1.32; hashing plate-grid indices fixed 200 My determinism drift | `Rift.slang`, `DecideRiftCS`, `SplitPlateCS` |
| PG-SIM-02 | Erosion / Hypsometry | Calibrated | Diffusion + collapse (2026-11-26): snow 8.3% -> 0%, mean land 2.43 -> 1.00 km vs Earth 0.84 km; low-land (<0.5 km) & land-growth gaps identified | `Erosion.slang`, `ContinentErosion`, `CollapseTimeMy` |
| PG-SIM-03 | Crust Lifecycle | Adopted | Gather kill + spreading-only gap fill (2026-11-27, Runs 15-16): dead top cells 300-340 -> 0; ocean births 1,638 -> 1,201/step; margin copy bug grew land to 55% | `KillSubductedCS`, `ClassifyGapsCS`, `FillSpreadingGapsCS` |
| PG-SIM-04 | Ocean Depth | Calibrated | `OceanErosion = 0.1` + GDH1 + 0.8 km sediment (2026-11-27): `ocean_arc_relief_frac` 0.198 -> 0.029; W1 0.76 -> 0.56 km; shelf margin gap 0.29 km remains | `OceanFloorElevationKm`, `OceanErosion`, `IslandArcReachKm` |
| PG-SIM-05 | Volume Ledger | Baseline | Exact 64-bit volume budget closes to 0 at o8 (2026-12-05); exposed +3-4 km3/yr collision surge gain & -3.4-4.3 km3/yr erosion loss | `TelemetryVolumeCutCS`, `volume_budget_open_m` |
| PG-SIM-06 | Edge Chains | Verified | E2a (2026-12-05): bit-exact V1 parity, comb teeth eliminated, 0 overflow; open ~15 splits/step ID churn near `ChainHingeMinCells = 16` | `EdgeChains.slang`, `EdgeChainDecideCS`, `ChainHingeMinCells` |

---

## Verification & Planted Faults

### [PG-VERIFY-01] Contract Verification & Exact-Flag Rationale
- Before each pass merged, its check was validated against a throwaway implementation plus planted faults:
  - `distance`: skipping the last front point per plate failed 1,699 / 998 cells (10k points).
  - `uplift`: max relief error `4.8e-7 km`; removing arc accretion failed 3 cells (100k points). Because only 3 cells accrete at 100k (0 at 10k), orogeny and continental checks remain **exact** so a broken accretion kernel cannot pass under a small tolerance.
  - `torque`: pull error `7.9e-5` relative (100k); removing `sqrt(slabAge)` weight failed 9 plates (10k).
  - `live`: broken scatter slot advance failed 9 plate ranges (10k); rounded-down indirect group count (156 groups for 10,014 cells) left 30 cells without front points in `chain`.
  - `chain` reset: omitting `PlateCellCount` reset failed all 20 plate counts (10k). One border point (`p3_cell`) differs at 100k from `owners` with no downstream change.
- `distance`, `uplift`, and `chain` compare live cells only (passes on the live list do not write dead cells; `FillGapsCS` zeroes relief when a cell returns).
- **Pass 2 votes (`IAtomicBuffer<uint>.Add`):** Not wave-aggregated because voter pair indices differ across lanes and only 808/100k points vote (0.8%, avg 1.1 voters per active wave -> perfect aggregation would save only 18 of 808 atomics).

---

## Fibonacci Benchmarks & Shader Optimization Sweeps

### [PG-PERF-01] Initial Fibonacci Baseline (2026-11-18, RTX 4080)
RTX 4080, clang-cl RelWithDebInfo, byte crust flags, 20 plates (`--dispatches`, medians in us; CPU submit-to-fence 0.52 ms at 100k):

| Scope | 10,000 pts | 100,000 pts |
|---|---|---|
| Step | 60.6 | 339.5 |
| 1 Owners (`OwnersCS`) | 14.0 | 47.1 |
| 2 Top plate | 7.2 | 9.2 |
| 3 Crust | 6.1 | 10.2 |
| 4 Front distance (`NearestFrontPointCS`) | 14.3 | 126.0 (112.6) |
| 6 Torque sums (`SumPlatesCS` / `SumPullCS`) | 14.3 | 123.9 (118.8 / 6.1) |
| 5 Uplift (`UpliftCS`) | 4.1 | 22.5 |

- **`SumPlatesCS` contention diagnosis:** Replacing `LatticePoint` left runtime at 117.8 us (math was not the bottleneck). Removing the 3 position-sum atomics dropped it to 68.6 us (~16 us/atomic across 3,125 waves hitting 5 per-plate counters).

### [PG-PERF-02] Live Cell List Pass 3b (2026-11-18)
Only ~5% of `[plate][cell]` is alive (100,048 / 2,000,000 at 100k; 73% of wave32 had 0 live lanes). Adding pass 3b cut 100k step from **310–336 us -> 148.2 us** (2.1–2.3x): `NearestFrontPointCS` 112.6 -> 33.8 us, `SumPlatesCS` 118.8 -> 25.6 us (all of 3b), `UpliftCS` 22.5 -> 7.2 us. At 10k points, step rose 60.6 -> 66.1 us (+9%) because 3 extra dispatches hit the ~4–5 us empty dispatch floor (`OffsetLiveCellsCS` = 5 us for 1 thread). Initial throughput read (% peak, 100k): `OwnersCS` SM 67 / L2 53 / DRAM 42; `NearestFrontPointCS` SM 52 / occ 38 / DRAM 5; `UpliftCS` L2 49 / DRAM 51 / SM 5.

### [PG-PERF-03] `NearestFrontPointCS` Groupshared Tiling (2026-11-18)
100k live cells (~3,100 warps < 76 SMs x 48) faced avg 147 front points/plate (max 277), stalling on WAIT 33% and LGSB 29%:

| Variant (100k, alternated `--dispatches`) | `NearestFrontPointCS` (us) | Step (us) |
|---|---|---|
| 1 candidate, 1 load/step (`float4`) | 25.6 | 137.0 |
| 4 candidates, 4 loads/step | 24.6–25.6 | 136.7 |
| 4 candidates, 8 loads/step | 23.6 | 134.8 |
| Groupshared 64-point tile, 4 candidates | **18.4** | **130.1** (127.1 pass-only) |

4 candidates cut WAIT to 12% (shifting stall to LGSB 41%); 64-point shared tiles amortized L1 round trips across lanes using a total `(distance, frontPointIdx)` merge order.

### [PG-PERF-04] `OwnersCS` Cone Culling & Wave-Op Offsets (2026-11-19)
Pass 3b emitted per-plate caps (`PlateCapCenters`, `PlateCapSpread` + 2-cell margin) loaded into `OwnersCS` groupshared; `OffsetLiveCellsCS` and `OffsetFrontPointsCS` moved to 1-wave `WavePrefixSum`:
- 100k (`--dispatches`, alternated): Step **129.9 -> 112.5 us** (108.1 pass-only); `OwnersCS` **44.1 -> 27.8 us**; offsets **10.2 -> 6.2 us**; `ScatterLiveCellsCS` 7.7 -> 9.3 us.
- 10k (pass-only): Step **60.2 -> 54.3 us**; `OwnersCS` 13.6 -> 11.2 us.
- Post-change profiler (100k): `OwnersCS` LGSB 46% on crust gathers; `NearestFrontPointCS` issue-bound (NOTSEL 22%, WAIT 21%, SELECT 19%); `CountLiveCellsCS` LGSB 49%; `ScatterLiveCellsCS` THDBAR 23%.
- **Noise caveat:** Identical binary drifted between 125–131 us and 112.5 us across machine states; always alternate builds.

### [PG-PERF-05] HEALPix Point-Order-Only Experiment (2026-11-19, Rejected)
Sorting `OwnersCS` thread order via `OwnersOrder[i]` in HEALPix nested order reduced plates tested/wave from **7.96 -> 2.82** (100k) and **8.27 -> 3.55** (10k) (3D Morton & cube+Morton within 2%). However, 100k `OwnersCS` slowed **28.8 -> 30.8 us** (10k sped up 12.2 -> 10.3 us): spiral-ordered crust arrays cost ~10 sectors/wave per plate vs ~28 sectors/wave under HEALPix point order, keeping total memory traffic flat (~80 sectors/wave) while scattering outputs. **Lesson:** Point order only wins when memory storage order matches it—motivating full Nested HEALPix adoption (`PG-HEALPIX-01`).
- *HEALPix construction notes:* 12 equal-area base faces (z cuts at +/- 2/3: 4 north cap, 4 equatorial belt, 4 south cap); equal-area `(jp, jm)` diagonal belt projection and `sqrt(1 - |z|)` polar scaling; `Nside = 2^order` `(ix, iy)` interleaved via 2D Morton code so `index >> 2` is the quadtree parent.

### [PG-PERF-06] Packed Vector Buffers, `SameAs:` Aliasing & 3.18x Speedup (2026-11-19)
Coalesced split arrays into 8/16-byte vectors (`Owners` `int4`, `CrustState` `float4`, `FrontData` `float4`, `CellFronts` `int2`, `PlateCounters` `int4`, `PoleRatesIn` `float4`, `Rotations` 3x `float4`), added `[ls_resource_tags("SameAs:...")]` RO aliasing, coalesced 4-byte `CrustFlagsPackedIn` + `(packed4 & 0x01010101u) == 0u` dead-chunk skip (`CountLiveCellsCS` 8.2 us, `ScatterLiveCellsCS` 7.8 us), switched `NearestFrontPointCS` to dot-max with post-loop `asin` (20.5 -> 14.3 us bench; 21.6 -> 16.9 us locked 2205 MHz), and added `MovePlatesAndClearCountersCS` + `RenderMapCS` + `PlanetGenTimelapse`.
- **100k bench median:** **106.5 us** (96.3 us min) vs. 339.5 us baseline (**3.18x speedup**). Locked-clock Nsight Runs 1–5 stored in `build/profiler_captures/planetgen_diag.db`.

---

## Native HEALPix & Loom Simulation History

### [PG-HEALPIX-01] PlanetGen v2 Phase 1 Native Nested HEALPix Lock (2026-11-20)
Migrated passes 1–6 and `RenderMapCS` to unified Nested HEALPix (`12 x 4^order` cells, verified bit-exact orders 1–5 host + order 6 GPU `HealpixProbeCS`), fused `CountFrontPointsCS` into `RemoveSubductedCS`, added lane-0 `32x32` tile cap-culling + `LiveGroupCounts` zero-skip, 3-tier `SortFrontPointsCS` + indirect `BuildFrontTileCapsCS`, and fused `FrontDistanceAndUpliftCS`:
- **Locked baselines (RTX 4080, RelWithDebInfo, bytes):** `order 7` (196,608 cells) = **146.4 us** (**0.745 ns/cell**, 30% faster/cell than 100k Fibonacci); `order 8` (786,432 cells) = **443.4 us** (**0.564 ns/cell**). Nsight Runs 6–8 in `planetgen_diag.db`.

### [PG-LOOM-01] Loom Baseline Time & Memory Audit (2026-11-26, Runs 9–14)
`PlanetGenLoom --preset=earth --shaping=earth --dt=0.5 --plumes=default --timestamps`, submit 400, 28 plate slots (20 + 8 rift), locked base clocks:
- **Initial Runs 9/10:** Sim (38 dispatches) **300 us (o7) / 902 us (o8)**; `FrontDistanceAndUpliftCS` 116 us (39%) / 519 us (58%); `OwnersCS` 23 / 66 us; `ApplyMantlePlumesCS` 19 / 63 us; idle collision phase (16 dispatches) 29 / 34 us; 19–20 sub-3 us dispatches (~1.25 us/empty dispatch); `RenderMapCS` **507 / 506 us** every step.
- **Memory footprint (o7 / o8 = 188 / 752 MiB):** `CrustState` 84/336 MiB, `CrustFlags` 5/21 MiB, `CellFronts` 42/168 MiB, `LiveCell` 21/84 MiB, `ErodedRelief` 21/84 MiB, per-point buffers 15/59 MiB. Live-list-indexed buffers (`CellFronts`, `LiveCell`, `ErodedRelief`) only need ~1.5 N capacity (~45 MiB vs 392 MiB at o8); sparse pages solve `CrustState`/`CrustFlags`.
- **Same-day fixes (Runs 11–14):** `RenderOnTrigger` removed 507 us from non-capture bake steps. Replacing fixed 1850/500 km group-cull floors with actual uplift reach cut `FrontDistanceAndUpliftCS` at o8 from **713 -> 652 us (-9%)** with 0 pixel diff over 200 My (o7 flat 110 -> 111 us).

### [PG-SIM-01] Rifting Bring-Up & Determinism Fix (2026-11-26)
- **Cost (o7, earth, RTX 4080):** `DecideRiftCS` 3.1 us, `SplitPlateCS` 1.7 us, `RefreshOwnersAfterRiftCS` 2.1 us (out of ~217 us sim).
- **Effect (s42, o7, dt 0.5, 200 My):** Largest landmass **20.9% -> 10.1%** of sphere; `coast_D` **1.26 -> 1.32**. Land still grew 26.6% -> 37% by 400 My (no continental sink).
- **Determinism bug:** Initial `DecideRiftCS` selected continental cells from `LiveCell` slots whose order depended on atomic cursors, causing runs to diverge by 200 My. Hashing plate-grid cell indices instead restored pixel-exact repeatability.

### [PG-SIM-02] Landscape Erosion & Hypsometry Calibration (2026-11-26)
- **Cost (RTX 4080):** `ErodeReliefCS` 8.2 us / `ApplyErosionCS` 5.1 us (o7); 15.4 / 9.2 us (o8).
- **Sweep (o7, s42, 400 My, % sphere):**
  - No erosion: Land 37.3, Highland 26.0, Snow 8.30, Max landmass 28.9.
  - Diffusion + collapse tau 5 My: 37.0 / 28.6 / 0.73 / 33.3.
  - Collapse tau 2 My: 37.3 / 26.3 / 0.00 / 23.3.
  - tau 2 + reach 800/500 km + `ContinentErosion` 0.25: 34.8 / **8.9** / **0.00** / 17.4.
- **ETOPO1 Hypsometry (% land area by elevation band, 400 My s42):**
  - Earth: Land 29%, Mean land 0.84 km, Mean sea -3.7 km | 0–0.5: 52, 0.5–1: 19, 1–2: 18, 2–3: 7, >3: 4.
  - Old values: 35.3%, 2.43 km, -4.08 km | 7 / 10 / 26 / 24 / 34.
  - Earth shaping preset (400 My): 35.3%, **1.00 km**, -3.96 km | 11 / 46 / 39 / 4 / 0.2.
  - Remaining gaps: fixed 0.5 km continental base prevents low land (<0.5 km: 11% vs Earth 52%), and arc accretion grows land monotonically.

### [PG-SIM-03] Gather Subduction Kill & Spreading-Only Gap Fill (2026-11-27, Runs 15–16)
- **Subduction kill:** Reference per-world-point kill left **300–340 dead top cells/step** at 300 My. `SubductionFrontsCS` (14.4/34.9 us o7/o8) + `KillSubductedCS` (25.3/58.9 us o7/o8, memory-bound on THDBAR/LGSB) cut dead top cells to **0** (byte-for-byte repeatable; `N_eff` 10.1 -> 12.5 s42, 5.1 -> 7.5 s7).
- **Spreading-only gap fill:** `ClassifyGapsCS` (12/20 us o7/o8) + `FillSpreadingGapsCS` cut mean ocean births 0–400 My from **1,638 -> 1,201/step (s42)** and **1,430 -> 1,071/step (s7)** (~1.8x Earth rate), cut small continental fragments (<= 4 cells) from 55/34 -> 33/7, and removed most thin seafloor age stripes.
- **Rejected v1 bug:** Allowing boundary gaps to copy continental neighbors grew continents by 1 cell/step at margins, ballooning land fraction from 28% -> 55% by 400 My.
- **Runs 15–16 total step:** o7 360 -> 448 us (collision occurred in traced step; ~+7 us without collision); o8 **1,104 -> 909 us** because 250 km arc reach cut `FrontDistanceAndUpliftCS` 651 -> 411 us, more than paying for `KillSubductedCS`.

### [PG-SIM-04] Ocean Relief Decay & GDH1 Depth Calibration (2026-11-27)
- **Ocean relief decay (`OceanErosion = 0.1`, `IslandArcReachKm = 250`, o7 400 My s42/s7):** `ocean_arc_relief_frac` **0.198/0.193 -> 0.029/0.026**, land 0.394/0.392 -> 0.281/0.316, 1-cell pinholes 64/54 -> 16/15, fragments 167/119 -> 55/34. Removing arc relief exposed that reference ocean floor was 0.5–0.9 km deeper than ETOPO1 (W1 rose 0.30/0.29 -> 0.75/0.59 km).
- **GDH1 + 0.8 km sediment (40 My time constant):** Offline curve fit matched live runs exactly, improving W1 at 400 My from **0.67/0.62 -> 0.56/0.49 km** (abyssal band <0.55 quantile: 0.28 -> 0.17 km; land 0.11 km; submerged continental shelf/slope band 0.55–0.71 stays ~0.29 km until continental thickness is modeled).

### [PG-SIM-05] Crust Volume Ledger Baseline (2026-12-05, o8 s42/s7)
Budget closed to **0** at all checkpoints (0–400 My) identically across subgroup caps 0 and 1. Mean rates (km^3/yr):
- Ocean: spreading `+29.3/+27.5`, subduction `-31.2/-29.5`, uplift `+2.0/+2.2`, plumes `+0.3/+0.3` (near steady state).
- Continent: collision **`+3.3/+4.1`** (artificial orogeny surge gain -> Track V4), erosion **`-3.4/-4.3`** (destroyed instead of deposited on shelves -> Track V3), uplift `-0.3/-0.3`, net -2.7/-2.0% over 400 My.

### [PG-SIM-06] Edge Chains E2a Baseline & ID Churn (2026-12-05, o8 s42/s7)
- Bit-exact V1 parity across all 10 checkpoints (0–400 My) and subgroup caps 0 & 1; self-verify PASS; 104–186 / 110–244 slotted chains, 0 root/slot overflows; eliminated boundary comb teeth in mode 9.
- Cumulative 400 My: births 1,299/1,603, deaths 2,930/3,248, splits **12,090/13,274**, kind changes 405/427.
- **Open before E2b:** ~15 splits/step indicates ID churn near `ChainHingeMinCells = 16` / `ChainMinCells = 4`; measure slot lifetime and higher `ChainHingeMinCells` before wiring `ClassifyGapsCS` to chain kinds.
