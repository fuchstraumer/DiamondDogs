# PlanetGen Erosion — Engineering History, Traps, and Sweeps

Topic-indexed log of bug post-mortems, rejected approaches, solver optimizations, and calibration sweeps for `PlanetErosionPatch`. Read the **Quick Index** first, then jump to specific `[E-...]` entries.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| E-OCEAN-01 | Ocean | Replaced | Fixed ocean mask blocked shore migration & offshore sediment → live `OceanBase < sea` test | `ErosionOceanUpdateCS`, `--shelf-fill-m` (removed) |
| E-LAKE-01 | Lakes | Fixed | Starting Planchon-Darboux at ground left 85% of land in closed hollows; removed `--lake-fill` mass creation | `ErosionFillTileWarmCS`, `--lake-fill` (removed) |
| E-LAKE-02 | Lakes | Fixed | Trapping sediment in every pit created flat hillside tables; uncapped trapping made 2,700 km towers | `SedOutflowM3Yr`, `LakeState` |
| E-LAKE-03 | Lakes | Fixed | Single-receiver lake routing built straight causeways; independent lake levels stranded 66,000 km² rivers | `LakeRecv`, `LakeRouteCost`, `EpsFlood` |
| E-LAKE-04 | Lakes | Fixed | Subsiding dry coast cell sank to -300 m as "closed basin"; 256-round merge cap left unmerged pits; `--area-passes` 64 vs 256 | `ErosionLakes.cpp`, `--area-passes`, T14–T21 |
| E-LAKE-05 | Lakes | Fixed | Closed-basin sediment piled on outlet cell raising rim; open-lake causeways → `SpreadBasinSediment` & `SpreadLakeMud` | `SpreadBasinSediment`, `SpreadLakeMud`, `LakeFill`, T22 |
| E-LAKE-06 | Lakes | Perf | Host lake solver cut 107 ms → 9.5 ms (768²); rejected extra sweeps, branchless queue, streaming stores | `ErosionLakes.cpp`, `ReferenceLakes.cpp` |
| E-LAKE-07 | Inherited | Fixed | Cross-border lakes drained (34,000 → 12 km²); ground target made 1,200 m holes; 1-cell anchor mask made square bays | `LakeBedController`, `AnchorController`, T30 |
| E-LAKE-08 | Lakes | Open | Levels disagree about lakes: shallow ponds shield river beds, and dams open only a few cells per step, so fine levels keep lakes that coarse ones drain | `IsUnderLake`, `--dt-yr`, `SetEdgeInflow` |
| E-CASC-01 | Cascade | Fixed | Soft 125 m slopes (4 fixes: cascade time rule, `FineDiffusivity`, Catmull-Rom, `A S^2` channel head) + `SeaLevelTempC=0` all-ice bug | `--fine-time-scale` (removed), `UpsampleCascadeLevel` |
| E-CASC-02 | Borders | Fixed | Held borders dammed 76% lakes; bedrock floor lifted L2 +2.4 km; false 71,500 km² border river; 70,000 km² inlet bypass | `BuildEdgeHistory`, `BuildEdgeInflow`, `k_BorderWallM`, T16–T18 |
| E-CASC-03 | Anchor | Fixed | Uniform anchor dammed 650 m lakes; per-block weights printed square lakes; ground target sank silt basins; plain lumps | `AnchorController`, `AnchorWeight` |
| E-CASC-04 | Rain | Fixed | Frozen parent rain starved fine scarps; un-filtered orographic rain double-counted mountains (0.48 → 0.97 corr) | `BuildRainHistory`, `ParentM`, T26 |
| E-CASC-05 | Grid | Fixed | 85–94% of ruled 45° fine rivers inherited straight parent paths → `--level-bend` & `--start-relief-m` (not on parent!) | `StrataBend`, `GroundShiftM`, T35 |
| E-FLUV-01 | Fluvial | Replaced | Single `K` across resolutions replaced `--level-k-scale`; `StreamAreaRoot` lane width & east-lookup symmetry bug | `--level-k-scale` (removed), `StreamAreaRoot`, T25, T44 |
| E-FLUV-02 | Fluvial | Fixed | 1 m soil accelerated whole-step bedrock cut 4× (dt bias, T46); self-silt dams added 20% dt bias → `SiltDrop` | `--sediment-k-factor`, `SiltDrop` |
| E-FLUV-03 | Fluvial | Fixed | Booking S1 deposit separately from cut turned all rock to 4K sediment; conservative negative `D` dug 640 km holes | `ErosionSedDepositCS`, `TransportDist`, T11 |
| E-FLUV-04 | Fluvial | Measured | `fastscapelib` D8 vs. goSPL MFD (+69% MFD alone, +2.7% D8 parity) and border-flux effect (-260 m) | T10 |
| E-FLUV-05 | Fluvial | Replaced | One linear `K` could not fit both young ranges and flat land → steepness power 2 with `K` 4e-6 | `--stream-n`, `--base-k`, `NewtonStreamStep`, T48 |
| E-CREEP-01 | Hillslope | Fixed | Talus on total height sank bed 12 km; one-sided diffusivity broke mass; Roering Jacobian CFL; float32 ulp mass gain (+1.4e6 m³/step) | `ErosionDiffuseCS`, `AddUnbiased`, T12 |
| E-CREEP-02 | Hillslope | Fixed | Per-face soil limit carved 6.7 m grid crosses on cones → directional soil arrow; removed playa rule & border-wall leak (+7,938 km³) | `--soil-rate`, `ErosionCoastalCS`, T38, T41 |
| E-CREEP-03 | Fans/Ping | Fixed | Alluvial fans on sediment thickness pushed fill uphill (106–215 channel lakes); odd ping-pong dropped 8th talus pass | `ErosionCoastalCS`, `ErosionCopyScalarCS` |
| E-LITH-01 | Strata | Fixed | 270 m flat strata repeats carved contour rings; static-height strata ignored 10 km uplift; basalt wore like shale | `ErosionStrataCS`, `RockRise`, `FillAndLavaShare`, T31, T32, T39 |
| E-LITH-02 | Rock | Fixed | Plain `--rock-contrast` exponent raised coast +30%; `--cracks` 3 joints/m ref melted mountains (8.6 → 5.1 km) | `ContrastedStrength`, `--cracks`, T37, T40 |
| E-LITH-03 | Amplify | Fixed | `edot` Gabor folds disagreed across parent/patch and faded under basin fill; two-sign swells sank plains -700 m; +1 m coastal islets | `Amplify.slang`, `Coastal.slang`, T7, T34 |
| E-VOLC-01 | Volcanoes | Fixed | Ash cones (0.8 K) vanished in 1.5 My → andesite 0.4; anchor/lake controllers fought caldera subsidence (80 m steps) | `VolcanoController`, `LavaRockProps`, T33 |
| E-GLAC-01 | Glaciers | Fixed | Self-supporting ice grew 1.9 km walls at 16 °C; sub-ice river cut 860 m (T23); glacier dug 3 km (T24); missing `IceH` made lakes (T29) | `BareWater`, `IceFluxFrames`, T23, T24, T29, T42 |
| E-REB-01 | Rebound | Fixed | Zero `T_e` made 34 km peaks; full parent rebound doubled L0 lift (2,080 → 864 m gap); subsiding basins dug -7 km dry holes | `PlateSolver`, `PatchData::SedSupply`, T28 |
| E-PREC-01 | Precision | Fixed | Host/GPU flood eps diagonal mismatch, half-ulp lake rounding, SDF 1e20 noise, Catmull-Rom `inf` NaN, amplify cancellation | `ErosionFlood.hpp`, `ErosionEdt1DCS`, `StepState[1]` |
| E-DIAL-01 | Calibration | Measured | Coupled-dial sensitivity sweeps (`K`, `G`, `g = 0.47`, `dt` scaling) | `--base-k`, `--deposition-g`, `ErosionPlanet.hpp` |
| E-RANGE-01 | Rivers | Measured | A closed plateau at 7.7 km between two ranges gets a river valley out within 1 to 2 My, but 2 to 4 km of rock per My go, and coarse valleys from the planet survive it | `tools/wayout_runs.py`, `wayout_measure.py`, `wayout_pic.py` |

---

## Ocean and Lakes

### [E-OCEAN-01] Fixed Ocean Mask Replaced by Live Sea-Level Test (`Replaced` · 2026-12-19)
- **Symbols / Files:** `ErosionOceanUpdateCS`, `PrepareOceanFloor`, `--shelf-fill-m` (removed)
- **Problem:** A fixed ocean mask pinned at sea level prevented sea-level swings from moving coastlines and prevented offshore sediment deposition. Also, re-running `PrepareOceanFloor` with `shape_floor = true` on an all-ocean fine window had no coast to measure from and reset every cell to `-4500 m`.
- **Fix:** Switched to monotonic `OceanBase < CurrentSeaLevelM()`, disabled seafloor reshaping on fine levels, and removed `--shelf-fill-m`.

### [E-LAKE-01] Planchon-Darboux Start Surface & Removal of `--lake-fill` (`Fixed` · 2026-12-19 / 2026-12-20)
- **Symbols / Files:** `ErosionFillTileWarmCS`, `--lake-fill` (removed)
- **Bug 1:** Planchon-Darboux only lowers water; initializing `WaterH` at ground level never filled any pit, leaving 85% of land in closed hollows on `lateral_ab` OFF (and 6.9% ON, median 97 m, max 1006 m). Seeding with exact host Priority-Flood and raising by step uplift dropped lakes to `0.3%` OFF (max 23 m) and `0.5%` ON (max 190 m).
- **Bug 2:** `--lake-fill` fabricated 28% of L0 erosion volume from nothing; removed on 2026-12-20 in favor of S1 sediment deposition and S2 lake trapping.

### [E-LAKE-02] Hillside Sediment Tables & 2,700 km Single-Cell Towers (`Fixed` · 2026-12-20)
- **Symbols / Files:** `SedOutflowM3Yr`, `LakeState`
- **Trap 1:** Trapping sediment in *every* local pit filled hillside micro-pits flat into sediment tables (L1 slope mode dropped `24.5° → 5.5°`). Only marked S2 lake/closed-basin cells (states 1–3) or below-sea basins trap sediment.
- **Trap 2:** Allowing a single cell to retain all incoming sediment built towers up to `2,700 km` high where one cell captured a whole river. Cells now cap fill at lake surface / basin rim and pass the remainder out.

### [E-LAKE-03] Lake Causeways, Ruled Deltas, and Stranded Rivers (`Fixed` · 2026-12-20)
- **Symbols / Files:** `LakeRecv`, `LakeRouteCost`, `EpsFlood`
- **Bug 1:** Routing every lake cell to one D8 receiver built straight causeways across lakes; equal-cost MFD routing produced ruled 45° deltas. Fixed with MFD fan-out inside lakes (`LakeRecv = -2`) weighted by smooth fixed `LakeRouteCost` (1–4×).
- **Bug 2:** Computing each lake's water level independently let a downstream lake sit 1 float ulp higher, stranding rivers on land (`66,000 km²` in one cell). Fixed with one global eps flood from ocean and border (`EpsFlood`).
- **Bug 3 (T13):** First fill-spill-merge version summed only one branch of the flood tree as inflow (`-24%` error). Also, counting ice-covered cells as lake created 1–3 cell "lakes" up to 700 m deep on L1/L2.

### [E-LAKE-04] Coast Specks, Merge Cap, Update Cadence, and `--area-passes` (`Fixed` · 2026-12-20)
- **Symbols / Files:** `ErosionLakes.cpp`, `--area-passes`, tests T14–T21
- **Coast speck:** A subsiding coastal cell in a dry climate was classified as a closed basin (skipped by `ErosionOceanUpdateCS`) and sank alone to `-300 m`. Now any pool whose rim is below sea level opens to the ocean (T19).
- **Merge cap:** Old 256-round merge limit left pools unmerged; removed. Routes must also traverse saddles at exact water level, else half a lake had no path.
- **Update interval:** Between lake solves, multi-meter uplift tilted lakes and caused the strict-descent GPU guard to drop host receivers. Lakes with ≥ 90% flow through one outlet: `53–60%` (every 25 steps), `63–71%` (every 5), `92–95%` (every step).
- **Flow passes (`--area-passes`):** With per-step route switching, 64 passes missed a third of L2 water at site D (T21). Default raised to `256` (17 ms GPU/step on L0 vs. 6 ms at 64). Audit `per_step_max_raise_m` stayed 0.9–1.8 km worst-case on L0 across three runs.

### [E-LAKE-05] Closed-Basin Rim Pile-Up & Open-Lake Mud Leveling (`Fixed` · 2026-12-22)
- **Symbols / Files:** `SpreadBasinSediment`, `SpreadLakeMud`, `LakeFill`, T22
- **Closed basins:** Sediment trapped on the single water-loss cell piled up and raised the basin rim. `SpreadBasinSediment` now distributes it across the lowest floor cells via `LakeFill`.
- **Open lakes:** Fill-before-pass alone built flat causeways to water level beside 960 m deep subsiding pits. `SpreadLakeMud` (1/50 kyr ≈ 700 m²/yr, 8 shifted passes over 20 km squares; 1 strong pass left square grid imprints; `LakeMud = 5` silted the test lake shut) reduced L0-vs-312 m lake-floor RMS error from `177 m → 52 m`.

### [E-LAKE-06] Host Lake Solver Speedup (`Perf` · 2026-12-22)
- **Symbols / Files:** `ErosionLakes.cpp`, `ReferenceLakes.cpp`, `ErosionTimers.hpp`
- **Gain:** Reduced host lake solve on `cand1` 768×768 from `107 ms → 9.5 ms` via `FloatVector8` SIMD drains, pointer-jumping label compression (fixing mispredicted branches), early-exit saddle scans, upward drain-tree `CountPoolBelow`, slope-sweep `EpsFlood`, dependency-ordered `FillLakesInOrder` (~10 lakes left for flood), and persistently mapped cached transfers.
- **Tried, no gain:** Extra slope sweeps, a second sweep pass after large lakes fill, branchless queue loop, streaming stores (`memcpy` already hit PCIe limit; pointers only 16-byte aligned).

### [E-LAKE-07] Inherited Lakes: Draining Borders, Silt Holes, and Square Bays (`Fixed` · 2026-12-22 / 2026-12-23)
- **Symbols / Files:** `ErosionInheritedLakes.cpp`, `LakeBedController`, `AnchorController`, T30
- **Problem:** Without border water pinning, L0 kept only `12 km²` of a `34,000 km²` cross-border lake, breaking sediment trapping and flexural subsidence.
- **Trap 1 (Ground vs. rock target):** Targeting ground height in `LakeBedController` made new deltas push the bedrock down (838 m sediment vs. 536 m coarse, 1,200 m holes). Targeting bedrock yielded `525 m` sediment.
- **Trap 2 (Controller fight):** `AnchorController` fighting `LakeBedController` caused `148 m` RMS floor error (vs. `25 m`) and pitted lakes. Initially skipping any anchor block with *one* lake cell (before 2026-12-23) let coastal blocks sink into square bays ringed by runaway hills. Changing the threshold to $\ge 25\%$ lake resolved both.
- **Result (with `SpreadLakeMud`):** Same water level, 93% lake-cell overlap at L0 (81% and 86% on next two levels), sediment 658 vs. 664 m, volume 3,600 vs. 2,400 km³.

### [E-LAKE-08] Fine Levels Keep Lakes That Coarse Levels Drain (`Open` · 2026-12-28)
- **Symbols / Files:** `IsUnderLake`, `SetEdgeInflow`, `--dt-yr`, `tools/lake_cause.py`, `lake_steps.py`, `lake_window.py`, `lake_levels.py`, pictures `runs/lake_cause/lakes.png`
- **Seen:** 12 places of the order 8 family, 2 My. In 3 of them the 1.25 km level had a lake (21,273 km², 8,892 km², 29,680 km²) that the 5 km level did not have.
- **Cause 1, the length of the step:** a cell under a lake is not cut (`IsUnderLake`). At 1.25 km 60 to 75 % of the river cells (over 20,000 km²) count as lake, at 5 km 0 to 11 %; most of those ponds are under 3 m deep. A pond waits a step before the ground behind its dam is cut, so the cut goes up a river by cells per step, not by km per year. Lakes over 10 m deep at 1.25 km, by step (both levels):

  | Place | 15,000 yr | 7,500 yr | 3,750 yr |
  |---|---|---|---|
  | Long Coasts range2 | 44,219 km² | 809 | 641 |
  | Rifted Plateau range1 | 16,631 | 6,697 | 94 |
  | Inland Sea range2 | 67,789 | 65,308 | 288 |

- **The step changes more than lakes:** Long Coasts range2, mean rock worn in 2 My: 1,215 -> 1,827 m at 5 km, 697 -> 1,382 m at 1.25 km with steps a quarter as long.
- **Cause 2, the border:** in Long Coasts the lake crossed the border while the parent still had it. The open border cells stand at the parent's lake level, so 566,504 km² of water left at a place where the parent has a stream of 2,970 km². With the lake inside the window (`lake_window.py`, 250 km north) it stayed all the same (37,203 km²), so this alone is not the cause.
- **Not the cause (one switched off at a time):** folds, start relief, level bend, swells on plains. `--stream-passes=64` drained Long Coasts but not with the window moved, and not the other two. `--anchor-block` does nothing at the first level under a parent: that level has no anchor (`erosion_main.cpp`, `underPatch == 0`).
- **With short steps the two levels agree.** Mean rock worn, m, 5 km / 1.25 km (same window; two places, one run each):

  | Step, yr | Long Coasts range2 | Rifted Plateau range1 | Largest rivers of Long Coasts, 1.25 km above 5 km |
  |---|---|---|---|
  | 15,000 (today) | 1,215 / 697 | 161 / 247 | +839 m |
  | 3,750 | 1,827 / 1,382 | 201 / 310 | +716 |
  | 1,875 | 1,890 / 1,532 | 196 / 319 | +764 |
  | 940 | 1,907 / 1,916 | 192 / 319 | +181 |

  5 km settles at a quarter of the step. 1.25 km settles at a quarter on the lowland and needs about a sixteenth in the fast range. So the law is sound and the step is too long for small cells.
- **Open:** the strait of Inland Sea is sea at 5 km and lake or plain at 1.25 km. K was fitted at 15,000 yr steps, so a fix changes how fast all levels wear.
- **Parked by the author (2026-12-28), tectonics first. Next (needs a build):** do not shield ponds on rivers. Physical test: standing water shields the bed where the lake is deeper than the river itself.

---

## Cascade, Borders, Anchoring, Rain, and Grid Alignment

### [E-CASC-01] Soft 125 m Slopes & `SeaLevelTempC = 0` Ice Bug (`Fixed` · 2026-12-19 / 2026-12-20)
- **Symbols / Files:** `erosion_main.cpp`, `ErosionCascadeGpu.cpp`, `--fine-time-scale` (removed)
- **Ice bug (2026-12-19):** Fine levels did not copy `SeaLevelTempC` (defaulted to `0 °C`), covering 81–99% of fine windows in ice down to 250 m elevation.
- **Soft slopes (2026-12-20):** L2 (125 m) slope p50/p90 was only `6.8° / 16°` (glaciers off) due to four causes: (1) rerunning full uplift history from coarse end state overwrote coarse valleys → replaced `--fine-time-scale` with cascade time rule; (2) `D (dx/dx0)^2` still smoothed ~2 cells everywhere and L0 `D = 3` held L0 p50 at `4.8°` → `FineDiffusivity = 0.01`, L0 `D = 0.3` (p50 → `12°`); (3) cubic B-spline bedrock upsample lost ~25% of 2–4 cell relief → Catmull-Rom for bedrock; (4) area-only channel head ignored slope → `A S^2` + `A` ramp (L2 p50 `34° → 25°` with smooth uplands). Combined result: L2 p50/p90 `32° / 50°`, `5.8×` 250–500 m relief (L2 median dropped `2.7 → 2.1 km`).
- **Open drift:** Without anchoring, `cand1` block means rose `+373 m` (L1) and `+366 m` (L2) because channel-head coverage drops `94% → 16% → 7%` across levels.

### [E-CASC-02] Border Damming, Bedrock Floor Lift, False Rivers, and Inlet Bypass (`Fixed` · 2026-12-20)
- **Symbols / Files:** `BuildEdgeHistory`, `BuildEdgeInflow`, `UpsampleCascadeLevel`, `k_BorderWallM`, T16–T18
- **Held border:** A static border stood 1.2–2 km too high along L1 scarps, damming lakes over `76%` of a patch (dropped to `7%` with moving `BuildEdgeHistory`).
- **Bedrock floor bug:** Flooring bedrock (instead of surface height) at `0.5 m` in `UpsampleCascadeLevel` lifted deep basin fills by `+2.4 km` average on an L2 patch.
- **False border river:** Summing full drainage area of every higher exterior cell double-counted rivers running parallel to borders (`71,500 km²` entered at site D vs. `~20,000 km²` actual). Replaced by coarse MFD flux crossing the boundary.
- **Inlet bypass:** Without `k_BorderWallM` walls on non-outlet borders, a `70,000 km²` river entering at the lowest border point at site A exited immediately through its own inlet.

### [E-CASC-03] Block-Anchor Valley Damming, Square Lakes, Silt Sink, and Plain Lumps (`Fixed` · 2026-12-20 / 2026-12-25)
- **Symbols / Files:** `AnchorController`, `AnchorWeight`, `SiltDoesNotPushTheRockDown`
- **Drift without anchor:** `+343 m` (L1) / `+304 m` (L2) on `fill_cal25_frt12`; clamping heights made flat plateaus.
- **Uniform weight:** Moving valley floors dammed valleys into lakes up to `650 m` deep on L1.
- **Per-block weights / uncapped cell rate:** Discontinuous block weights printed flat rectangles and square lakes into terrain; high-weight cells (~10×) dropped bedrock `2 km` in 30 steps. Fixed by interpolating block low/span/scale bilinearly and clamping ±2 mm/yr per cell.
- **Ground target (2026-12-25):** Counting silt in the anchor mean pushed rock down under filling basins (`coast`: `2,153` spurious lake cells vs. `128` unanchored). Targeting bedrock fixed it.
- **Plain lumps:** Under 300 m relief (site N, 156 m cells), weighting high bumps concentrated all correction on tiny mounds, forming lumps with square pits between them. Fixed by fading weight to uniform `1` below 300 m relief.

### [E-CASC-04] Frozen Parent Rain & Double-Counted Orography (`Fixed` · 2026-12-22)
- **Symbols / Files:** `BuildRainHistory`, `ParentM`, `ErosionOrographicTransferCS`, T26
- **Bug 1:** Fine levels froze parent start rain; at site C parent rain rose `0.31 → 0.58` as the scarp eroded, starving the fine scarp.
- **Bug 2:** Running full orographic transfer on fine levels counted parent-scale mountains twice (correlation with parent rain `0.48` → `0.97` after subtracting 1-parent-cell blur `ParentM`).

### [E-CASC-05] Ruled 45° Rivers & Parent Start-Relief Trap (`Fixed` · 2026-12-23)
- **Symbols / Files:** `--level-bend`, `--start-relief-m`, `StrataBend`, `grid_dir.py`, T35
- **Finding:** D8/MFD routing followed tilted planes within `3°`, yet `85%` (312 m) and `94%` (156 m) of straight river segments in the dead belt lay directly atop straight parent-cell segments (chance = 25%). `--level-bend` + `--start-relief-m` broke grid lock (bent flanks also increased T33 cone erosion by 14%).
- **Trap:** Adding `--start-relief-m` to the 5 km parent drained a wide 13 m deep lake so the patch had nothing to inherit. Keep it off on the parent.

---

## Fluvial Incision, Sediment, and Hillslope Conservation

### [E-FLUV-01] Single `K` Across Resolutions & `StreamAreaRoot` Fixes (`Replaced` · 2026-12-22 / 2026-12-25)
- **Symbols / Files:** `--level-k-scale` (removed), `StreamAreaRoot`, `--headwater-m`, T25, T44
- **Old fault:** Per-level `K` multipliers were curve-fit to one rock/uplift case and hid two law bugs (S1 double-booking + sub-cell headwater crossing). T25 scarp retreat (1250 m vs. 312 m) improved from `3.0× / 2.6×` faster on coarse cells to `1.26× / 1.26×`; steady block-uplift coarse mean went from `-55%..-74%` too low to `+11%..+24%`.
- **2026-12-25 fixes:** (1) Scaling lane width up to cell size still made coarse cells cut `1.4–1.5×` faster (hidden by the old 4K-soil bug); fixed to constant `--headwater-m`. (2) In hollows with no lower neighbor, checking east neighbors broke rotational symmetry (T44); hollows now classify as rivers.
- **Unresolved long-wear limit:** Over tens of km of plateau retreat, 5000 / 2500 / 1250 / 625 / 312 m cells retreat `80 / 75 / 66 / 50 / 35 km` (main channels match; interfluves lag because valley spacing scales with 2 cells; ruled out plateau roughness, MFD split, channel head, sediment, and `dt`).

### [E-FLUV-02] Soil 4K Bedrock Leak & Self-Silt Damming (`Fixed` · 2026-12-25)
- **Symbols / Files:** `--sediment-k-factor`, `SiltDrop`, T46
- **Bug 1 (T46):** Before 2026-12-25, 1 m of creep-delivered soil accelerated the *entire* step's cut by `4×` (bedrock included), dropping land ~1/3 too low and creating `dt` dependence. Fixed with two-height soil/rock solve.
- **Bug 2 (`SiltDrop`):** Multi-meter silt deposition in one step created temporary lake hollows that blocked river incision for the full step, giving `20%` height drift between `dt = 15 kyr` and `5 kyr` at `K = 1.4e-5` (reduced to `2%`).

### [E-FLUV-03] S1 Separate Cut/Deposit Booking & Negative-`D` Hole (`Fixed` · 2026-12-20 / 2026-12-22)
- **Symbols / Files:** `ErosionSedDepositCS`, `ErosionSedFluxJacobiTileCS`, `TransportDist`, T11
- **Trap 1 (2026-12-20):** Computing `D a = Qs_in + E a - Qs_out` conservatively from lagged Jacobi `Qs_out` went negative on route switches and dug `640 km` deep holes on `cand1`. Switched to non-negative `D` formula; convergence check (`TransportDist`, 8 passes on `cand1`): `0.04%` (L0), `0.09%` (L1), `0.001%` (L2) flux residual (worst 1%: `0.4%`, `3%`, `0.02%`); cost `1.76 → 2.10 ms/step`.
- **Trap 2 (2026-12-22):** Booking full bedrock cut and full deposit separately converted bedrock into loose `4K` sediment every step, erasing rock-strength contrast. Offsetting same-step cut first restored bare-rock $k_{sn} = (1 + G) U / K$ (T11).

### [E-FLUV-04] `fastscapelib` Solver Parity Check (`Measured` · 2026-12-20)
- **Symbols / Files:** Test T10
- **Finding:** `fastscapelib` uses $(A w)^m$ per receiver whereas we use goSPL $A^m w$ (grid-split invariant); they agree under D8. Using zero-flux borders on both (fixed borders in `fastscapelib` cost ~260 m mean height), D8 run C matched within `+2.7%` (MFD alone differed `+69%`).

### [E-FLUV-05] Steepness Power `--stream-n` (`Replaced` · 2026-12-27)
- **Symbols / Files:** `--stream-n`, `--base-k`, `--fine-response-times`, `NewtonStreamStep`, T25, T48
- **Problem:** `K` 1.4e-5 with the linear law was set by eye on young ranges. It took 119 to 699 m/My off ice-free land at 16 places, while the planet itself wears the same land by 3 to 40 m/My.
- **Sweep:** Eight parents without ice, first My (wear), and a range 160 km wide in balance with its uplift (middle rock, no ice, no rebound; peaks = 99.5th percentile):

  | n, `K` | Mean wear | Median cell | Peaks at 1 mm/yr | Peaks at 3 mm/yr |
  |---|---|---|---|---|
  | 1, 1.4e-5 | 499 m | 212 m | 2.6 km | 7.3 km |
  | 2, 8.8e-6 | 445 m | 107 m | 3.4 km | 5.5 km |
  | **2, 4e-6 (chosen)** | 284 m | 21 m | 4.7 km | 8.2 km |
  | 2, 2e-6 | 186 m | 6 m | 6.4 km | 11.5 km |
  | 2.5, 3e-6 | 282 m | 15 m | 4.8 km | 7.2 km |

- **What remains:** the retreat of the steep edges of plateaus. The target of 10 to 100 m/My for flat land and the power near 2 are from memory of field studies, with no source checked.
- **Evidence (T48):** four times the uplift gives a river twice as steep. A wall wears back the same way with steps of 1, 5, and 20 ky (`0.97` and `0.93`). T25 holds with n = 2 (`1.12` and `1.10`).
- **Follow-on:** `--fine-response-times` went from `9` to `2.6`, so finer levels cover the same years. The old limit of `8` for 6-level tile trees no longer applies.

### [E-CREEP-01] Talus Bed-Sink, Face Diffusivity, Roering CFL, and Float32 Rounding Bias (`Fixed` · 2026-12-20)
- **Symbols / Files:** `ErosionDiffuseCS`, `AddUnbiased`, T12
- **Talus:** Using total height instead of bedrock step detached bedrock beneath steep sediment piles (bed sank up to `12 km`, sediment reached `13 km`).
- **Diffusion conservation:** Using cell-own `D_i` instead of face average `0.5(D_i + D_j)` created/destroyed `(D_i - D_j)(h_j - h_i)` at lithology contacts. Fixed (`-0.01%` volume change over 500 diffusion+talus steps, ocean losses only).
- **Roering CFL:** Explicit stability follows flux Jacobian $D(1+r^2)/(1-r^2)^2$ (`200×` at $r=0.95$), not $D/(1-r^2)$ (verified vs. exact 1D profile in T12).
- **Rounding bias:** Sub-ulp creep losses on tall bedrock rounded to zero while matching gains landed in thin neighbor sediment (`+1.4e6 m³/step` at 156.25 m, `D = 1`, `499` ledger breaks; reproduced in float32 numpy). Fixed with `AddUnbiased` stochastic rounding below 64 ulps; hash must mix substep and delta (hashing cell values alone stuck on one draw and kept bias). Result: `0` breaks on `cand1` at `D = 0.002, 0.25, 1` (`+1.3e4 m³/step` at L2 `D = 1`; site C high ground can still show `1–24` tiny `1e-5` breaks, ~1–3 cm total).

### [E-CREEP-02] Directional Soil Arrow, Playa Removal, and Border Mass Leak (`Fixed` · 2026-12-20 to 2026-12-25)
- **Symbols / Files:** `--soil-rate`, `ErosionDiffuseCS`, `ErosionCoastalCS`, T38, T41
- **Soil limit (2026-12-25):** Applying the soil cap per face without direction carved `6.7 m` grooves along grid axes on a round cone (and zero on diagonals), creating grid-aligned cliffs at ≤ 80 m cells (T41). Fixed by capping one downhill vector at 1/4 cell soil per substep. Before `--soil-rate` (2026-12-24), bare-rock creep rounded every wall (only 1% of granite > 45° at 156 m in `base`).
- **Playa rule removed:** Previously injected up to `0.35 m/step` sediment from nowhere.
- **Border leak (2026-12-20):** Fixed patch borders fed `+7,938 km³` of diffusive mass into `cand1` L0 interior; switched to zero-flux borders.

### [E-CREEP-03] Alluvial Fan Uphill Transport & Odd Ping-Pong Drop (`Fixed` · 2026-12-20 / 2026-12-21)
- **Symbols / Files:** `ErosionCoastalCS`, `ErosionCopyScalarCS`
- **Fans (2026-12-21):** Diffusing along sediment thickness pushed thick valley fill uphill onto thin banks, causing most thin channel lakes on L0 (`106–215` → `6–11` after switching to surface height).
- **Ping-pong (2026-12-20):** Odd ping-pong pass counts (e.g. 8 talus passes) left results in scratch until `ErosionCopyScalarCS` copied back at step end.

---

## Lithology, Amplify, Volcanoes, Glaciers, and Rebound

### [E-LITH-01] Strata Contour Benches, Moving Strata, and 3-Part Cover (`Fixed` · 2026-12-19 to 2026-12-24)
- **Symbols / Files:** `ErosionStrataCS`, `RockRise`, `FillAndLavaShare`, T31, T32, T39
- **Benches (2026-12-19):** Flat 270 m sequence repeats carved identical contour rings solely from `K` contrast; fixed via per-repeat hashed contrast, world-noise depth jitter, and 5-sample footprint averaging. Also fixed strata talus/scree ignoring `--talus-deg` / `--scree-deg` (hardcoded 40°/35°, 2026-12-20).
- **Static height (2026-12-22):** Indexing strata by elevation above sea let ranges rise > 10 km through stationary layers; switched to `bedrock - RockRise`. Removed double-counting of rock strength in `KMult`.
- **Cover types (2026-12-24):** Without `cover_fill_m.npy` and `cover_lava_m.npy`, 1.9 km of flood basalt at site `old` wore away like shale.

### [E-LITH-02] `--rock-contrast` Pivot & `--cracks` Reference (`Fixed` · 2026-12-22 / 2026-12-25)
- **Symbols / Files:** `ContrastedStrength`, `--rock-contrast`, `--cracks`, T37, T40
- **Contrast pivot:** Raising rock strength to a plain exponent hardened all land (+30% coast mean height from `1 → 2.3`). Pivoting around `0.5` (matching test-site geometric mean `0.47–0.55`) kept mean height steady (-5% to -13% from `1 → 2.1`). Above `1.8`, isolated 5 km granite peaks exceed `14 km`.
- **Cracks reference:** First version set `3 joints/m` as normal, making belts wear `2.9×` faster (`base` dropped `8.6 → 5.1 km`, `coast` lost 1/3 of its land). Reference raised to `10 joints/m` so cracks only harden massive basement.

### [E-LITH-03] `Amplify.slang` Folds/Swells & Coastal Wave Base (`Fixed` · 2026-12-23)
- **Symbols / Files:** `Amplify.slang`, `Coastal.slang`, T7, T34
- **Folds:** Old Gabor fold waves scaled by patch-local `edot` percentiles disagreed between parent and patch, could not distinguish compression from extension, and faded out under basin fill (leaving the squeezed test coast on 2–4 km fill completely unfoldable). Replaced with `fold_growth_m_per_yr.npy`; at the test coast, mean ridge relief across 4 ridges grew `83 / 112 / 146 / 160 / 190 m` at `--fold-growth` `0 / 0.3 / 0.6 / 0.8 / 1.0`.
- **Swells:** Two-sign plains swells sank plains up to `-700 m` and drowned coasts; restricted to positive rises only.
- **Wave base:** Cutting only to `+1 m` left flat remnant islets; lowered wave base to `-5 m`.

### [E-VOLC-01] Volcano Strength & Caldera Controller Fight (`Fixed` · 2026-12-23)
- **Symbols / Files:** `VolcanoController`, `LavaRockProps`, T33
- **Strength:** Ash/rubble `K = 0.8` erased stratovolcano cones within 1.5 My after eruptions ended; switched to andesite `0.4`.
- **Caldera fight:** `AnchorController` and `LakeBedController` mistook caldera subsidence for drift and pushed back inside their block masks, creating straight `80 m` steps across caldera floors. Fixed by feeding upcoming lava/subsidence into both controllers.

### [E-GLAC-01] Self-Supporting Ice, Sub-Ice Incision, Overdeepening, and Missing `IceH` (`Fixed` · 2026-12-20 to 2026-12-25)
- **Symbols / Files:** `BareWater`, `IceFluxFrames`, `LevelStart::IceH`, T23, T24, T29, T42
- **Sub-ice rivers (T23):** Stream power routed on the ice surface refilled every cut with ice, excavating valleys `860 m` below their outlets. Capped incision at lowest downstream ground.
- **Overdeepening (T24):** Without an adverse-bed slope cap (and with bumpy dynamic ice surface slopes), glaciers dug valleys `3 km` down to sea level and `2 km` pits behind fixed borders. Capped via fixed `0.012` reference slope (fade `14–20 m/km`).
- **Self-supporting ice (2026-12-25, T42):** Filling basins from the ice-included surface prevented ice from ever thinning (98% of icy cells set by fill, not flux; on a 6-level 6.9 My `coast` tree, half the tile sat under `1.9 km` sheer ice walls at `16 °C`). Switching basin fill to ice-free `BareWater` cut `coast` ice from `1992 m → 61 m` median (`942 m` max in troughs).
- **Missing fine `IceH` (2026-12-22, T29):** Starting upsampled levels without parent ice flooded bare glacier troughs into lakes (site C 156 m: `6.0 → 1.75 km³`, vs. `0.03` at 312 m). Added `LevelStart::IceH` and cross-border `IceInflow` (2026-12-25).

### [E-REB-01] Rebound Peak Runaway, Parent Double-Lift, and Subsiding Dry Holes (`Fixed` · 2026-12-20 / 2026-12-22)
- **Symbols / Files:** `PlateSolver`, `PatchData::SedSupply`, T28
- **Local Airy (`T_e = 0`):** Uncoupled cell-by-cell rebound drove peak runaway to `34 km`; spectral 40 km elastic plate keeps features < ~200 km flexurally supported. Rebound amplification for sustained uplift is $1 / (1 - 0.85 r)$ (`1.7×` at 0.5, `3.1×` at 0.8, `6.6×` at 1.0).
- **Parent rebound borrow:** Applying the parent's full rebound lifted L0 for rock L0 never eroded, leaving a `2,080 m` high-ground gap (reduced to `864 m` by rebounding only the erosion difference; `447 m` with rebound off).
- **Subsiding basins (`cand1` NE basin, 2026-12-20):** Passing L0 basement subsidence (`-0.61 mm/yr`) without L0 basin fill dug a dry `-2.2 km` median / `-7 km` max hole (from `+2.3 km` start). Adding `SedSupply` kept the NE basin at `2.0 km` on `3.6 km` sediment (land < -100 m dropped `78,632 → 299` cells).

### [E-PREC-01] Host and Shader Precision Audit (Batches A & B) (`Fixed` · 2026-12-20)
- **Symbols / Files:** `ErosionFlood.hpp`, `ErosionEdt1DCS`, `StepState[1]`, `Amplify.slang`
- **Fixes:** Unified CPU/GPU diagonal Priority-Flood step ($\varepsilon\sqrt{2}$ in `float` so host fill never starts below GPU Planchon-Darboux); computed `LakeWater` routing flood in `float` on GPU ground order (`bed+sed+ice`) with `DxM^2` in double; fixed double-precision SDF (`+inf` excluded from envelope instead of `1e20` noise, half-cell coast offset, GPU `1e6` cap to prevent Catmull-Rom `inf` NaN); unified sea level in `StepState[1]`; relative-to-center variance in Amplify roughness to avoid float cancellation; per-axis orographic spacing when resampled.

### [E-RANGE-01] A Way Out of a Closed Plateau (`Measured` · 2026-12-28)
- **Question (the author):** does the erosion cut a path out of the altiplano of planet 804129517 (25.8 N 137.1 E, 425 My), or must the planet do it?
- **Setup:** 5 km parent alone, today's program and river law (`K` 4e-6, power 2), 24.8 °C at the sea; cuts of 2026-12-25, converted by `tools/cut_convert.py` (rock per terrane, no layered fill). Uplift there is about 0. Also the 1.25 km patch alone, 2 My.
- **Start:** closed basin 612 m deep, floor 7.3 km, lowest pass 7.9 km in the north-west.

  | Run | Floor of the basin, km | Mean of the ground that started over 6 km (7.72) | Rock worn, km per My |
  |---|---|---|---|
  | 1 My, no ice / ice | 3.9 / 2.1 | 6.9 / 6.8 | 2.2 / 3.8 |
  | 2 My, no ice / ice | 3.8 / 1.9 | 6.3 / 6.0 | 2.9 / 3.7 |
  | 2 My, 1.25 km cells, no ice / ice | 3.8 / 5.3 (pass 6.3) | 6.7 / 6.9 | - |
  | 5 My, no ice / ice | 2.9 / 1.5 | 4.7 / 4.5 | 2.8 / 3.0 |
  | 10 My, no ice | 1.7 | 3.8 | 2.0 |

- **Answer:** yes, by the same north-west corner, at 5 km and at 1.25 km cells. The river there drains 22,000 to 76,000 km².
- **Full chain (5 km, 1.25 km for 2 My each, 312 m) on three starts (`tools/chain_make.py`, `chain_runs.py`, `chain_measure.py`, picture `runs/chain/usual.png`):** plain slab; slab after 10 My of the planet's river wear (0.25); the same with coarse planet valleys (trial). Rock worn at the 1.25 km level 4.4 / 4.6 / 5.0 km, so a worn start does NOT make the erosion calmer. The planet's valley stays broader with side valleys, also at today's speed, and stands out more the slower the erosion is.
- **Slower erosion (`tools/chain_sweep.py`):** `K` 1e-6 wears 1.5 to 1.9 km in 2 My, 4e-7 0.6 to 0.8. Channels that need 25 km² in place of 1: no change. In the river law, a tenth of `K` is a tenth of the time.
- **Trap, my error:** the first pictures of these runs (`way.png`, `sweep.png` before 12:27) gave `ba_sheet.shade` the cell size in km, not m. Slopes were 1000 times too steep, and the land looked like fractal noise. The noise was the drawing. Use `tools/usual_sheet.py`.
- **Do not just lower `K`:** ranges in balance with their uplift would stand about 3 times as steep (E-FLUV-05).
- **Open:** the plateau is gone in 5 My. The planet hands over a smooth slab without valleys, and all of it is out of balance with the rivers at once. Fast wear of such ground was seen before (S4). River wear in the planet makes such slabs lower.

---

### [E-DIAL-01] Coupled-Dial & Gravity Calibration Measurements (`Measured` · 2026-12-24 / 2026-12-25)
- **Symbols / Files:** `--base-k`, `--deposition-g`, `ErosionPlanet.hpp`
- **256×256 no-ice sweeps (2026-12-25):** Halving `K` alone raised mean height `+91%`; doubling `K` lowered it `-45%`; halving `K`, uplift, creep, and soil rate for `2×` time stayed within `0.4%`. `K = 1.4e-5 / G = 1`, `7e-6 / G = 0`, and `2.1e-5 / G = 2` agreed within `6%` at 3 My and `10%` at 24 My. Default `--base-k` was raised from `7e-6` to `1.4e-5` on 2026-12-25 to match earlier visual heights after fixing the 4K-soil and self-silt bugs.
- **Gravity scaling (2026-12-24):** At `0.47 g`, test range averaged `2.3 km` (high ground `5.3 km`) vs. `2.1 km` (`4.3 km`) with unscaled Earth rivers.
- **Step-rate scaling:** Lateral bank cut and glacial till (previously tuned per step at `dt = 15 kyr`) now scale with `DtYr / k_RefDtYr`.
