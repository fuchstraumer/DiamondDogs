# PlanetGen Continuum — Engineering History, Traps, and Sweeps

Topic-indexed log of rejected designs, parameter sweeps, bug post-mortems, and GPU profiling benchmarks for `PlanetContinuumSphere`. Read the **Quick Index** first, then jump to specific `[C-...]` entries rather than scanning the whole file.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| C-RHEO-01 | Rheology | Replaced | `th^3` bending stiffness stretched margins into thin ribbons → linear `th` | `PrepCellsCS` |
| C-RHEO-02 | Rheology | Fixed | Brittle crust masking broke margins into un-dampable 1-cell lace (o8 stall 147 My) → `LMIN^2` floor drop | `PrepCellsCS`, `RuptureSinkCS`, `k_RuptureStretchFactor` |
| C-RHEO-03 | Damage | Fixed | Strain-rate invariant source caused compressive plateau banding → divergence-only `div(v)` | `UpdateEdotCS`, `PostSolveStrainCS` |
| C-RHEO-04 | Damage | Tuned | Non-monotonic `--rift-onset` (`D_w`) sweep (0.5 / 0.15 / 0.05) on seed 6 | `--rift-onset`, `m1_damage_proto.py` |
| C-RHEO-05 | Lower crust | Replaced | Channel flow that never cooled spread every range into a broad dome → flow freezes with `Sphere.CrustHeat` | `ChannelFluxCS`, `UpdateEdotCS`, C15, C16 |
| C-RHEO-06 | Damage | Fixed | Damage was blurred over 200 km, so a tear softened fresh crust ahead of it, walked inland and left wide sheets with trails (plowing plates) → a cell is softened by its own opening alone | `SmoothEdotCS`, `k_StrainBlurKm`, C36 |
| C-MANTLE-01 | Mantle | Replaced | Old crust-only pulsed plume law and supercontinent schedules removed | `MantleDepositCS`, `MantleSchedule.cpp`, `g2_earth` |
| C-MANTLE-02 | Mantle | Fixed | Sources fading past run end stayed fully on, doubling drive in final 25–135 My | `BuildConvectionCells`, `MantleSchedule.cpp` |
| C-MANTLE-03 | Mantle | Measured | Segmented drive arcs (15°) vs. straight arcs on o8 `s41`; breakup still oval | `SegmentDriveArcs`, `--drive-segment-deg` |
| C-MANTLE-04 | Mantle | Tuned | Lobate LIPs and large hotspot island pulses (62 → 1370 island cells) | `BuildLobateLipFootprint`, `--eruption-ocean-share` |
| C-MANTLE-05 | Rifts | Fixed | Heat-driven rifts stacked 1800 km swell to +2.2 km raised floors → divide swell by segment count | `SphereRifts.cpp`, `Sphere.MantleSources` |
| C-MANTLE-06 | Drive | Rejected | Flank-pull downwellings merged continents into one blob (CFL 87, no rift) | `MantleDriveCS`, basal drag |
| C-MANTLE-07 | Trait | Tuned | Voronoi per-edge belts (70% share) vs. all-edge "cubes in a bowl" and removed seeds | `--voronoi-belt-share`, `SphereContinents.cpp` |
| C-MANTLE-08 | Mantle | Replaced | One lava height limit made flat blocks with walls → limit from rock strength and gravity, falling to the footprint edge; frequency dial | `k_LavaStrengthPa`, `--hotspot-frequency`, C17 |
| C-MANTLE-09 | Rock | Added | One density and one flow viscosity for all crust → basaltic share per craton from the seed sets height, spreading and flow | `Sphere.Mafic`, `--province-spread`, `--rock-density-contrast`, `--rock-flow-contrast`, C18 |
| C-MANTLE-10 | Mantle | Replaced | Flood basalts were ovals of one size on flat land → six flows from cracks along weak crust, many sizes | `SphereLava.cpp`, `FloodLavaTest` |
| C-MANTLE-11 | Rifts | Default 1 | Rift ends open slower than the middle, so seas are ovals → two stiff plates about one pole; better at two sites, worse at one | `--rift-plates`, `SpeedOfPlates` |
| C-MANTLE-12 | Rifts | Default 0.25 | Rifts started in stiff crust and stayed 1,000 km stubs → heat is weighed against stiffness; 18 of 19 rifts open, was 12 of 19 | `--rift-weak-start`, `MeanLandStiffness` |
| C-MANTLE-13 | Rifts | Default 0.9 | A weak crack along a new rift: hardly changes the coast; strings stay | `--rift-crack`, `CrackAt` |
| C-MANTLE-14 | Trait | Trial, off | Weak belts are soft from end to end → welded gaps along them; alone no change beyond chance, with wandering and uneven belts a few more separate ridges | `--voronoi-belt-gaps`, `FindBeltStrength`, `BeltGapTest` |
| C-MANTLE-15 | Drive | Measured | Our surface moves at a third of the speed of Earth's plates, in smaller patterns with less sideways motion; more speed alone gives three times too much high land, an uneven drive gives more and shorter pieces | `--drive-speed`, `--drive-strength-jitter`, `--drive-segment-deg`, `--drive-wave-my` |
| C-MANTLE-16 | Drive | Tuned, rejected, off | A continent takes part of the drive as one stiff plate, so that a fast mantle carries and does not crush it; stiffer crust does the same with settings of today | `--plate-drift`, `SpherePlateDrift.cpp`, `--argand`, `--trait-span`, `PlateDriftTest` |
| C-MANTLE-17 | Controls | Added | Sixty-eight settings → five controls (Land, Relief, Patchwork, Volcanoes, Dryness) round the earthlike recipe; Relief is river wear alone; the number of lava floods deals a new map, so Volcanoes sets their size | `SphereControls.cpp`, `Controls`, `--river-wear`, `--lip-scale`, `ControlsTests` |
| C-ROCK-01 | Rock | Trial, off | Granite makes its own heat → thick granitic crust stays warm and its highlands get smoother | `--rock-heat-contrast`, `UpdateEdotCS`, C15 |
| C-ROCK-02 | Rock | Trial, off | Deep basalt turns heavy: weight alone gave 426 km of crust, so the root breaks off and sinks; lava mountains shrink | `--deep-basalt-contrast`, `ForearcSinkCS`, C18, C19 |
| C-ROCK-03 | Rock | Fixed | Sediment took the rock under it, so basins on basalt turned into heavy plugs 360 to 2,300 km thick at orders 8 and 9 → sediment is like the rock under it, at most average | `DenudeDepositCS`, `ForearcSinkCS`, C20 |
| C-SURF-01 | Denudation | Replaced | Flat height-based `--denude-tau-my` wear and deep-sea fill (+0.65 km sea rise) → relief wear + 50/20/30 split | `WearStepCS`, `DenudeSinkCS`, `--wear`, `--argand` |
| C-SURF-02 | Denudation | Fixed | Margin deposit locked 12.3% of crust to sea level (speckle) → room-weighted shelf target | `DenudeDepositCS`, `--denude-shelf-km` |
| C-SURF-03 | Denudation | Fixed | Deposit filled inland foreland basins into flat lakes (11.4% → 4.5%) → ocean-neighbor gate + live sea + floor | `DenudeDepositCS`, `Sphere.SeaState`, `--denude-floor-km` |
| C-SURF-04 | Basins | Measured | Partial basin infill A/B table (o8 `s41` 390 My) and metamorphic relabel removal | `BasinFill`, `Sphere.BasinTarget` |
| C-SURF-05 | Sea Level | Replaced | Three superseded sea-level laws before exact constant water volume; 60 My seafloor init | `SolveSeaLevelForWaterVolume` |
| C-SURF-06 | Timeline | Fixed | 1 My `SlowProcesses` cadence left fill knobs on moving crust (3.5 → 0.07/Mkm² at 0.2 My); decoupled `SavedFrame` | `Timeline.hpp`, `k_SurfaceUpdateMy`, C10 |
| C-SURF-07 | Denudation | Measured | River law with steepness power 2 asks for about half of the `0.85/My` wear factor | `WearStepCS`, `--wear` |
| C-SURF-08 | Denudation | Default 0.25 | Flat old plateaus never wore down → ground wears with its height above its river: old high ground falls by 73 to 94 % on four planets at 0.5, ranges get narrower, but land shrinks | `--river-wear`, `SolveRivers`, `WearStepCS` |
| C-SURF-09 | Basins | Replaced | Two floods with `std::priority_queue` (about 100 ms at o8) → one flood with sorted land and a bit per cell, SIMD loops round it (13 ms), same bits | `FloodLand`, `LandFlood`, `SolveDepressions` |
| C-SURF-10 | Rivers | Default 0.25 | No river cut its own bed, so high basins had no way out → large rivers cut valleys, eight ways to flow, rivers wander; basins drain, branching valleys at order 7 | `--river-valleys`, `ValleyCutKmPerMy`, `SeenSteepness`, `FlowWays`, `CellRing` |
| C-SURF-11 | Shelves | Measured | Shelves off quiet coasts are as wide as on Earth, off active coasts about twice as wide; the crust lost at the trench is not the lever, margin mud makes a third of the drowned crust | `k_DenudeMarginShare`, `k_ArcReturnRatio`, `ForearcSinkCS` |
| C-SURF-12 | Waves | Trial, off | Dead arcs and narrow land persisted 0.2 km above the sea → waves cut coasts to 0.15 km below it, faster in weak rock | `--wave-wear`, `--wave-rock`, `SphereWaves.cpp`, C23, C24 |
| C-SURF-13 | Mud | Fixed | Beside a low sea there was no room for mud, so all worn rock left the crust → it settles on the thin crust at the foot of the coast; a planet with 0.45 oceans loses 17 % of its crust, was 27 | `DenudeFootRoom`, `WearStepCS`, `DenudeDepositCS`, C28 |
| C-SURF-14 | Rain | In the earthlike recipe | Nearly dry planets got full rain and lost their continents → wear by water goes with the share of the planet under water; a coarse climate can replace the one number | `--rain-from-sea`, `SphereRain.cpp`, `RainField`, `k_RainOrder`, C29 |
| C-SURF-15 | Denudation | Fixed | 0 / 0 in the rock mix of dry sea floor without crust → no crust, no mix | `DenudeSinkCS`, `DenudeDepositCS`, C33 |
| C-SURF-16 | Mud | Fixed | Mud of the whole planet settled on every drowned edge, 7.7 km of it on plateaus far out at sea, and made hotspot tracks into thick worms → each piece of crust keeps its own mud | `SphereMud.cpp`, `Sphere.MudShare`, `DenudeDepositCS`, C34 |
| C-SURF-17 | Trenches | Fixed | Dotted pits on shelves: a flag of 1 on land was read as 1 km of trench when the land thinned, and a trench needed no sea floor → negative flag, and only thin crust bends down | `k_ForearcFlag`, `IsForearc`, `OceanStepCS`, C35 |
| C-ARC-01 | Volcanoes | Trial, off | Arcs were smooth 155 km ridges and hotspots wide blobs → persistent volcano list, 85% of arc lava in volcanoes, shield-shaped islands | `--arc-groups`, `--hotspot-groups`, `SphereVolcanoes.cpp`, C21 |
| C-ARC-02 | Volcanoes | Fixed | Every hotspot also erupted at its antipode, doubling hotspot lava | `IslandShapeU`, `MantleDepositCS`, C22 |
| C-MARK-01 | Markers | Fixed | `peak_damage` read `T*D` as `D` (35× too high); atomic slot order broke run-to-run determinism | `OrderTiedMarkersByContent`, `Sphere.Damage` |
| C-MARK-02 | Markers | Verified | `worn_km`, `cold_strain`, `rock_uplift`, `land_my` accuracy checks; terrane curved borders & welding counts | `SeedTerraneIds`, `WeldSmallTerranes`, C11 |
| C-CKPT-01 | Checkpoints | Verified | Zero-each-block sensitivity audit, o8 bit-exact resume (34 fields × 90 frames), o8→o9 refinement metrics | `SphereCheckpoint.hpp`, `SphereRefine.hpp`, C12, C13 |
| C-SLICE-01 | Offline | Superseded | `continuum_slice.py` offline `fastscapelib` region erosion (superseded by `patch` + `erosion`) | `scripts/continuum/continuum_slice.py` |
| C-MG-01 | Solver | Replaced | Pseudo-transient solver (FastIceFlo) doubled iters per order and diverged at o8 → BiCGStab + Galerkin MG | `Pt*` legacy names, `SphereMgBicg.cpp` |
| C-MG-02 | Solver | Replaced | Rediscretized MG stalled on 260× brittle coastal jumps → Galerkin `R A P` + order-1 direct inverse | `mg_sphere_proto.py`, `mg_galerkin_proto.py`, `GalRapCS` |
| C-MG-03 | Solver | Fixed | Indefinite level-1 coarse diagonal block at brittle/stiff edge (o8 step 1065) → $\ell_1$ block Jacobi | `GalSmoothInvCS`, `gpu_vcycle.py`, `gal_block_report.py` |
| C-MG-04 | Solver | Tuned | BiCGStab iteration tail, `--edot-tau-my`, and restart interval sweeps (o8 `s41` 400 My) | `--bicg-restart`, `--mg-max-iters`, `solver_steps.csv` |
| C-MG-05 | Perf | Measured | Nsight GPU trace & optimization chain: 345 s → 145 s on o8 `s41` 400 My (direct L0, `CellNbrs`, 8-lane CSR, fp16, fused sweep, 2-pass RAP) | `GalAssembleL0CS`, `GalSweepCS`, `GalApCS`, `GalPackHalfCS` |
| C-MG-06 | Perf | Reverted | GPU-side `RunIf` stopping trial added +14% to +72% overhead; host round-trip measured at ~0.94 ms | `RunIf`, `vkQueueSubmit` |
| C-MG-07 | Solver | Fixed | Stale setup (rebuilding every 2 steps) diverged immediately (correction 2e12) | `SphereMgSetup.cpp` |
| C-MG-08 | Bindings | Verified | `BindByName` migration (255 → 87 explicit binds) verified bit-exact on o6 30 My | `Bindings.slang`, `SphereGraph.cpp`, `--loom-diagnostics` |
| C-MG-09 | Multigrid | Fixed | Two-step Chebyshev strengths 1.1 / 2.4 for the l1 smoother: 25 to 33% fewer iterations | `k_GalSweepOmegas`, `GalSweepCS` |
| C-MG-10 | Multigrid | Measured | Prototypes: GMRES(16) needs 18% fewer V-cycles on usual steps and half on hard ones; a symmetric finite element matrix saves none | `gmres_proto.py`, `fe_proto.py` |
| C-ARC-03 | Arcs | Default 0.3 | Seas behind arcs were shallow → weight of the sinking plate against mantle drag pulls the trench and splits the margin | `--slab-pull`, `Sphere.Slab`, `SlabStepCS`, C25 |
| C-ARC-04 | Sea floor | Replaced | Ridge crests were flat lobes up to 860 km wide → a ridge opens on its line, new floor fills the room | `Sphere.FloorFlow`, `RidgeOnItsLine`, `OceanStepCS`, C26 |
| C-ARC-05 | Trenches | Fixed | On planets with a low sea, worn land under 20 km of crust got trenches far from any sea → a plate sinks only at ground under the sea | `IsSeaFloor`, `OceanStepCS`, `SlabStepCS`, C27 |
| C-ARC-06 | Coasts | In the earthlike recipe | Trenches only took crust away, so no coast had a range before its volcanoes → rivers bring sediment to the sea floor, the floor carries it, trenches pile it up to the height that their friction holds | `--trench-scrape`, `SphereSeaMud.cpp`, `SeaMudStepCS`, `ScrapeGrowthAt`, C37 |
| C-ARC-07 | Coasts | In the earthlike recipe | Any coast with over 12 km/My of approach was a trench at once, so all continents got rims → a coast with no plate under it needs a stronger push to start | `--quiet-coast`, `IsQuietCoast`, `SlabStepCS`, C38 |
| C-ARC-08 | Arcs | In the earthlike recipe | Arcs made an even wall along every trench → two thirds of an arc rest, a third flares up, and each stretch keeps its character on the way | `--arc-pauses`, `SphereArcPauses.cpp`, `Volcano::Pattern`, C39 |
| C-MARK-03 | Terranes | Changed | The plateaus of the start were round discs; 68 of 80 dock in the first 100 My → stretched, uneven outlines | `SeedTerranes`, `TangentAt`, `--terrane-count` |
| C-MG-11 | Multigrid | Fixed | BiCGStab → flexible GMRES(16) with a check of the true residual, and `float2` vectors in the V-cycle: 22 to 27% fewer V-cycles, hardest solves 44–50 → 31–32 | `SphereMgGmres.cpp`, `Gmres.slang`, `MgXMid` |
| C-MG-12 | Solver | Fixed in part | Tiny stiff islands get a negative own block on coarse levels, and the smoother divides by almost zero → such rows take their row sums alone; 0 of 100 seeds fail, was 1. A few slow solves still stop | `GalSmoothInvCS`, `k_GalMinSmoothShare`, `--start-craton-isolation`, `k_GmresSize` |
| C-MG-13 | Solver | Replaced | The edge form of the sheet made energy where crust thins below 9 km: false speeds of 4,000 km/My, dry planets stop → symmetric elements round the cell corners, and an energy meter at every step | `Corner.slang`, `solver_steps.csv`, C30, C31, C32 |
| C-PERF-01 | Perf | Measured | GPU idle 29% of an order 8 run: CPU work in `SlowProcesses` runs alone (76 ms every 2.3 steps) | `SphereRunner.cpp`, `SlowProcesses` |
| C-PERF-02 | Perf | Fixed | Bending and crust flow read edge tables from DRAM → `CellNbrs`, idle cells skipped, first V-cycle sweep without matrix: 122 → 90 ms/step | `FlexureStepCS`, `ChannelStepCS`, `GalFirstSweepCS`, `BicgUpdateXRDot2CS` |
| C-PERF-03 | Perf | Fixed | CPU work of `SlowProcesses` on a side thread, applied one update later: 91 → 56 ms/step | `SphereSurfaceUpdate.cpp`, `SideThread`, `--surface-delay` |
| C-PERF-04 | Perf | Fixed | Side thread was the limit (85 ms per update) → one gather per flooded cell, one ocean search, sea level by Newton's method: 42 → 31 ms/step | `FloodLand`, `findConnectedOcean`, `SeaBedBelow` |
| C-PERF-05 | Perf | Fixed | The mantle pass walked through all sources in each cell, the solver read 16 bytes to learn one bit, and the GPU stood still 7 ms per slow update for the CPU's copies: 22.6 → 18.8 ms/step | `MantleAwakeCS`, `LandBits`, `SurfaceReadback` |
| C-PERF-06 | Perf | Fixed | The frame weights of the V-cycle took 50 MB at level 0 → two 16-bit numbers each: 18.4 → 17.8 ms/step. Independent passes never overlap, because each waits at a barrier | `PackTurn`, `GalBottomCS`, `RestrictList`, `GalInvertCS` |
| C-PERF-07 | Perf | Fixed | Independent passes of the solver set-up run in parallel scopes: set-up 3.39 → 3.24 ms per step, same bits. The one-workgroup inversion slows down when it shares its SM | `OpenParallel`, `BuildMgSetupGroup`, `k_SmootherLevelsBesideInversion` |
| C-PERF-08 | Perf | Fixed | Each block of A P and R A P searched its rows for the terms of its sum → the host lists the terms once: the solver set-up 3.24 → 2.24 ms in the trace, 18.0 → 17.4 ms/step, same bits | `ApEntry`, `ApTerms`, `RapTermStart`, `RapTerms`, `GalApCS`, `GalRapCS` |
| C-PERF-09 | Perf | Rejected | Spare solver steps that the GPU skips, so that the CPU waits once per solve: no gain. The side thread sets the pace now: 17.5 ms/step with it, 15.9 without | `RunIf`, `SolveVelocity`, `SideThread` |
| C-STAB-01 | Stability | Fixed, budget accepted | Checks before the lock: seed 202 and 110 random planets solve; the crust budget is off by rounding; `worn_km` without wear, `--dump-groups` and two MSVC tests | `WearStepCS`, `ledger_rel_err`, C40, C41 |

---

## Rheology and Rift Damage

### [C-RHEO-01] Linear Thickness Stiffness vs. Cubic (`Replaced` · 2026-12-07)
- **Symbols / Files:** `PrepCellsCS`
- **Problem:** The initial port used $C \propto \text{th}^3$ (plate bending stiffness rather than England & McKenzie membrane viscosity). At 8 km thickness, crust was ~80× softer than at $T_0$, causing stretched continental margins to pull out into long, thin ribbons.
- **Fix:** Switched to linear $C = L_C^2 \cdot \text{th}$. Margins stayed compact (2026-12-07 captures, 500 My at o7).
- **Trade-off:** Higher solve iteration counts because thin slivers stay viscously coupled over longer distances.

### [C-RHEO-02] Brittle Crust Coefficient Floor vs. Masking (`Fixed` · 2026-12-07)
- **Symbols / Files:** `PrepCellsCS`, `RuptureSinkCS` (removed), `k_RuptureStretchFactor`
- **Symptom:** With linear stiffness, $C / a$ is independent of thickness below $T_0$, so 0.5 km crust films left behind separating continents were as stiff relative to drag as cratons. 1–3 cell chains could not be represented on coarse MG grids or damped by Jacobi; o8 Earth diverged at 205 My (relative residual `2e3`, reproduced in float64 prototype).
- **Tried / Rejected:** Masking thin crust out of the sheet (`velocity = drive`) broke margins near 9 km into a lace of sheet and non-sheet cells with the same 1-cell chains; o8 stalled at 147 My. Earlier `RuptureSinkCS` deleted crust and required three ad-hoc gates.
- **Fix:** Drop $C$ to `LMIN^2` below $T_0 / 4$ (9 km), keeping the sheet connected with ~260× contrast handled by Galerkin MG.
- **Evidence:** Earth scene (`1e15 Pa s/m` drag, 500 My): converged every step at o7 and o8 (mean 13.0 / 17.0 iters, max 34 / 38; o8 in 161 s), matching continents and $T_\text{max} = 48.4$ km across orders.

### [C-RHEO-03] Divergence-Only Rift Damage Source (`Fixed` · 2026-12-08)
- **Symbols / Files:** `UpdateEdotCS`, `PostSolveStrainCS`
- **Symptom:** Using the strain-rate invariant as the damage source made steady-state stress fall with rising strain rate ($d\ln\sigma / d\ln\dot\varepsilon$ down to `-4.4`), splitting compressed plateaus into alternating slow/fast stripes (`noise_earth` seed 6, o7 at 500 My: striped thickness, `edotMax 1.25 /My`).
- **Fix:** Source damage from smoothed areal divergence $\nabla\cdot\mathbf{v}$ only; compression removes damage.
- **Evidence:** Seed 6 plateau stayed smooth (`edotMax 0.13 /My`).

### [C-RHEO-04] Rift Damage Onset `D_w` Sweep (`Tuned` · 2026-12-08)
- **Symbols / Files:** `--rift-onset`, `k_DamageSoftScale`, `scripts/continuum/m1_damage_proto.py`, `plot_shelf.py`, `compare_runs.py`
- **Sweep:** Seed 6, o7, 500 My, `--basal-drag=1e15` (captures `2026-12-08/s6_o7_500my_thin_onset*`):

  | `D_w` | Peak shelf (% sphere) | Shelf width at 300 My | Final shelf | Morphology |
  |---|---|---|---|---|
  | `0.50` | 21.1% | 950 km | 16.5% | Wide diffuse stretching zone (onset ~230 My, already 1500 km wide) |
  | `0.15` | 18.6% | 670 km | 14.5% | Single linear rift, then breakup (chosen default) |
  | `0.05` | 21.8% | 850 km | 17.5% | Weakening triggers everywhere; rifts spread |

- **Notes:** Response is non-monotonic (confirmed in 1D prototype at 50 km and 25 km cells). All values converged (`pt_max 30`).

### [C-RHEO-05] Freezing Lower-Crust Flow (`Replaced` · 2026-12-27)
- **Symbols / Files:** `ChannelStepCS` (before C-PERF-02 `ChannelFluxCS`, `ChannelApplyCS`), `UpdateEdotCS`, `Sphere.CrustHeat`, `--channel-scale`
- **Symptom:** The hot layer existed forever in all crust over 35 km. It moved `3,650 km²/My`, so every range spread over about 1,200 km in 100 My and became a broad dome.
- **Fix:** The layer cools by conduction with the square of the crust thickness, and only recent thickening keeps it hot. No new dial. Checkpoints went to version 4.
- **Evidence (o6, whole runs):**

  | Case | Width of ground > 2.5 km (Long coasts / Rifted plateau) | Relief within 200 km |
  |---|---|---|
  | Always hot | 1,864 / 1,563 km | 0.74 / 0.56 km |
  | Freezing (chosen) | 1,092 / 477 km | 1.62 / 1.27 km |
  | No flow at all | 888 / 565 km | 1.48 / 1.51 km |

- **Test C16:** on cold thick crust the flow moves `0.06 km`; the old program moves `3.56 km`.

### [C-RHEO-06] Crust Is Softened by Its Own Stretching Alone (`Fixed` · 2026-12-31)
- **Symbols / Files:** `SmoothEdotCS`, `k_StrainBlurKm` (was `k_LwKm`, 200 km), C36; tools `plow_*.py`, `own_*.py`
- **Symptom ("plowing plates"):** a torn coast spread into a sheet of 9 to 20 km crust, 1,500 km wide, with long trails (seed 7177, 420 to 445 My).
- **Cause:** the divergence that makes damage was smoothed over 200 km. At the coast, thick crust had damage 0.38; 0.11 of it was its own, 0.27 came from the blur. The tear walked into it, and the crust it had thinned rode off with the mantle. At 433 My 66 % of the opening was in crust over 9 km; in a clean rift 13 to 19 %.
- **Ruled out:** trails are not wakes (thickness and speed in the sheet correlate 0.1 at orders 8 and 9). No rate softening makes the rift worse.
- **Fix:** no blur on the divergence. The strain rate of the power law keeps its 70 km.
- **Evidence, order 7, 8 seeds, 150 to 445 My; "chaos" = the old law with argand 0.2501:**

  | | New law | Chaos |
  |---|---|---|
  | Sheet of 9 to 20 km crust | -22 +- 4 % | -3 +- 2 % |
  | Width of ground over 2 km | +2 +- 2 % | 0 +- 1 % |
  | Crust over 45 km | +5 +- 2.5 % | +1 +- 2 % |

- **Traps:** `peak_extension` counts only opening over 0.015 per My, so it is no measure of all stretch. In a 1D copy of the law, count sheets only near the coast.
- **Left:** crust under 9 km stays as a film (C-RHEO-02); faint stripes in rift seas at order 9.
- **Not done:** MSVC.

---

## Mantle Drive, Rifts, and Trait Field

### [C-MANTLE-01] Removed Plume Law and Supercontinent Schedules (`Replaced` · 2026-12-07 / 2026-12-23)
- **Symbols / Files:** `MantleDepositCS`, `MantleSchedule.cpp`, `g2_earth`
- **History:** The earlier plume law deposited only on crust thicker than 20 km and pulsed inside the shader; replaced by universal Gaussian `MantleDepositCS` (2026-12-07). Supercontinent cycle schedules (`legacy`, `dispersed`, `ribbon`) and scene `g2_earth` were removed on 2026-12-23 in favor of `BuildConvectionCells`. Historical benchmarks below mentioning `s41 dispersed` or `g2_earth` predate that removal.

### [C-MANTLE-02] End-of-Run Mantle Fade Bug (`Fixed` · 2026-12-25)
- **Symbols / Files:** `BuildConvectionCells`, `MantleSchedule.cpp`, `planet_continuum_tests`
- **Symptom:** Sources whose fade-out extended past `--span-my` remained fully active instead of fading, making mantle drive up to 2× too strong in the final 25–135 My.
- **Fix:** Made the convection schedule completely independent of `--span-my` (waves start whenever their fade-in reaches the run window).

### [C-MANTLE-03] Segmented Drive Arcs vs. Straight Arcs (`Measured` · 2026-12-18)
- **Symbols / Files:** `SegmentDriveArcs`, `--drive-segment-deg`, `--drive-bend`, `--drive-strength-jitter`, `--drive-time-jitter`
- **Evidence:** o8 `s41` Swiss f4 settings, 400 My — `seg15_o8_swiss_f4_b20_f50` (15° segments) vs. `nometa_o8_swiss_f4_b20_f50` (straight): 77 vs. 27 sources; peak drive 68.5 vs. 57.5 km/My; land 40.5% vs. 43.5%; $T_\text{max}$ 84.8 vs. 75.1 km; ledger `6.9e-8`.
- **Finding:** Arcs bent and broke, varying belts and coasts, but breakup oceans remained ovals because a single smooth upwelling kernel pushes radially regardless of line geometry.

### [C-MANTLE-04] Lobate LIPs and Hotspot Island Pulses (`Tuned` · 2026-12-18)
- **Symbols / Files:** `BuildLobateLipFootprint`, `MantleDepositCS`, `--eruption-ocean-share`, `--eruption-land-scale`
- **Problem:** Uniform slope cost in priority-flood LIPs made circular discs on flat interiors, and uniform hotspot deposition created too few islands.
- **Evidence:** o7 at 430 My, volcanic island cells above sea level: `62` before large pulses → `1782` with 100% ocean / 15% land large pulses → `1370` at defaults (`islands2_o7`, 60% ocean / 30% land).

### [C-MANTLE-05] Heat-Driven Rifting and Stacked Swell Bug (`Fixed` · 2026-12-18)
- **Symbols / Files:** `SphereRifts.cpp`, `Sphere.MantleSources`
- **Test (`vor500_heat2_o7` vs. `vor500_sched_o7`, o7 `s41`, Voronoi 500 km, 15° segments, 500 My):** Triggered 5 rifts (120, 210, 290, 370, 460 My, each hitting the 4000 km total length cap). CFL rose to `0.54` vs. `0.35` scheduled because `dt` excludes late rifts. Opened oceans remained ovals; within 500 km of a rift, opened crust was stiffer than surroundings (trait `+0.40` vs. `+0.14` at 460 My). Lowering `--argand` to `0.2` (2.4× longer coupling length $L$, ~2× solver iters) kept stiff crust 500–1000 km away closed and shifted opened crust to weak trait (`-0.27` vs. `+0.35`), though the 500 km core still opened everywhere.
- **Bug:** The dynamic-topography kernel (≥ 1800 km wide) spanned multiple 500 km segments, summing each segment's full swell to the 2.5 km clamp (`+2.2 km` at 490 My) and lifting rift floors above sea level inside a flooded ring.
- **Fix:** Divide dynamic-topography swell by segment count for both rifts and segmented drive arcs (`vor500_heat3_o7`: max rift swell 1.1–1.2 km, raised floors eliminated, ledger `1.1e-9`).

### [C-MANTLE-06] Rejected Flank-Pull Rift Drive (`Rejected` · 2026-12-18)
- **Symbols / Files:** `MantleDriveCS`
- **Tried:** Placed downwellings on both flanks of a rift with no central upwelling to pull crust apart without forcing radial oval openings.
- **Symptom:** Under basal drag, each downwelling pulled all crust within reach toward itself, merging continents into one blob (land 13–31%, CFL up to `87`) with no rift opening. Code removed.

### [C-MANTLE-07] Trait Field Seeds and Per-Edge Voronoi Belts (`Tuned` · 2026-12-18)
- **Symbols / Files:** `SphereContinents.cpp`, `--voronoi-cratons`, `--voronoi-belt-share`, `--voronoi-belt-km`, `--voronoi-belt-spread`
- **Removed seeds:** Rank noise, round cratons, and Swiss crests (Swiss crests produced long, thin, folded ribbons).
- **Finding:** Placing a weak belt on 100% of Voronoi edges concentrated all convergence in the belts so continents moved like rigid "cubes in a bowl." Per-edge selection (`share = 0.7`, `land = 0.55`, `argand = 0.2`, run `edge_s70_l55_o7`) introduced craton-craton collisions and varied relief.
- **Hypsometry note (o8 `s41` 400 My):** Trait seed changes strain localization, not global hypsometry (median land: 1.75 km fBm vs. 1.70 km cratons without wear; 0.88 vs. 0.87 km with tau 300 wear).

### [C-MANTLE-08] Lava Piles as Cones, Hotspot Volume and Frequency (`Replaced` · 2026-12-27)
- **Symbols / Files:** `MantleDepositCS`, `k_LavaStrengthPa`, `LavaStandKm`, `MakeHotspot`, `--hotspot-scale`, `--hotspot-frequency`, C17
- **Symptom:** Volcanic piles stood as flat blocks 5 km high and 250 km wide with walls of 4 km within 60 km.
- **Cause:** At `--hotspot-scale=3.2` a hotspot would stack about 400 km of lava. One height limit (4 to 6 km) cut it flat over the whole footprint, and the footprint ends within 50 km. The freezing lower crust (C-RHEO-05) only stopped hiding it.
- **Fix:** The limit is rock strength / (density x gravity), times the footprint. Frequency is its own dial, and a pulse keeps its lava.
- **Evidence (o8, Volcanic chains from 387 to 445 My):**

  | Case | Ground > 3 km (M km²) | Falls > 3 km in 55 km (M km²) | Level share of the high ground |
  |---|---|---|---|
  | One limit | 5.32 | 0.90 | 41 % |
  | Cone (chosen) | 1.89 | 0.22 | 26 % |
  | Cone, basalt 30x stiffer in the lower-crust flow (test only) | 1.86 | 0.23 | 9 % |
  | Cone, basalt 1000x stiffer (test only) | 1.78 | 0.30 | 7 % |
  | Cone, lava brings no heat (test only) | 1.72 | 0.31 | 7 % |

- **Left:** The lower-crust flow has one viscosity for all rock, so hot lava piles still level themselves.
- **Test C17:** the old program leaves 34 to 40 % of the high lava level, the new one 8 %.

### [C-MANTLE-09] Rock Provinces That the Physics Reads (`Added` · 2026-12-27)
- **Symbols / Files:** `Sphere.Mafic`, `RockSinkKm`, `SeedVoronoiTraits`, `SoftestRockFlow`, `--province-spread`, `--rock-density-contrast`, `--rock-flow-contrast`, C18; checkpoints version 5
- **Why:** The solver had one density and one lower-crust viscosity. Rock families were a record for the erosion only.
- **Shotgun (o6, 12 planets x 7 settings, 445 My):** Provinces stay sharp, also on the fast Restless planet. Granitic crust ends 0.6 to 2.1 km higher than basaltic crust, hotspot lava included. Density does nearly all of it; at o6 the flow contrast is inside the noise.
- **Cost:** Basalt islands float lower. Volcanic chains 9.7 -> 6.9 % land (noise 8.8 to 9.7); half the density contrast gives 7.3.
- **Noise floor:** A nudge of `--argand` by 2e-6 moves 1 % of the crust by over 1 km after 20 My, and land on Two Shores between 24.5 and 29.9 % after 445 My. With all three dials at 0 the program differs from the old one by the same amount, not bit for bit.
- **Tests C5 and C17** run with all rock alike, because they test one other law each. With provinces C5 gave 4.6 times (target 5) and C17 0.15 (target below 0.15).

### [C-MANTLE-10] Flood Basalts from Cracks (`Replaced` · 2026-12-30)
- **Symptom:** On uneven ground lava took the shape of the land; on flat ground only the start shape was left, a circle bent by three sines. All provinces had about one size (median 3.7 M km2).
- **Real ones on our cells (Johansson 2018 and Whittaker 2015 outlines, EarthByte; what erosion left):** Columbia River 0.17 M km2, roundness ($4\pi A/P^2$) 0.34; Deccan 0.52, 0.21; Ethiopia 0.58, 0.14; Parana 0.68, 0.14; Siberia 0.64, 0.18.
- **Offline (`tools/lava_try.py`):** at the old volume (6.4 M km3) no vent rule helps, the lava buries everything. At a fifth of it, 24 flows on smooth ground are rounder than before (0.7); 6 flows on rough ground are not (0.2 to 0.5).
- **First build:** slope 1.5 m per km and weak roughness gave discs of 8 M km2 (0.70). Slope 3, roughness doubled, and one volume for rifts and traps (rifts had 11 M km3) fixed it.
- **Order 7, four planets, before / after:** median area 3.7 / 0.9 M km2; roundness at the same flat sites 0.60 / 0.38, 0.57 / 0.31. Land 33.0 / 33.1, 22.2 / 21.6, 11.6 / 11.5, 23.3 / 23.2 %.
- **Limits:** less lava in total (about a third per eruption). Small provinces on flat ground are only a few cells wide and stay roundish.
- **Tests:** `FloodLavaTest` (volume, mountains, no disc, next order, sizes).

### [C-MANTLE-11] Rifts That Push Two Stiff Plates (`Default 1` · 2026-12-30)
- **Symptom:** Rift seas are ovals, and rifts leave thin strings of land.
- **Cause, from the kernel alone:** the push away from each point of the line opens the ends of a 5,500 km rift at 60 to 75 % of the speed of its middle. Two plates about one pole: 90 to 100 %.
- **Order 7, four planets, dial 0 / 1:** Long Coasts 127 My: straight matching coasts in place of a round one and a horn. Rifted Plateau 196 My: one string less. Rifted Plateau 86 My: the coast gets rounder, cause not known. Whole planets change little: crust in strings under 300 km wide 2.6 / 2.6, 3.7 / 3.9, 19.6 / 19.4, 5.6 / 5.8 %; land -0.4 to +1.6 points.
- **Not touched by it:** 8 of 14 rifts on two of the planets start in stiff crust (0.85), stay 1,000 km long and do not open.
- **Checks:** dial 0 = old bits; resume bit for bit. No physics test yet. Checkpoint version 7 (two more fields per mantle source).

### [C-MANTLE-12] Rifts That Start in Weak Crust (`Default 0.25` · 2026-12-30)
- **Symptom:** The hottest coarse cell always won. Many rifts started in a craton (stiffness 0.85), stopped after 500 km on each side, did not open, and blocked the next one for 55 My.
- **Law:** a rift starts where heat minus dial times the mean stiffness of the coarse cell is highest, once that passes `--heat-threshold`.
- **Order 7, four planets, `--rift-plates=1`, dial 0 / 0.25 / 0.5:** rifts that open a sea 12 of 19 / 18 of 19 / 22 of 24 (sea gains 15 % of the 1,000 km around the start in 100 My); shorter than 2,000 km 9 / 4 / 9. At 0.5 the first rift comes at 26 to 33 My as a 600 km cut: too early. At 0.25 the first comes at 50 to 70 My, was 80 to 130.
- **Cost at 0.25:** land over 3 km falls on Long Coasts (2.1 to 1.5 %) and Volcanic Chains (1.9 to 1.3 %), Inland Sea 4.4 to 3.5 %; Rifted Plateau is the same. One history each, so part of this is chance.
- **Checks:** dial 0 = old bits. No physics test yet. From order 5 on; at order 4 the dial does nothing.

### [C-MANTLE-13] A Weak Crack Along a New Rift (`Default 0.9` · 2026-12-30)
- **Idea:** crust snaps along a line that is weak from the start, so thin strings do not form. In the first 1 My of a rift, crust within 75 km of its line gets damage D = dial. 0.9 stays past full weakening (0.45) for the 40 My that the push needs to grow.
- **Order 7, `--rift-plates=1`, dial 0 / 0.9:** the same rifts give nearly the same coasts. Inland Sea 137 My breaks through to the ocean, was a closed sea. Strings 2.6 / 2.8, 3.9 / 3.7, 19.4 / 19.8, 5.8 / 5.9 % of the crust. Craton stubs stay shut. The crack is there: cells with D over 0.45 go from 0 to 80, 7 to 176 and 60 to 235.
- **Why little (guess):** those rifts run through weak crust already, so the damage from stretching finds the line without help.
- **With C-MANTLE-12 at 0.25:** 19 of 19 rifts open.
- **Default for all three cards (the author, 2026-12-30):** by eye on 8 earthlike seeds at order 7; a continent shaped like a ring opens, and the rifts do not look alike. Mean of 8 seeds, before / after: land 29.8 / 29.9 %, pieces over 1 % of the planet 4.2 / 4.2, inland ground over 1.5 km 22 / 19 %. The crack alone changes no mean beyond chance. 27 of 27 physics tests with the new defaults. **Undo:** the three dials at 0.
- **Checks for both cards:** both dials 0 = old bits; resume bit for bit with both on; 0 of 16 nudges fail to 80 My; at most 32 V-cycles, CFL at most 0.32; 26 of 26 physics tests with the dials off; no validation messages. Checkpoint version 8, mantle source stride 8.

### [C-MANTLE-14] Welded Gaps in the Weak Belts (`Trial, off by default` · 2026-12-30)
- **Symbols / Files:** `--voronoi-belt-gaps` (share of the belts' length, 0 = off), `FindBeltStrength`, `k_BeltGapsPerCraton`, `k_BeltGapRamp`, `test_belt_gaps.cpp`
- **Idea (the author):** mountains form long streamers; let them start and stop. In a gap, a belt is as stiff as its cratons.
- **Order 7, 6 seeds, 40 blocks, belts 560 km, share 0.4:** ridge = land 0.6 km above the mean within about 400 km. Wandering = `--start-warp-amp=0.6` (0.25 without).

  | | Plain | Wandering | Gaps 0.4 | Both | Both + `--voronoi-belt-spread=2.5` | ETOPO1 |
  |---|---|---|---|---|---|---|
  | Mean ridge length (km) | 2145 | 2358 | 2051 | 1919 | 2306 | 3012 |
  | Number of ridges | 63 | 63 | 62 | 62 | 67 | 75 |

- **Reading:** single ridges are not longer than on Earth. Only the last version differs from plain by more than chance: more ridges (6, 5 and 5 of 6 seeds at cuts of 0.4, 0.6 and 0.8 km). At single places wandering splits one tube into offset pieces (seed 7177).
- **Trap:** a cut at a fixed height (1.5 km) joins all ridges on one plateau into one range of 9,000 km, and shows no difference between versions. Only 13 to 22 % of those long ranges is soft crust: they are collisions of cratons, which belts do not steer.
- **Checks:** dial 0 = old bits (37 fields); 52 unit tests; 27 of 27 physics tests. Not done: MSVC, order 8. **Undo:** the dial at 0.

### [C-MANTLE-15] Our Drive Against the Plate Motion of Earth (`Measured` · 2026-12-30)
- **Method:** surface velocity on 3,072 cells, net rotation removed. Earth: plate models of EarthByte, Merdith et al. 2021 (0 to 450 Ma) and Müller et al. 2019 (0 to 250 Ma). Before about 200 Ma the ocean plates of such models are mostly inferred. Ours: earthlike recipe, order 7, 6 seeds. Tools `earth_plates.py`, `plate_motion.py`, `drive_runs.py`.

  | | Earth 0-450 | Earth 0-250 | Ours | Speed 1.8 | Speed 1.8, waves 100 My |
  |---|---|---|---|---|---|
  | Speed, all / continents (km/My) | 65 / 38 | 60 / 31 to 33 | 19 / 14 | 43 / 25 | 43 / 28 |
  | Swing of the speed in time (%) | 26 | 20 | 9 to 15 | 11 | 10 |
  | Share of motion in degrees 1 and 2 (%) | 59 | 63 | 50 | 47 | 47 |
  | Toroidal share (%) | 28 | 19 to 22 | 7 to 12 | 7 | 8 |
  | Time until half like itself (My) | 30 | 50 to 59 | 78 | 79 | 58 |

- **Runs (6 seeds, seams of C-MANTLE-14 all on):**

  | | Today (0.8, 200 My) | Uneven | Waves 110 | 16 cells | Speed 1.8 | Speed 1.8, waves 100 | Earth |
  |---|---|---|---|---|---|---|---|
  | Land over 2 km (%) | 8.4 | 11.3 | | | 30.3 | 30.0 | 10.4 |
  | Highest (km) | 5.6 | 6.7 | | | 7.8 | 7.8 | 5.6 |
  | Ridges (0.6 km cut) | 67 | 78 | 59 | 66 | 112 | 117 | 75 |
  | Largest piece (% of land) | 61 | 74 | | | 75 | 77 | 54 |

  Uneven = `--drive-strength-jitter=0.9 --drive-segment-deg=8 --drive-bend=0.4 --drive-time-jitter=0.8`; more ridges on 6 of 6 seeds; it also makes the flow 27 % faster.
- **Reading:** twice the speed squeezes the continents three times as fast (0.09 to 0.25 % per My). Our drive only pushes together and apart under the continents. On Earth much of the motion carries continents along whole, and the sea floor takes up the closing. So speed needs a drift part of the drive, not a higher dial.

### [C-MANTLE-16] Plate Drift (`Rejected for the recipe, off by default` · 2026-12-30, 2027-01-01)
- **Symbols / Files:** `--plate-drift` (0 = off), `SolvePlateTurns`, `EvaluateCellFlow`, `Sphere.PlateTurn`, `MantleDriveCS`, `test_plate_drift.cpp`
- **Law:** every slow update the CPU fits one rotation to the drive under each continent (least squares on order 4, spread through crust over 20 km thick by the reach of stiff crust). The drive on land is the mix `(1 - F) x drive + F x rotation`. The push of heat rifts is left out of the fit and stays whole.
- **Order 7, 6 seeds, seams of C-MANTLE-14 all on.** Fast = speed 1.8, waves 100 My. Stiff = `--argand=0.25 --trait-span=4`. Uneven as in C-MANTLE-15.

  | | Today | Fast | Fast, stiff | Fast, uneven, stiff | Fast, uneven, drift 0.8 | Earth |
  |---|---|---|---|---|---|---|
  | Land over 2 km (%) | 8.4 | 30.0 | 10.0 | 15.9 | 16.5 | 10.4 |
  | Highest (km) | 5.6 | 7.8 | 6.6 | 6.9 | 6.1 | 5.6 |
  | Ridges (0.6 km cut) | 67 | 117 | 96 | | 100 | 75 |
  | Largest piece (% of land) | 61 | 77 | 78 | 84 | 91 | 54 |
  | Speed of continents (km/My) | 14 | 28 | 25 | | 30 | 31 to 38 |
  | Steps x V-cycles, of today | 1 | | 2.3 | 2.9 | 2.2 | |

- **Reading:** drift works, but stiffer crust gives the same for the same mantle, without new code. Faster rifts (`--rift-speed=75`) part the one large continent little: 84 to 78 % (stiff), 91 to 84 % (drift), inside the spread of the seeds. With fast and stiff the largest piece rises and falls on 3 of 6 seeds (for example 71, 40, 86 %).
- **Checks:** dial 0 = old bits (37 fields); 55 unit tests; 27 of 27 physics tests with the dial off; V-cycles at most 64 of 400. Not done: resume with the dial on, MSVC, order 8.
- **Measured again on the recipe of C-ARC-08 (2027-01-01, order 7, 4 seeds, 200, 325, 445 My).** Soft = `--argand=0.6 --trait-span=2.5`. Flat = spread of heights within 200 km under 15 % of the mean height of the land, over 600 km from the sea.

  | | Recipe | Drift 0.8 | Drift 0.8, soft | Earth |
  |---|---|---|---|---|
  | Shore with a rim (%) | 40 | 36 | 28 | 27 |
  | Inland that is flat (%) | 64 | 71 | 57 | 47 |
  | Land over 2 km (%) | 12.6 | 6.3 | 19.7 | 10.4 |
  | Mean height of the land (km) | 1.00 | 0.71 | 1.25 | 0.66 |
  | Most V-cycles | 64 | 112 | 48 | |

- **Tuned, then rejected (2027-01-01, order 7, 4 seeds):** the recipe keeps its stiff crust, speed 1.8 and no drift. Soft = argand 0.6, trait-span 2.5.

  | | Recipe | Drift 0.8, soft, speed 1.5, quiet 24 | Drift 0.4, soft, speed 1.2, quiet 24 | Earth |
  |---|---|---|---|---|
  | Shore with a rim (%) | 40 | 33 | 26 | 27 |
  | Inland that is flat (%) | 64 | 59 | 56 | 47 |
  | Land over 2 km (%) | 12.6 | 13.2 | 14.5 | 10.4 |
  | Ground beside a trench (km) | 1.55 | 0.82 | 1.33 | |
  | Coast where a plate sinks (%) | 31 | 32 | 23 | at most 33 |
  | V-cycles of a run, of the recipe | 1 | 0.53 | 0.44 | |

  The numbers of drift 0.4 are better, the planets are not: the author prefers the recipe, because soft crust turns separate ranges into one broad upland (7177).
- **Trap:** drift alone (0.8) halves the ranges behind trenches (1.55 to 0.86 km). At order 8 the arc on 606 falls from 2.4 to 0.65 km. Rims are measured against the mean height of the land, so higher land lowers their share without a better coast.
- **C36 fails with drift on, by its yardstick:** `vel_div` counts the sea beside a coast cell, the strain of the crust does not. Inside continents the law holds (correlation 0.99). Resume with drift is bit for bit (C12).
- **Undo:** the dial at 0. To remove it: the two files, their test, and every line with `PlateDrift` or `PlateTurn`.

### [C-MANTLE-17] Five Controls (`Added` · 2026-12-30, Dryness 2026-12-31)
- **Symbols / Files:** `SphereControls.cpp` (`ApplyControls`, `WriteEarthlikeRecipe`), `Controls` in the planet file, `worlds/earthlike.json`, `test_controls.cpp`; tools `control_ends2.py`, `control_proof.py`, `control_bits.py`
- **Order 7, 445 My, seeds 606, 55055 and 7177** (0 / 0.5 / 1; the middle is the same planet for all):

  | | Land | Relief | Patchwork | Volcanoes |
  |---|---|---|---|---|
  | Land (%) | 21 / 34 / 49 | 28 / 34 / 35 | 32 / 34 / 32 | 35 / 34 / 34 |
  | Land over 2 km (%) | 10 / 12 / 16 | 3 / 12 / 22 | 5 / 12 / 13 | 9 / 12 / 17 |
  | Highest (km) | 5.6 / 6.6 / 7.9 | 4.2 / 6.6 / 8.0 | 5.4 / 6.6 / 6.8 | 6.2 / 6.6 / 6.9 |
  | Crust under the sea (%) | 18 / 17 / 18 | 31 / 17 / 13 | 27 / 17 / 18 | 11 / 17 / 26 |
  | Volcanic crust (km) | 1.9 / 2.1 / 1.8 | 2.0 / 2.1 / 2.1 | 1.9 / 2.1 / 2.1 | 0.9 / 2.1 / 4.5 |
  | Volcanic islands | 18 / 17 / 15 | 26 / 17 / 15 | 21 / 17 / 18 | 8 / 17 / 33 |

- **Relief:** mantle speed 0.8 to 1.2 at the low end moved the land share and the number of pieces too; river wear alone does not.
- **Volcanoes, first try:** 0, 2 or 5 floods per wave. `BuildConvectionCells` draws the floods and the mantle cells from one stream, so another number of floods gave another planet.
- **Patchwork:** 12 blocks stop the solver on seed 606 (C-MG-12), so the low end is 16.
- **Dryness:** 2, 1 and 1/7 times the water of `Land` (1.4, 0.7, 0.1 oceans at `Land` 0.5). Order 7, 0 / 0.25 / 0.5 / 0.75 / 1 (C-MG-13): planet under water 87 / 74 / 65 / 46 / 30 %, continent above the sea 14 / 26 / 35 / 36 / 24 %, crust lost -5 / -1 / 6 / 22 / 30 %, highest 5.3 / 6.2 / 6.7 / 8.6 / 10.1 km.
- **Bits:** no controls = as before, and every control at 0.5 = the earthlike recipe as flags (37 fields, order 6, 60 My).

### [C-ROCK-01] Radioactive Heat of Granite (`Trial, off by default` · 2026-12-27)
- **Symbols / Files:** `UpdateEdotCS`, `RockHeatPerKm`, `k_GraniteOverBasaltHeatWPerM3`, `k_HeatShareFromBelow`, `--rock-heat-contrast`, C15
- **Idea:** Granite makes more heat than basalt, so thick granitic crust stays warm and keeps flowing. Only the difference from average crust counts, so the freezing of C-RHEO-05 stays as it is for average rock.
- **Result (o6, 8 planets, 445 My):** The hot share of granitic crust goes from 0-3 % to 11-28 % (contrast 1) and 30-65 % (contrast 3). High granitic ground (over 2 km) gets clearly smoother on 5 of 7 planets at contrast 3 and not on Old Quiet and Small Giant (relief to the next cell, for example Restless 0.47 -> 0.33 km, Rifted plateau 0.69 -> 0.45 km). At contrast 1 the change is small. Land and coasts stay the same within the noise.
- **Undo:** `--rock-heat-contrast=0`. To remove it: drop `RockHeatPerKm` and its lines in `UpdateEdotCS`, `MakeUniforms`, `SphereOptions.cpp`, `SphereTypes.hpp`, `SphereConstants.hpp`, the `MaficIn` bind of `UpdateEdotPassKey`, and the own-heat term of C15. No saved state depends on it.

### [C-ROCK-02] Heavy Deep Basalt and Sinking Roots (`Trial, off by default` · 2026-12-27)
- **Symbols / Files:** `EclogiteKm`, `RockSinkKm`, `PrepCellsCS` (`rootPush`), `MantleDepositCS` (`rootLoss`), `ForearcSinkCS` (`RootFallShare`), `k_EclogitePressurePa`, `k_RootFallMy`, `--deep-basalt-contrast`, C18, C19
- **Idea:** Basalt under more than 1.4 GPa turns into eclogite, which is denser than the mantle.
- **Trap 1, runaway crust:** With the weight alone, roots pulled crust together without end: 426 km thick on Restless, 280 km on Old Quiet. Fix: the root sinks into the mantle within about 10 My. The time is a guess.
- **Trap 2, budget:** The first version of the sinking root broke the crust budget by 2.8 %. The program counts erupted lava as lava in the crust plus lava worn off, so lava that sinks must be booked too (`ArcBudget[3]`).
- **Result (o6, 8 planets, contrast 1, provinces on):**

  | | Without | With sinking roots |
  |---|---|---|
  | Thickest crust | 73 to 98 km | 61 to 85 km |
  | Basaltic ground over 2 km, Restless / Long coasts / Volcanic chains | 3.6 / 3.1 / 1.5 M km² | 0.9 / 0.3 / 0.4 M km² |
  | Lava land, Volcanic chains | 7.6 M km² | 3.1 M km² |

  Granitic ranges keep their height. Half the contrast gives about the same, because the root sinks as fast.
- **Order 8 (2026-12-28, 4 planets, on and off, each also with Argand + 2e-6 for chance; first sediment fix):** Sinking roots do NOT make mountain belts narrower. Ground over 2 km gets 14 % wider on Rifted plateau and 46 % on Volcanic chains; the other two stay within chance. Relief within 55 km on that ground: -15 % Restless, -21 % Rifted plateau, -55 % Volcanic chains, Broken Shield within chance. Volcanic chains keeps 0.4 of 1.2 M km² over 3 km. The order 6 hint of narrower ranges (one run each) was wrong.
- **Undo:** `--deep-basalt-contrast=0` switches off all four places. To remove it: drop `EclogiteKm`, `EclogiteDepthKm`, `EclogiteDensitySpan`, `RootFallShare` and their lines in the files above, the `localLavaLost` sum of `ForearcSinkCS` and `ForearcSinkFinishCS`, C19 and the eclogite term of C18. No saved state depends on it.
- **Volcanic chains and land:** Water brings land back, lava does not (the piles stand at their limit). Provinces alone: 6.9 % land at 1.15 oceans, 9.0 at 1.0, 10.1 at 0.9. More frequent eruptions 7.0, more lava per eruption 6.9.

### [C-ROCK-03] The Rock of Sediment (`Fixed` · 2026-12-28)
- **Symbols / Files:** `DenudeDepositCS`, `ForearcSinkCS` (`Ocean.slang`), C20
- **Symptom:** Night runs with `--deep-basalt-contrast=1`: single cells of 146 to 487 km of crust at the end, once 2,319 km (Volcanic chains, o8, 165 My), under pits up to 18 km deep. Under 0.02 % of the crust, so land share and range widths hide it. Order 6 hides it too (thickest 61 to 85 km).
- **Cause:** Basin fill and margin sediment took the basaltic share of the host cell. On basalt, the fill became basalt, turned heavy under 51 km and pulled the floor down, so the basin asked for more fill. One cell got 336 km of it. The provinces alone (C-MANTLE-09) had the same wrong rock, without the runaway.
- **Not the cause:** the lower-crust flow (it runs from thick to thin) and the push of plates (no convergence in those cells).
- **Second fault:** `MaficRW - fallen` kept a rounding error that grew, so a cell could hold more basalt than crust (2,396 of 364 km). It is limited to the crust thickness now. Thin sea-floor lava can still show it by 1 to 2 km; every reader caps the share at 1.
- **First fix, replaced:** Sediment brought `k_MeanMaficShare` everywhere. No plugs, but round dents of about 0.8 km on the granite highlands of Restless (o8, end of the run): 135 and 51 thousand km², under them up to 16 km of fill. On granite, average rock is heavy. The guess: the hot lower crust flows out while the fill comes in, so light rock is swapped for denser rock.
- **Fix:** Sediment takes the basaltic share under it, at most the mean. Dents 3 and 10 thousand km² (19 and 20 without sinking roots), no plugs on Restless, Rifted plateau and Volcanic chains (o8, thickest crust 80 km). Not exact: the true mix is that of the land that wears.
- **Proof:** C20: the most basaltic basin lies 23.5 km over the bound with the old shaders and 0.2 km under it with the new ones.
- **Undo:** In `DenudeDepositCS` put back `MaficRW[idx] * (tNew / tSelf)`, and in `ForearcSinkCS` drop the `min`; drop C20.

---

## Denudation, Basins, Sea Level, and Timeline

### [C-SURF-01] Relief-Driven Wear Calibration & Old Flat-Wear Sweeps (`Replaced` · 2026-12-16 to 2026-12-25)
- **Symbols / Files:** `WearStepCS`, `DenudeSinkCS`, `--wear`, `--argand`, removed `--denude-tau-my`
- **Superseded attempts:**
  - Slope-transport diffusion (tried 2026-12-16, removed): could not lower flat high plateaus.
  - Height-based exponential wear (`--denude-tau-my=420`, ~0.016 mm/yr per km): eroded flat plateaus and steep ranges identically; 99th-percentile range erosion was only 0.09 mm/yr (vs. 0.2 to several mm/yr on Earth; `--wear=1`, Argand 0.6 gives 0.65 mm/yr).
  - Deep-sea sediment fill: dumping `2.1e8 km³` onto `1.7e8 km²` of ocean raised sea level by ~0.65 km and drowned a third of land (removed; real pelagic sediment compacts and subducts).
- **Old flat-wear sweep (o8 `s41` 400 My, dispersed, `--argand=1.2`, `--rheology-n=3`, `--flexure-te=40`, 390 My raw frame):**

  | Run (tau My / margin / trench) | Land | < 0.5 km | > 2 km | > 3 km | Mean / p50 / p90 / max (km) | Sea (km) |
  |---|---|---|---|---|---|---|
  | off | 43.3% | 8.3% | 43.4% | 25.0% | 2.14 / 1.75 / 4.39 / 8.63 | -0.66 |
  | 300 / 0.7 / 0.2 (+0.1 deep) | 29.7% | 34.5% | 24.6% | 11.7% | 1.31 / 0.84 / 3.19 / 6.81 | -0.01 |
  | 300 / 0.7 / 0.3 (no deep) | 49.5% | 32.0% | 22.6% | 11.9% | 1.32 / 0.88 / 3.24 / 7.47 | -0.68 |
  | 100 / 0.9 / 0.05 (+0.05 deep) | 20.1% | 45.2% | 16.9% | 6.2% | 1.00 / 0.62 / 2.59 / 5.38 | -0.03 |
  | 100 / 0.9 / 0.1 (no deep) | 55.0% | 53.9% | 10.3% | 4.7% | 0.80 / 0.44 / 2.04 / 6.05 | -0.69 |

  Wall time: 142 s off vs. 146–154 s on; ledger `4e-9` to `1e-7`.
- **Current relief-driven calibration (2026-12-25):** Fitted to `PlanetErosionPatch` (1.25 km cells, no ice, 3 sites, 22 My) aggregated to 25 km blocks. Relief power `0.98` (rank corr `0.81`) vs. elevation power `0.13`. Young rough land erodes up to 4× faster; settled factor after ~14 My used. Cell-size exponent `-0.5` matched o6 and o7 (mean land 1.13 vs. 1.19 km).
- **`--wear` / `--argand` sweep (o6, our planet, 425 My; old wear Argand 0.32 gave mean land 1.86 km, 30% land):**

  | `--wear` | `--argand` | Mean land | Land % | Land with > 40 km worn |
  |---|---|---|---|---|
  | `0.5` | `0.45` (default) | 1.56 km | 29% | 1.9% |
  | `0.5` | `0.60` | 1.84 km | 28% | — |
  | `1.0` | `0.32` | 0.77 km | 27% | — |
  | `1.0` | `0.60` | 1.21 km | 27.5% | 7.4% |
  | `1.0` | `1.20` | 1.72 km | 24% | 7.4% |

- **Arc accounting fix (2026-12-25):** Trench denudation loss now pays for volcanic arcs first (`ForearcSinkCS` takes only the remainder), avoiding double-charging continents.

### [C-SURF-02] Coastal Margin Pile-Up and Speckle (`Fixed` · 2026-12-18)
- **Symbols / Files:** `DenudeDepositCS`, `--denude-shelf-km`
- **Symptom:** Weighting margin deposit toward shallowest cells while shaving everything above reference sea locked 10–12% of all crust onto a single flat level (`freeboard = 0`, `-0.5 km`), which flexure and dynamic topography flipped pixel-by-pixel between land and sea.
- **Fix:** Allocate `min(margin_share * removed, total_room)` proportional to available room below `--denude-shelf-km` (0.15 km; deeper cells take more); excess exits via trench share.
- **Evidence:** Crust within 20 m of reference sea dropped `12.3% → 1.3%` (2.5% at shelf target). o8 `s41` 400 My: fBm land 45.4%, median 1.00 km, >3 km 13.1%; cratons 45.9%, 0.98 km, 12.3%; wall 145–148 s.

### [C-SURF-03] Margin Deposit Flooding Inland Basins (`Fixed` · 2026-12-18)
- **Symbols / Files:** `DenudeDepositCS`, `Sphere.SeaState`, `--denude-floor-km`
- **Symptom:** Treating any submerged cell with $T > 20$ km as margin filled inland foreland basins and rifts up to near sea level, where -50 m dynamic topography dips flooded them into flat lakes (flooded continental crust $T > 30$ km rose `3.8% → 11.4%`).
- **Fix:** Require an oceanic neighbor ($T \le 20$ km) for margin eligibility; reference wear and room against live `Sphere.SeaState` + dynamic topography; stop wear at `--denude-floor-km` (0.2 km) above sea.
- **Evidence:** Swiss f4 (`floor_o8_swiss_f4_t300`, 390 My): flooded continental dropped `11.4% → 4.5%` (off: 3.8%); sea `-0.81 km` (was `-0.66`), land 43.3%, median 1.23 km (was 0.99), >3 km 16.0% (was 12.4%).

### [C-SURF-04] Partial Basin Infill A/B and Metamorphic Relabel Removal (`Measured` · 2026-12-18)
- **Symbols / Files:** `BasinFill`, `Sphere.BasinTarget`, marker rock family
- **Traps avoided:**
  - Stamping sandstone/shale onto markers for 0.5 km of `BasinFill` softened 20% of continental area (stiff fraction `60% → 39%` at 390 My, pixel noise in orogens) because marker family controls whole-column `Trait`.
  - Metamorphic relabeling (stiffness `+0.10`) after 15 km unroofing weakened exhumed granitic cratons (stiff fraction `0.594` vs. `0.628` with granite spared at 280 My) and stiffened collapsing shale orogen sutures (`-0.70 → +0.10`, ~4000 cells at 120 My), violating the Wilson cycle. Turned off.
- **Infill A/B (o8 `s41` Swiss f4, tau 300, 390 My, `basin_o8_swiss_f4_b20_f50` vs. `floor_o8_swiss_f4_t300`):**

  | Basins with max depth | No infill | Partial infill (20% share) |
  |---|---|---|
  | > 0.25 km | 124 (20.7 Mkm²) | 71 (6.7 Mkm²) |
  | > 0.50 km | 59 (13.5 Mkm²) | 24 (1.9 Mkm²) |
  | > 1.00 km | 16 (7.4 Mkm²) | 3 (0.4 Mkm²) |
  | Deepest | 2.70 km | 1.66 km |

  Total infill `2.8e8 km³`, ledger `1.4e-9`, land 43.7%, median 1.31 km. Total shallow basin count rose (`567 → 1124`) as partial fill split large basins. (Note: raw L0 depression counts before infill on o8 `s41` 400 My: 562 basins / 5.2% cells; 0.3 km breach fudge gave 131 / 1.3%.)

### [C-SURF-05] Superseded Sea-Level Laws and Initial Seafloor Depth (`Replaced` · 2026-12-25)
- **Symbols / Files:** `SolveSeaLevelForWaterVolume`
- **History:** Three earlier laws were replaced: (1) basin-area-scaled water volume (a workaround when continents thickened without wear and drained oceans), (2) step-0 volume lock, and (3) fixed sea level. Initializing ocean floor flat at -4 km instead of 60 My age depth caused sea level to drop ~1 km in the first 5 My.
- **Evidence:** Constant water volume with wear (o6, our planet, 600 My) keeps sea between `-1.4` and `-0.9 km` and land between `28%` and `39%`. Note: 1 Earth ocean on a $0.6\,R_\oplus$ planet is 2.8× deeper and drowns it.

### [C-SURF-09] One Flood for Basins and Rivers (`Replaced` · 2026-12-28)
- **Symbols / Files:** `SphereFlood.*` (`FloodLand`, `LandFlood`), `SolveDepressions`, `MeasureBasinDepths`, `ComputeElevationField`, `BasinMap`, `test_flood.cpp`, `tools/flood_bench/`
- **Before:** `SolveDepressions` and `SolveRivers` each flooded the surface with a `std::priority_queue` of (double, cell).
- **Options, one flood that gives level, receiver and order, median ms on six real order 8 surfaces (`flood_bench.cpp`; every level the same bits as before):**

  | Before: basins + rivers | `std::priority_queue`, 64-bit key | 4-ary heap | 8-ary heap | Radix heap | Sorted land, one bit per cell (chosen) | Basin graph, levels only |
  |---|---|---|---|---|---|---|
  | 91 to 104 | 16 to 24 | 11 to 18 | 11 to 18 | 11 to 23 | 7 to 13 | 9 to 11 |

  Most of the gain comes from one flood in place of two, and from a sea and flat water that never enter the queue. The basin graph (after Cordonnier, Bovy and Braun 2019) still needs receivers and order, so its real cost is higher.
- **Why a bit per cell works:** a cell that starts to wait is always higher than the one that reached it. So the queue is a scan forward over the land in order of height.
- **Result, whole code (`real_bench.cpp`), ms:** basins 21 to 34 and rivers 67 to 76 -> flood 8 to 11, basins 0.4 to 0.7, rivers 2.5 to 4.8. Height field (SIMD) 2.0 -> 1.0.
- **Same bits:** height, depth, fill target and basin count on the six surfaces; and six whole planets at o6 with river wear off, 37 channels x 31 frames (`tools/basins_same.py`). `MaxDepthKm` in the summary is now a float (off by 1e-7 km). River wear with overflowing basins changes by up to 0.02 km per My, because water takes another way through a filled basin.
- **Who waits (o8, 15 My of Rifted plateau from 430 My, temporary stopwatches, two runs):** 20.3 s: solver 11.9, slow update 6.8 (76 updates of 89 ms: 45 for readbacks, 43 for CPU work), rest 1.6. **CORRECTED:** the GPU works in the 45 ms. One shared readback for all fields was built, measured and taken out: 20.4 and 20.0 s against 20.5 and 20.1. The first copy ends after 41 ms and the other eight within 1.6 ms, so the wait is GPU work before the copies (likely the plate bending). The GPU is idle for the 43 ms of CPU work, about 3 s of 20.
- **Left as they are:** sea level (11 ms) and the mean of the dynamic topography: another order of the sums would change bits of the planet.
- **Undo:** take `SphereSurface.cpp`, `SphereRivers.*` and the calls in `SphereRunner.cpp` from before 2026-12-28, 11:09.

---

### [C-SURF-10] Rivers That Cut Valleys (`Default 0.25` · 2026-12-28)
- **Defaults (the author, 2026-12-28):** `--river-wear=0.25 --river-valleys=0.25 --wear=0.25 --argand=0.6`; before: 0, 0, 0.5, 0.45. Tectonics 20/20 and unit tests 35/35 after C5 got its rivers switched off: it checks that slope wear spares flat land, and rivers wear flat land on purpose (with rivers: 1.6 times as much on steep land, without: 7.6). Undo: the four old numbers in `DefaultRunOptions`.
- **Symbols / Files:** `--river-valleys`, `ValleyCutKmPerMy`, `FindReceivers`, `SeenSteepness`, `FlowWays`, `SphereMeshData::CellRing`, `test_rivers.cpp`, `test_flood.cpp`, `tools/valleys_measure.py`
- **The author's wish:** water that overflows should wear a path out of a high basin, and small valleys should unite into broad ones.
- **Law:** README, "Valleys". The width follows the drained land (her point); 1 km at 100,000 km² is a guess.
- **Trap 1:** with a flood over 4 sides, a valley that runs over corners became a chain of closed basins, which the planet then protects and fills. With rivers on, flood and basins use 8 neighbours. Rivers off keeps 4 and the same bits (six planets at o6, 37 channels x 31 frames).
- **Trap 2:** the root of the implicit cut lost its digits for small rivers (factor 2.4 wrong). Stable form now.
- **Order 6, six planets (river wear 0.25 on; mean of two runs, valleys 0.25; one run, valleys 1):** old high ground, M km², off / wear / valleys 0.25 / 1: Rifted plateau 5.5 / 3.8 / 2.7 / 1.5; Inland sea 18.4 / 9.2 / 6.7 / 3.3; Long coasts 5.3 / 3.0 / 2.2 / 1.1; Volcanic chains 1.4 / 1.4 / 1.4 / 1.3; Broken Shield 3.3 / 0.1 / 0.1 / 0.1; Restless 20.9 / 6.7 / 4.1 / 2.5. Land goes down by 0 to 5 points of %, most of it from river wear. Pits over all eight neighbours: 0 to 8 per 10,000 land cells, as before.
- **Order 7, Rifted plateau, whole run:** branching valleys on the high ground, clear at 1, weak at 0.25 (`runs/valleys7/maps.png`). 130 s off, 136 on (three at a time).
- **Checks (final program):** tectonics 20/20; with valleys on a checkpoint goes on bit for bit and the ledger closes to 2e-7 (`tools/valleys_resume.py`). Three tests fail when the cut, the width or the corners are taken out.
- **Changed meaning:** `--river-closed-depth-km=0` now means that all basins overflow (before: all closed).
- **Straight valleys (the author saw them, order 7):** on even ramps the valleys ran straight along the grid. The evener the ground, the straighter: 12 % of the valley cells on uneven ground, 28 % on even ground (`tools/straight.py`: the next three steps go the same way).
  - Tried on a ramp in the unit test, share of straight river cells after 20 and 80 My: steepest of eight 52 / 51 %; odds that follow the true slope (Fairfield and Leymarie 1991, from memory) 35 / 39; the same with rock that cuts 2 times faster or slower 53 / 43, 8 times 31 / 24; bumps of 50 m in the ground 8 / 7; **bumps that only the river sees 10 / 10 (chosen)**.
  - Why: all neighbours of a cell see the same low place, so their water meets there. Rock that differs only changes how fast each cell sinks.
  - Built: `SeenSteepness`, `k_RiverWander` 0.6: to a river, a cell looks up to 60 % steeper or flatter than its mean height says. Water still goes only to cells that are lower. It replaces the true-slope odds (`PickWay`), so the mean direction on an even slope is off by up to 11 degrees (22 with the plain steepest way).
  - Order 7: straight cells 20 -> 11 % at 0.25, 19 -> 11 % at 1 (`runs/valleys7c/ways.png`).
  - **Low places move with the crust (her idea, 2026-12-28):** each marker carries one bit, low or high ground, given at random when it is made. The share of low markers in a cell replaces the fixed number per cell. The bit comes from `peak_extension` (15 bits now, steps of 1/4096); the share goes to the CPU in the free fourth value of `RockTimes`. **Checkpoints v6: older ones do not load.**
  - Order 7, 40 to 150 My, one run each (`tools/stay.py`): valley cells whose crust had a valley within one cell before: 96 % after 3 My both ways, 89 (grid) and 90 % (markers) after 6, 73 and 77 % after 12; by chance 17 to 18. A small gain: a valley is cut into the crust, so it moves with it anyway. Land moves 8 to 12 km per My. Straight cells 12 %, 11 with the grid.
  - Rivers off: same bits on six planets but for `peak_extension`.
- **Order 8, Rifted plateau, whole runs (`runs/lowbit8`, picture `roi_445.png`):** about 1,040 s at two at a time. Straight cells 18 % at strength 1 (24 before the wandering), so the grid still shows more than at order 7. No single pits.
- **What the erosion makes of it (`tools/plateau_chain.py`, climate of each planet, pictures `runs/plateau/sheet_0.png`, `sheet_1.png`):** the same triangular plateau on three planets. Without planet valleys the rivers only cut the edges; with them the erosion takes over trunk valleys with side valleys across the plateau, after 0.66 My already. 5 km level:

    rivers off    0.66 My: height 2338 -> 2326 m, worn 89 m per My, within 25 km of a large river 15 %, river cells 899
    rivers off    1.99 My: height 2338 -> 2314 m, worn 77 m per My, within 25 km of a large river 19 %, river cells 1050
    valleys 0.25  0.66 My: height 1567 -> 1556 m, worn 56 m per My, within 25 km of a large river 19 %, river cells 1445
    valleys 0.25  1.99 My: height 1567 -> 1545 m, worn 65 m per My, within 25 km of a large river 21 %, river cells 1429
    valleys 1     0.66 My: height 932 -> 926 m, worn 32 m per My, within 25 km of a large river 20 %, river cells 1167
    valleys 1     1.99 My: height 932 -> 919 m, worn 38 m per My, within 25 km of a large river 20 %, river cells 1154

- **Limit:** the erosion chain cannot run shorter than 0.65 My, because every finer level replays that long.
- **Strength: 0.25 for both (the author, 2026-12-28).**
- **The balance is out of date (her question):** `--wear=0.5 --argand=0.45` (C-SURF-01) was set on 2026-12-25 without rivers. The slope wear was fitted to our whole erosion, rivers included, so with rivers on part of the wear counts twice. Order 6, mean of six planets, one run each (`runs/balance`, `tools/balance.py`):

  | | Land % | Mean height km | Old / active ground over 2 km, M km² | High land km | Crust, M km³ |
  |---|---|---|---|---|---|
  | Rivers off | 21.6 | 0.98 | 9.1 / 4.6 | 4.1 | 7,864 |
  | Rivers and valleys 0.25 | 19.5 | 0.73 | 2.2 / 4.0 | 3.6 | 7,554 |
  | + Argand 0.6 | 20.2 | 0.81 | 3.9 / 4.4 | 3.6 | 7,509 |
  | + Argand 0.8 | 21.1 | 0.89 | 4.7 / 5.1 | 3.6 | 7,478 |
  | + slope wear 0.25 | 20.7 | 0.84 | 3.7 / 5.2 | 3.8 | 7,662 |
  | + Argand 0.6, slope wear 0.25 | 21.3 | 0.89 | 4.0 / 5.8 | 3.8 | 7,645 |
- **Time between two updates (order 8, new balance, 387 My to the end, mean of the last 4 frames, `tools/surface_step.py`):** the river pass is close to settled at 0.2 My. The erosion is not (erosion E-LAKE-08), though both skip ground under water.

  | Update every | Long Coasts: river height / valley depth, m | Rifted Plateau |
  |---|---|---|
  | 0.8 My | 548 / 73 | 510 / 64 |
  | 0.4 | 532 / 82 | 472 / 70 |
  | 0.2 (today) | 529 / 86 | 457 / 76 |
  | 0.1 | 521 / 88 | 445 / 82 |

- **Right angles and straight runs (`tools/turns.py`, 4 planets, order 8):** 2 to 3 % of the steps of a main river turn by 90 degrees; 19 to 21 % of the cells run straight for four steps, 15 to 16 % by chance. Not worth more tuning.
- **Volcanic Chains is thin by its recipe, not by the balance:** its crust is hardly squeezed. Order 6, two runs each, last 90 My, `tools/chains_speed.py`: `--drive-speed` 0.45 (today) / 0.7 / 1.0 / 1.4 gives active high ground 0.3 / 0.5 / 1.1 / 5.1 M km² and land 10 / 12 / 13 / 13 %. At 1.0 and more the blocks join and the island chains fade. Order 8, one run each, 0.45 against 0.7: active high ground 0.19 -> 0.35 M km², mean height 0.64 -> 0.75 km, land 14.0 -> 13.9 % (no gain, unlike order 6), chains kept. **0.7 for the remake (the author, 2026-12-28).** Undo: 0.45.
- **New balance against the old one, order 8, four planets, rivers and valleys 0.25 in all (`runs/family`, `tools/family_compare.py`, picture `runs/family/compare.png`; mean of 7 frames over the last 90 My).** Old = `--wear=0.5 --argand=0.45`, new = `--wear=0.25 --argand=0.6`, chance = new with Argand + 2e-6:

  | Mean of four planets | Old | New | New, chance run |
  |---|---|---|---|
  | Land % | 22.2 | 24.3 | 24.3 |
  | Mean height km | 0.81 | 0.95 | 0.88 |
  | Old high ground M km² | 4.8 | 6.7 | 6.2 |
  | Active high ground M km² | 4.3 | 6.1 | 4.3 |

  Sure: about 2 points more land on all four planets (1.5 to 3.1), and somewhat more old high ground (0.2 to 3.8 M km²). **Not real: more active mountains.** The gain of Inland Sea (9.4 -> 16.8) was luck: the chance run gives 9.7.
- **Open:** the defaults; valleys are one cell wide.
- **Undo:** `--river-valleys=0`. River wear alone differs from C-SURF-08 by the eight ways.

---

### [C-SURF-06] `SlowProcesses` Cadence Sweep & `SavedFrame` Decoupling (`Fixed` · 2026-12-26)
- **Symbols / Files:** `Timeline.hpp`, `k_SurfaceUpdateMy`, test C10
- **Bug 1 (Coupled saves):** Until 2026-12-26, every saved frame triggered a slow update, so `--capture-every-my=0.7` moved 5% of land at o5 / 200 My. Fixed by making `SavedFrame` strictly read-only.
- **Bug 2 (Basin fill knobs):** At 1 My `SlowProcesses` intervals, crust drifted beneath stale basin targets and deposited knobs on wrong cells.
- **Sweep (Rifted plateau, 387–445 My, o8):**

  | `k_SurfaceUpdateMy` | Knobs / Mkm² filled | Total fill (Mkm³) |
  |---|---|---|
  | `3.0 My` | 5.1 | 23.5 |
  | `1.0 My` | 3.5 | 16.7 |
  | `0.2 My` (chosen) | 0.07 | 12.7 |
  | `0.1 My` | 0.00 | 12.1 |

  Full o8 run takes ~11 minutes at `0.2 My`. Pre-2026-12-26 hero planets do not reproduce bit-for-bit under the new cadence.

### [C-SURF-07] Wear Factor Under the Steepness-Power River Law (`Measured` · 2026-12-27)
- **Symbols / Files:** `WearStepCS`, `--wear`, `PlanetErosionPatch --stream-n`
- **Finding:** On eight regions of 5 km cells without ice, 2 to 5 My, the fitted factor fell from `1.37` to `0.72 /My` when the erosion went from the linear law (`K` 1.4e-5) to power 2 (`K` 4e-6). So the default `--wear=0.5` is now about "as in our erosion".
- **Limit:** A first estimate. The original fit used 1.25 km cells and runs up to 22 My; that refit is still to do.

### [C-SURF-08] River Wear on High Ground (`Default 0.25` · 2026-12-28)
- **Symbols / Files:** `SphereRivers.*` (`SolveRivers`, `MakeRiverLaw`), `WearStepCS`, `Sphere.RiverWear`, `k_WearPerReliefMy`, `k_RiverSteepnessKm`, `--river-wear`, `test_rivers.cpp`, `tools/rivers_o6.py`, `rivers_measure.py`
- **Symptom:** Broad old plateaus. On eight planets at order 8, 54 to 98 % of the ground over 2 km had not been squeezed for 150 My. Wear follows the step to the next cell, so a flat top hardly wears.
- **Idea:** Ground wears with its height above the river under it. The river is as steep as it must be to cut as fast as that ground wears (the river law of our erosion, power 2).
- **Result (o6, 6 planets, provinces on, no sinking roots, last 90 My; "off" and "one" also with a nudge for chance):**

  | | Off (2 runs) | 0.5 | 1 (2 runs) |
  |---|---|---|---|
  | Old high ground, M km²: Rifted plateau / Inland sea / Long coasts / Restless | 7.1 / 19.4 / 5.2 / 23.0 | 1.9 / 2.3 / 1.0 / 1.3 | 0.4 / 0.7 / 0.2 / 0.5 |
  | Active high ground, M km², same planets | 0.7 / 11.6 / 7.0 / 6.3 | 0.9 / 8.3 / 5.0 / 4.1 | 1.0 / 7.7 / 4.5 / 2.0 |
  | Width of ground over 2 km, km | 801 / 1,159 / 1,033 / 1,458 | 525 / 828 / 783 / 613 | 360 / 643 / 649 / 419 |
  | Land, % | 24 / 34 / 21 / 26 | 20 / 29 / 20 / 23 | 18 / 27 / 17 / 19 |

  Volcanic chains hardly changes; Broken Shield loses the most land (18 -> 10 %). High land (99th percentile) falls by 0.9 to 1.5 km at 0.5 where it was high; Volcanic chains keeps its height. The crust loses 0 to 7 % at 0.5.
- **Quarter strength (0.25):** old high ground 2.8 / 6.1 / 2.8 / 5.5 M km², active 0.7 / 10.5 / 5.7 / 4.8, land 23 / 31 / 20 / 24 %. Most of the gain for a small part of the cost.
- **The author, 2026-12-28:** Too strong; plateaus are an important part of the geometry. The one to keep is the exported range of planet 804129517 (26 N 137 E): two ranges of 8.2 km that are squeezed now, 250 km apart, and a floor of 7.3 km between them, last squeezed 73 My ago. The floor is a closed basin, 0.4 to 0.8 km deep. Full river wear would take 0.9 to 1.0 km of rock per My from the ground round it, because the routing lets every basin overflow.
- **Closed basins, built 2026-12-28 (`--river-closed-depth-km`, 0 = all closed):** a basin without an outlet is the base level of the land that drains into it. Distance inland is no good test: this range stands beside the sea, the unloved plateaus of Restless reach 1,950 km inland. Those have 0 to 8 % closed basin (`tools/altiplano.py`).
- **CORRECTION:** the 0.9 to 1.0 km per My above is wrong for the floor. `WearStepCS` never wears a basin cell, also when the basin overflows. Only the slopes round it wear.
- **Closed basins on that range (0.25, its real order 8 surface, river wear alone: no squeeze, no fill; `tools/basins_range.py`):** the floor falls from 7.64 to 7.32 km in 25 My when basins overflow, to 7.55 when closed; in 50 My to 6.50 and 6.80. The ranges fall from 8.28 to 7.3 and 7.4 km. The shape differs more than the floor (`runs/basins/range.png`): after 25 My the overflow case is one flat slab, the closed case still has two ranges with a floor between them. The basin is lost when its rims have worn down to the floor.
- **Closed basins at o6 (`runs/basins`, 6 planets, each with a nudge; `tools/basins_measure.py`):** old high ground, M km², off / overflow / closed: Rifted plateau 5.5 / 2.3, 3.6 / 3.2, 3.5; Inland sea 18.4 / 5.4, 10.6 / 10.0, 10.1; Long coasts 5.3 / 3.1, 2.9 / 3.3, 3.0; Volcanic chains 1.4 / 1.4, 1.5 / 1.3, 1.4; Broken Shield 3.3 / 0.1, 0.1 / 0.1, 0.1; Restless 20.9 / 6.4, 6.9 / 7.3, 7.8. The effect is inside or near the noise, and the big slabs still go. Closing only basins over 0.2 km deep gives the same (3.0, 11.9, 2.1, 1.3, 0.1, 6.3), so small pits do not protect slabs. ("Off" is one run here, the same bits as `runs/rivers/*/off`; the table above gives the mean of two runs.)
- **No valley with either rule:** river wear lowers the land round a river, never the bed of the river in its own cell. On the same range the water leaves in the north-west; after 25 My the gap there is 0.4 km deep with closed basins, 0.1 km with overflow (`tools/basins_outlet.py`).
- **Trial outside the program, not built (`tools/basins_notch.py`, `runs/basins/notch.png`):** basins overflow, and large rivers also cut their own cell with the river law, times the share of the cell that is valley. It cuts a deep valley into the range from that same corner. After 10 My the lowest ground there is 2.2 / 2.0 / 1.8 km for valleys of 1 / 3 / 10 km (at 100,000 km² of drained land), the mean 7.3 / 7.0 / 6.2 km from 7.8 (today's rule 7.5). 10 km is too strong. No squeeze and no fill; the widths are guesses.
- **Open:** (a) land goes under the sea: worn rock leaves at the trenches, water stays the same; (b) every basin overflows, so a dry plateau like Tibet is not protected: needs the climate; (c) 0.15 per My is from memory (Ahnert 1970); (d) cost, before C-SURF-09: at order 8 the routing adds 64 ms of CPU to each update (a run of 15 My: 27.7 -> 34.0 s). The rest of the slow update takes about 65 ms: basins 33, sea level 11, copies of readbacks 8, ocean flood 6 (uProf, Profile build). (e) only order 6 so far.
- **Undo:** `--river-wear=0` gives the same bits as before. To remove it: `SphereRivers.*`, `test_rivers.cpp`, `RiverWearKey` and its buffer, the two constants, the option, `RiverWearIn` in `Bindings.slang` and the `rate` line of `WearStepCS`.

---

### [C-SURF-11] What Makes the Shelves Wide (`Measured` · 2026-12-28)
- **Files:** `tools/shelf_runs.py` (runs), `shelf_width.py`, `arc_shape.py`; test program `bin/shelftest` (two constants from the environment; the source was put back)
- **Question (the author):** does the way we fake subduction make our continental shelves so wide?
- **Order 8, five planets, coast to water 0.3 km deep, active / quiet coast:** 54 to 69 / 81 to 99 km. Earth, to the shelf edge: 31 / 88 km (Harris 2014, second hand). One cell is 25 km, so part of the 31 km is out of reach.
- **Order 7, three planets, one change each. Active / quiet km, then crust under water (% of the planet), land %:** today 96 / 130, 13.3, 27.8; no crust lost at the trench 95 / 133, 13.7, 28.2; three times the loss 95 / 129, 12.9, 27.5; no mud on margins 88 / 106, 8.7, 24.5; sharp starting coasts 95 / 129, 13.2, 30.0; Argand 0.3 98 / 149, 17.0, 26.8; no arcs - / 118, 13.9, 26.8. One run each, so 1 to 2 points can be chance.
- **Reading:** mud makes about a third of the drowned crust, but it holds up land too. No tested dial makes active coasts narrow. Not tested: mud that sinks at active coasts, a trench that moves away and opens a basin behind the arc.

### [C-SURF-14] Rain From the Share of Sea (`In the earthlike recipe at 1, default 0` · 2026-12-30)
- **Symptom:** with 0.1 to 0.2 oceans the continents wore away (46 to 81 % of the crust in 445 My, mud fix on). The wear had the full rain of an earthlike planet.
- **Law:** rain = (share of the planet under water / 0.71) to the power `--rain-from-sea`. It scales the slope wear, the river wear and the water in the rivers, not the waves. 0.71 is Earth, where the wear laws were measured. The power 1 says that rain goes with the area that evaporates.
- **Hook for a climate:** `RainField` holds one value per nested cell of `k_RainOrder` (`k_OneRain` = one for the planet); `cell >> Shift` finds it, on the CPU and in `WearStepCS`. A climate replaces `SolveRain` and sets the order. Proof: `k_RainOrder` 5 under a mesh of order 6 gives the same 37 fields as one value. A coarse grid has steps at its borders; nothing smooths them yet.
- **Order 6, 445 My, 3 seeds, last 3 frames (strength 0 / 1 / 2):**

  | Water (oceans) | Rain at the end | Crust lost % | Continent above the sea % | Land over 2 km % | Highest km |
  |---|---|---|---|---|---|
  | 0.7 (earthlike) | 1 / 0.91 / 0.85 | 6.9 / 6.3 / 5.8 | 34.5 / 35.0 / 34.4 | 10 / 12 / 14 | 5.5 / 6.1 / 6.4 |
  | 0.2 | 1 / 0.59 / 0.33 | 46 / 32 / 19 | 15 / 28 / 38 | 19 / 34 / 58 | 6.0 / 7.8 / 9.4 |
  | 0.1 | 1 / 0.48 / 0.19 | 81 / 56 / 27 | 1 / 16 / 33 | 63 / 80 / 95 | 4.8 / 8.5 / 10.8 |

- **Order 7, earthlike file, strength 1, 3 seeds:** 0.7 oceans lose 6 % of the crust (order 6 the same), 0.2 oceans 43 %, and 25 % with mud at the real shore (C-SURF-13).
- **Smooth green ovals at 0.2 oceans:** mid-ocean ridges that stand dry. Bare floor of 6 to 13 My on average (under water 50 to 58), 0.2 to 0.8 km of mantle swell; without the swell 50 to 83 % of them still stands dry.
- **Tests:** `test_rain.cpp`, two river tests with rain on a coarser grid, C29; C12 and C13 run with rain on. Strength 0: the same bits as before.
- **Undo:** `--rain-from-sea=0`. To remove it: `SphereRain.*`, `RainKey` and its buffer, `RainShift`, `Pending.Rain`, the argument of `SolveRivers`.

### [C-SURF-13] Mud Beside a Low Sea (`Fixed` · 2026-12-30)
- **Symptom:** planets with little water lost most of their continents (order 6, 445 My, earthlike recipe).
- **Cause:** mud settled only on crust over 20 km that lies under the sea. Crust of 20 km floats at -2.4 km. Beside a sea at -2.7 km it stands dry, so there was no room (about 1 million km³, earthlike 70) and the coast's half of the mud left the crust.
- **Fix:** where crust of 20 km would stand above the mud depth, the thinner crust under the sea beside dry crust takes the mud. Negative `WearStep` carries that room from `WearStepCS` to `DenudeSinkCS` and `DenudeDepositCS`. No dial.
- **Order 6, 3 seeds, last 3 frames, before / after:**

  | Water (oceans) | Crust lost % | Continent above the sea % | Land below 0.3 km % |
  |---|---|---|---|
  | 0.7 (earthlike) | 7.3 / 6.9 | 34.5 / 34.5 | 20 / 19 |
  | 0.45, crust 0.36 | 27 / 17 | 26 / 32 | 10 / 16 |
  | 0.35 | 42 / 22 | 24 / 39 | 6 / 14 |
  | 0.2 | 66 / 46 | 5 / 15 | 1 / 2 |
  | 0.1 | 82 / 81 | 1 / 1 | 0 / 0 |

- **First version, too narrow:** mud only beside crust over 20 km. At 0.2 oceans crust far thinner than that stands dry, so the shore lay away from the cells that take mud, and 98 to 109 % of the worn rock left the crust. Now any dry crust counts as the coast; bare sea floor does not.
- **Share of the worn rock that leaves the crust** (law: 50 %; 100 My, no lava), first version / now: order 6: 0.35 oceans 56 / 55 %, 0.2 oceans 98 / 55 %; order 7: 64 / 55 %, 109 / 59 %. At 0.7 oceans 51 % at both orders.
- **Whole histories with rain 1 (C-SURF-14), crust lost, first version / now:** order 6: 0.2 oceans 32 / 23 %, 0.1 oceans 56 / 26 %; order 7: 0.2 oceans 43 / 25 %, earthlike 6 / 6 %.
- **Limits:** the mud goes to all coasts by their room, not to the nearest one.
- **Test:** C28: 55 and 58 % of the worn rock leave the crust with 0.35 and 0.2 oceans; without the fix 107 %, first version 106 % with 0.2.
- **Undo:** remove `DenudeFootRoom` and the negative branch of `WearStepOut`.

### [C-SURF-12] Waves Cut Coasts to the Wave Base (`Trial, off by default` · 2026-12-28)
- **Symbols / Files:** `--wave-wear`, `--wave-rock`, `SphereWaves.*`, `WaveWearIn`, `WaveRetreatOfRock`, `WearStepCS`, `DenudeSinkCS`, `test_waves.cpp`, C23, C24
- **Symptom:** All other wear stops at `k_DenudeFloorKm` (0.2 km above the sea), so dead arcs persisted as smooth ridges and nothing separated live volcanoes with water.
- **Calibration:** Median hard-rock cliff retreat is 2.9 cm/yr, or 29 km/My (Prémaillon et al. 2018, GlobR2C2). `--wave-wear=1` uses 10 km/My, because coasts also rest behind their own shelf and at low sea level. That factor and the 40 km shelter length are choices, not measurements.
- **Trap:** A coast of square cells is a staircase and wore up to 1.57× too fast. The rate is now scaled by π/4, which is right on average and ±25% by coast direction.
- **Same land, 387 → 445 My, order 8:**

  | | Rifted Plateau | Inland Sea | Volcanic Chains |
  |---|---|---|---|
  | Land %, waves 0 / 1 / 3 | 26.7 / 25.6 / 23.7 | 33.5 / 32.7 / 31.2 | 14.6 / 13.4 / 11.4 |
  | Land %, waves 1 by rock | 25.7 | 32.9 | 13.7 |
  | Arc crest unevenness, waves 0 / 1 / 1 by rock | 0.38 / 0.43 / 0.38 | 0.33 / 0.36 / 0.43 | 0.37 / 0.57 / 0.44 |

- **Whole runs, waves 1 plus separate volcanoes vs. family runs:** land 26.6 → 24.0, 33.5 → 30.3, 14.7 → 12.7%; solver never hit its cap. Strength 1 or 3 is still open: 3 gives the most Aleutian-like arcs and removes most dead ones.
- **Speckled coasts (C-SURF-02) did not return:** crust within 20 m of sea level changed by at most 0.1 points.
- **By rock (`--wave-rock`):** Hard, medium, and weak families retreat at 1 : 3.4 : 7.9, normalized to the mean coast (2.0). Arc coasts hold 30–33% arc lava, other coasts 2–13%. Effect on arcs is small and mixed; coasts look more ragged. No measurable cost.
- **Checks:** Waves off and `--wave-rock=0` are each bit-identical to the build before them (37 fields, order 6, 100 My); resume is bit-exact.
- **Limit:** Isostasy is per cell, so 1 km of cut lowers the surface by only 0.15 km; real narrow land rebounds less.

---

## Volcanoes and Island Arcs

### [C-ARC-03] Sinking Plates Pull Their Trench (`Default 0.3` · 2026-12-30)
- **Symbols / Files:** `--slab-pull`, `Sphere.Slab`, `SlabStepCS`, `SlabCommitCS`, `PrepForceCS`, `PrepCellsCS`, C25
- **Symptom:** Seas behind arcs were 0.03 to 0.30 times as deep as the open sea. Real ones (ETOPO1 at our cell size): Ryukyu 0.20, Japan 0.57, Kuril 0.60, Izu-Bonin 0.79, Mariana 0.90; Andes 0.
- **Tried first, in a 1D strip of the crust law:** pull without mantle drag ran away (over 900 km/My). One dial on pull and drag together hardly changed the speed. A 10 times weaker arc changed the width by 3%, so it was left out.
- **Order 7, whole histories, frames from 150 My, dial 0 / 0.3 / 0.6:**

  | | Inland Sea | Rifted Plateau | Volcanic Chains | Long Coasts |
  |---|---|---|---|---|
  | Basin depth / open sea (median) | 0.03 / 0.15 / 0.27 | 0.09 / 0.23 / 0.33 | 0.30 / 0.44 / 0.63 | 0.12 / 0.23 / 0.48 |
  | Arcs with a ratio over 0.4 (%) | 11 / 21 / 33 | 16 / 28 / 41 | 42 / 54 / 66 | 21 / 32 / 59 |
  | Land (%) | 31.9 / 31.1 / 25.5 | 22.9 / 20.1 / 16.3 | 12.7 / 10.6 / 6.2 | 23.0 / 21.2 / 15.8 |

  Older programs with the same physics differ by 0.03 at most in the first row. `0.6` also removes about half of the active arc cells. Four other worlds (small giant, restless, old quiet, two shores) go the same way at 0.3.
- **Bend (rise / chord), arcs with a basin only, as the real ones:** 0.03 to 0.05 with and without the pull, real 0.07 to 0.10 (Izu-Bonin 0). Averages over all arcs (0.00 to 0.04) are not a fair comparison.
- **Rejected, plate free to slip along the coast:** the drag along the trench given back as a force from the last step's velocity. Mean bend 0.036 → 0.038 on four planets, one of them down. Removed.
- **Open, shelf specks at 0.6:** crust of 9 to 28 km grew from 14 to 32% of Long Coasts (19% at 0.3). Cells that cross 20 km inside a shelf count as a margin and get a trench.
- **Checks:** dial 0 is bit-identical (37 fields, order 6); repeat and resume are bit-exact at 0.3; 0 of 16 nudged runs fail; order 8 takes the same time (46 and 45 ms per step at the start of a run).
- **Compatibility:** checkpoints from before have no `Sphere.Slab` block and are refused.

### [C-ARC-04] Ridges Open on Their Line (`Replaced` · 2026-12-30)
- **Symptom:** Wide flat lobes with round ends on the sea floor. `OceanStepCS` reset the floor age (0.45 per My) over the whole 550 km mantle band, so crests lay flat at -3.01 km.
- **Law:** exact line integral of the drive kernel at zero width for the floor motion, and age mixing by the opening. Five hand-set numbers went away, no dial came. 1D strip: crest 1,170 to 310 km wide, the same at orders 7 and 8.
- **Order 7, whole histories, mean of 100 to 400 My, before / after:**

  | | Inland Sea | Rifted Plateau | Volcanic Chains | Long Coasts |
  |---|---|---|---|---|
  | Floor younger than 4 My (% of sea; Earth's age grid 4.0) | 19.4 / 3.4 | 15.6 / 3.0 | 11.0 / 1.9 | 14.0 / 2.9 |
  | Crest width (km) | 801 / 163 | 669 / 156 | 499 / 113 | 634 / 159 |
  | Sea level (km) | -0.40 / -0.62 | -0.72 / -0.90 | -1.30 / -1.49 | -0.99 / -1.19 |
  | Land (%) | 30.5 / 33.0 | 19.8 / 22.2 | 10.9 / 11.6 | 21.9 / 23.3 |

- **Cost:** order 8, 44.7 to 45.8 ms per step (two runs each, spread 1.6).
- **Limits:** the floor moves faster than the land beside a young ridge, so the floor at the coasts of a rift sea is younger than the sea. The outline of rift seas stays oval.
- **Tests:** C26 (floor younger than 4 My / younger than 16 My: 0.18; the old law gives 0.55). C9 counted old land that had drifted onto a sea cell as new (126 cells, 44 % older than 12 My); it now follows the rock back. C20 needs 50 filled cells, was 100 (now 97).

### [C-ARC-05] No Trenches on Dry Land (`Fixed` · 2026-12-30)
- **Symptom:** thin blue cuts all over the land of a planet with 60 % continental crust and 0.35 oceans of water. They followed the river valleys.
- **Cause:** crust of at most 20 km counted as sea floor. Here the sea is at -3.4 km, and crust of 20 km stands dry at -2.75 km. Worn valley floors got trenches up to 3.8 km deep, and the steps beside them wore faster.
- **Fix:** `IsSeaFloor`: crust of at most 20 km whose ground, without its trench, lies under the sea. `OceanStepCS` and `SlabStepCS` ask it, so arcs, forearc loss and margin mud also stay at real coasts. No dial.
- **Order 7, 445 My:** cuts that lie under the sea 45 to 9 %. Three normal planets: 0 to 2.6 % of their trenches stood on dry ground before; land changes by 0.3 to 0.9 points, V-cycles at most 32 as before.
- **Rejected:** distance to thin ocean crust. Real trenches lie up to 350 km from it, half of the wrong ones less than 200 km.
- **Limits:** a planet without water gets no trenches and no arcs. The crust that wear takes (mean 21.4 to 9.4 km here) is the same: that is the wear law beside a very low sea.
- **Test:** C27; without the fix 31 % of the thin land away from the sea has a trench, with it 0.7 %.

### [C-ARC-06] Coast Ranges From Trench Sediment (`1 in the earthlike recipe, default 0` · 2026-12-31)
- **Symptom:** the mean cut inland from our trenches (order 8, seed 7177) has its volcanoes 350 km in and 1.1 km high, as the Cascades (1.4 km), but no coast range and no trough. `ForearcSinkCS` only took crust away.
- **Rejected:** each continent shares its sediment over all its trenches, by speed. All fast coasts got the same, an even rim; one short trench got 578 km²/My (others about 20). The author's idea replaced it: the mantle decides where the sediment goes.
- **Traps:** in `LandFlood` a cell of the shelf has a receiver; only sea floor drains to itself. Sediment left on shelves was half of it. Small trapped seas collected up to 79 km of sediment, so closed seas get none.
- **Height, order 8, trench coasts, highest ground 100 to 225 km in, 10 / 50 / 90 %, share over 4.5 km:** off -0.9 / 0.4 / 3.2 km, 0.1 %; no limit -0.4 / 1.9 / 4.6, 10.2 %; limit that fades over the whole height -0.7 / 0.7 / 3.2, 0.3 %; limit that fades over its last quarter (kept) -0.5 / 1.3 / 3.2, 0.1 %.
- **Order 7, 8 seeds, 300 to 445 My, F = 1 against 0:** land +1.2 ± 0.5 points, crust over 45 km 3.1 to 3.6 %, ground near trenches over 0.5 km high 29 to 38 %. Arc islands unchanged.
- **Limits:** the trough is often shallow. Guesses: fan width, size of a closed sea.
- **Test:** C37, `test_sea_mud.cpp`. With 0 the planet is bit for bit the one without it (37 fields, order 7).

### [C-ARC-07] Quiet Coasts Need a Push (`40 in the earthlike recipe, default 0` · 2027-01-01)
- **Symptom:** every continent has a rim of mountains. A plate sank under 54 % of our ocean coasts at any moment. Earth has 105,000 km of passive margins and 53,000 km of convergent boundaries (Bradley 2008), so at most a third, because some of those boundaries lie in the open sea.
- **Why physical:** most trenches of the last 100 My started near older ones, and forced (Crameri et al. 2020). `Sphere.Slab.w` already remembers the plate under a coast, so no new state is needed.
- **Order 7, 8 seeds, 200, 400 and 445 My, extra push 0 / 24 / 40 km/My:**

  | | 0 | 24 | 40 |
  |---|---|---|---|
  | Coast where a plate sinks (%) | 54 | 40 | 30 |
  | Highest ground beside a trench, median (km) | 1.23 | 1.44 | 1.60 |
  | The same beside a quiet coast (km) | 0.69 | 0.57 | 0.45 |
  | Coast with ground over 2 km (%) | 19.8 | 19.0 | 17.8 |
  | Land (% of the planet) | 35.0 | 34.3 | 33.2 ± 0.5 |
  | Arc islands, 300 to 445 My | 9.3 | 7.8 | 6.9 ± 1.0 |

- **Order 8, seed 7177, 40:** active coast 54 to 31 % (mean of four times); cuts with a coast range and a second range 60 to 58 %.
- **Rims that are left (order 7, 200, 400, 445 My):** a shore has a rim if its highest ground within 250 km stands over the ground 350 to 800 km behind it by half the mean height of the land. Earth (ETOPO1 in our cells) 27 % of the shore, ours 52 %, with 40 km/My 42 %. Of those rims 48 % stand over a living trench, 35 % are arcs that died less than 150 My ago. Coasts without an arc have as few rims as Earth's.
- **Causes taken away (4 seeds, from 44 %):** half the arc lava 35 %, no arc lava 27 %, rivers as in nature 35 %, but those take land over 2 km from 12.3 to 2.8 % and flood low land.
- **Limits:** rims of old trenches stay until they wear away. Fewer arc islands. Not measured: whether a trench starts again outside a plateau that has docked.
- **Trap:** `quiet ? 0 : a * b` inside a sum changed the rounding (a fused multiply-add was lost), and the planet with 0 drifted from the old one by 10 My. Choose the input of the product instead.
- **Test:** C38. With 0 the planet is bit for bit the one without it (37 fields, order 7, 40 My).

### [C-ARC-08] Arcs Rest and Flare Up (`1 in the earthlike recipe, default 0` · 2027-01-01)
- **Symptom:** every trench built the same wall of lava along its whole coast, so continents got borders of mountains (numbers in C-ARC-07).
- **Nature (abstracts only):** arcs of the Americas add 70 to 90 km³ per km per My in flare-ups and under 20 in lulls, over tens of My, and neighbouring stretches do not go together. Our even arc gives about 30 everywhere: the amount fits, the evenness does not.
- **Rejected, a pattern that stands still over the planet and changes in 50, 150 or 500 My:** rims 44 to 42 or 43 %, no change to the eye. Coasts drift through it, so within 200 My every stretch gets its turn and the wall fills in.
- **Kept:** the volcanoes carry the pattern along. Stretches of 1,000 km made short beads, 2,000 km longer ranges.
- **Order 7, 8 seeds, 200, 325, 445 My (Earth in the same cells):**

  | | Even arcs, no quiet coasts | Even arcs | Uneven arcs | Earth |
  |---|---|---|---|---|
  | Length of an unbroken rim, half of all rims in longer ones (km) | 2,800 | 2,480 | 1,940 | 1,870 |
  | Continents with a rim on over 60 % of their shore (%) | 15 | 10 | 4 | 0 |
  | Shore with a rim (%) | 50 | 42 | 39 | 27 |
  | Land (%) | 35.2 | 33.6 | 33.0 | |

  Land over 2 km and the highest ground stay. Arc islands 6.9 to 5.6 ± 0.8 (chaos alone ± 1.4).
- **With half the arc lava on top (4 seeds):** shore with a rim 40 to 38 %, land over 2 km 12.6 to 11.3 %.
- **Left:** the share of shore with a rim is still above Earth's. Taken away one at a time (4 seeds, from 40 %): no coast ranges 37, no arc lava 27, neither 24 %.
- **Cost:** none to see at order 8 (303 and 300 s for a history). Checkpoint version 9: older ones are refused.
- **Tests:** C39, `ArcsRestAndFlareUp`, `StretchesKeepTheirLavaOnTheWay` (fails when the pattern stands still). With 0 the planet is bit for bit the one without it (37 fields, order 7, 40 My).

### [C-ARC-01] Separate Volcanoes for Arcs and Hotspot Chains (`Trial, off by default` · 2026-12-28)
- **Symbols / Files:** `--arc-groups`, `--hotspot-groups`, `SphereVolcanoes.*`, `VolcanoLavaIn`, `ArcStrengthAt`, `ArcGrowthAt`, `VolcanoMagmaHead`, `PrepCellsCS`, `test_volcanoes.cpp`, C21
- **Symptom:** Arcs were smooth, symmetric ridges about 155 km wide; hotspots made one wide pile per pulse.
- **Real arcs (Wikipedia volcano lists; 13 entries filled in from memory):** Groups stand 52–67 km apart (Aleutians) and 45–67 km (NE Japan), with spread/mean 0.33–0.48 (1 = random). Half of the volcanoes lie within 16–19 km of the front, 95% within 40 km (Aleutians) or 80 km (Japan). Random placement with a 40 km minimum distance reproduces this.
- **Versions, same land from 387 My, crest unevenness at 445 My (Rifted Plateau / Inland Sea / Volcanic Chains):**

  | Version | Change | Unevenness |
  |---|---|---|
  | v0 | Even band | 0.25 / 0.25 / 0.32 |
  | v1 | Separate volcanoes, 5–15 My lifetime, 60% of the lava | 0.30 / 0.24 / 0.31 |
  | v2 | Volcanoes persist as long as the arc; broad hotspot shields | 0.32 / 0.29 / 0.36 |
  | v3 (kept) | 85% of the lava in volcanoes | 0.38 / 0.33 / 0.37 |

  Compare on the same land only: in whole runs the continents drift apart, and that difference looks like an improvement.
- **Hotspot cone shape:** v1 cones (30 km, exponential) were needles that hit the lava height limit and wasted most of the supply. Straight-sided shields (120 km from vent to foot) raised the median new island on Volcanic Chains from 1,900 to 14,600 km² (Hawaii's Big Island: about 10,000).
- **Trap 1, spacing:** An isotropic 40 km distance put one volcano per 22 km of arc, because they stacked behind each other. Distance now counts along the arc.
- **Trap 2, solver:** One- or two-cell piles thicker than `RuptureKm` are 10,000× stiffer than the crust beside them and broke 5–7 of 16 nudged starts. A lava pile now takes the strength of its thinnest neighbor: 0 of 16 fail.
- **Trap 3, height limit:** Measured from sea level, lava filled the gaps between volcanoes and made walls. It is measured from the seafloor. New hotspot volcanoes start by distance (140 km), since a fixed time interval made walls on slow crust.
- **Checks:** Off is bit-identical (37 fields, order 6, 100 My); resume is bit-exact; older checkpoints load with no volcanoes.
- **Limit:** Order 7 has about one arc volcano per cell, so groups resolve from order 8 on.

### [C-ARC-02] Hotspots Erupted on Both Sides of the Planet (`Fixed` · 2026-12-28)
- **Symbols / Files:** `IslandShapeU`, `MantleDepositCS`, C22; present since `36c7caa8` (2026-12-18)
- **Cause:** The island footprint is measured in the tangent plane at the plume, where the antipode also projects to distance 0.
- **Fix:** Skip cells with `dot(r, p) <= 0`. Hotspot cells with a twin on the far side: 54% → 0% (C22, order 6).
- **Consequence:** Planets simulated between those dates have twice their intended hotspots. A recipe that relied on them needs more plumes (`--drive-hotspots`, capped at 24) or a higher `--hotspot-frequency`.

---

## Markers, Terranes, Checkpoints, and Refinement

### [C-MARK-01] `peak_damage` 35× Bug & Marker Slot-Order Nondeterminism (`Fixed` · 2026-12-24 / 2026-12-26)
- **Symbols / Files:** `Sphere.Damage`, `OrderTiedMarkersByContent`
- **Bug 1 (`peak_damage`, 2026-12-24):** Markers read `Sphere.Damage` (which stores $T \cdot D$) directly as $D$, inflating readings ~35× and saturating half of land at the cap (corrupting rift eruptions, lowest metamorphic grade, and shelf sediment classification).
- **Bug 2 (Tie-break determinism, 2026-12-26):** Markers that rounded to identical ~0.4 m positions broke ties by atomic slot index, causing last-digit drift on o8 averages (and diverging whole small runs when ties were forced). Fixed with content-hash tie-breaking (`OrderTiedMarkersByContent`); reversing slot order produced bit-identical output across 34 fields × 90 frames at o8.

### [C-MARK-02] Marker Validation Checks & Terrane Cleanup Metrics (`Verified` · 2026-12-24 / 2026-12-26)
- **Symbols / Files:** `SeedTerraneIds`, `WeldSmallTerranes`, test C11
- **Marker checks:**
  - `worn_km` vs. frame-reconstructed wear (old law): mean `2.0` vs. `2.0 km`, correlation `0.94` in low-motion crust (`--erosion-d` excluded).
  - `cold_strain` on tracked crust: median ratio `1.01` (5 My) to `1.06` (425 My) vs. reference rule.
  - `rock_uplift` vs. Lagrangian height change + wear inland: correlation `0.80`, slope `1.03` (old fixed-cell Eulerian diff in patch tool had correlation `0.24`, slope `0.19`).
  - `land_my`: agrees with 150 My walk-back on 97% of land (o6).
- **Terranes (2026-12-26):** Replaced coarse straight-bordered grid-block initial terranes with curved ~1600 km craton blocks, increased runtime new-crust province window from 4 My to 20 My (eliminating thin margin strips), and welded pieces `< 10,000 km²` on save. o7 at 445 My: IDs dropped `887 → 453`, single-cell fragments `983 → 210`, all other fields bit-identical.

### [C-MARK-03] Uneven Ocean Plateaus at the Start (`Changed` · 2026-12-31)
- **Symptom:** `SeedTerranes` placed near circles of 320 to 500 km radius. One of 90 could still be seen as a round bay at 445 My.
- **What they do (order 7, 8 seeds):** half dock by 31 My, 68 of 80 by 100 My; at 445 My none is loose. Without them only the basalt on land changes, 7.4 to 6.5 %.
- **Fix:** each is stretched 1 to 3.5 times at the same area, its border bent in waves of about 500 km. 10 of them change no measure of the map beyond chance. 24 give 10 ± 3 % more coast and less land over 2 km (13.0 to 10.6 %); not taken.
- **Effect:** every start changes, so older checkpoints are refused.

### [C-CKPT-01] Checkpoint Block Audit & Order 8→9 Refinement Check (`Verified` · 2026-12-26)
- **Symbols / Files:** `SphereCheckpoint.hpp`, `SphereRefine.hpp`, tests C12, C13
- **Checkpoint audit:** Zeroing each serialized block individually changed the resumed planet for every block except `Host.RiftEvents` (which is only logged to `summary.json`). Note: sea state, basin targets, and flexure are only exercised when resuming *between* `SlowProcesses` updates. o8 Rifted plateau stopped at 252 My matched all 34 fields × 90 frames bit-for-bit.
- **Refinement check (Rifted plateau, split o8→o9 at 430 My, run 15 My):** 99.6% land/sea agreement, 51 m RMS land elevation difference, max elevation 4.58 vs. 4.57 km. Coasts and scarps sharpened; interior of old wide ranges stayed smooth (half of inland o8 cells had `< 7 m` child relief).

### [C-SLICE-01] Offline `continuum_slice.py` Erosion Prototype (`Superseded` · 2026-12-08)
- **Symbols / Files:** `scripts/continuum/continuum_slice.py`, `scripts/planet_slice.py`, `slice_params.json`
- **History:** Early offline CPU prototype using `fastscapelib` (GPL-3.0, ~6 min for 1024 px) to sanity-check erosion on an ROI cut from raw frames (`--dump-raw-window=76,86`, 19 MB/frame at o8). Used Eulerian $\Delta T \cdot (1 - \rho_c/\rho_m)$ uplift, fractal coast noise, and smoothstep rock blends (`K = 4e-6`, `kd = 1.5 m²/yr`, MFD 1.1, 3 My). Superseded by `PlanetPatchExtract` + `PlanetErosionPatch`.

---

## Velocity Solver and GPU Performance

### [C-MG-01] Removal of Pseudo-Transient Solver (FastIceFlo) (`Replaced` · 2026-12-25)
- **Symbols / Files:** Legacy `PtCellGradCS`, `PtEdgeTractionCS`, `pt_iters_*`
- **Symptom:** Accelerated pseudo-transient iterations (Sandip, Raess & Morlighem 2024) doubled per HEALPix order: `384`, `1376`, `> 2048` at orders 5, 6, 7 (Earth 150 My), hitting cap at o7 and diverging at o8. With $n = 3$ rheology it converged only in early steps on 400 km grids (agreeing with BiCGStab to 0.02 of 19 km/My). Code removed; `Pt` symbol prefixes remain.

### [C-MG-02] Galerkin Multigrid vs. Rediscretized Coarse Grids (`Replaced` · 2026-12-07)
- **Symbols / Files:** `mg_sphere_proto.py`, `mg_galerkin_proto.py`, `GalRapCS`, `MgCoarsenCS`
- **Problem:** Rediscretized coarse operators stalled within 5 My on 5 of 6 `noise_earth` seeds at o6 whenever the 260× brittle-crust viscosity jump lay along ragged coasts. Earlier prototype findings on `mg_sphere_proto.py`: CG stalls at o7 (non-symmetric tangential correction) so BiCGStab is required; piecewise-constant transfers cost ~1.5× more iters/order than bilinear; majority-land coarsening dropped small islands/slivers and stalled o8 Earth at 190 My (fixed by "any child is land").
- **Float64 prototype sweep (`noise_earth` seed 6, o6 stalled state, iters to `1e-3`):**

  | Coarse-level scheme | Iterations |
  |---|---|
  | Rediscretized (old) | 43 (with blow-ups) |
  | Rediscretized, geometric/harmonic coarse viscosity | diverges / worse |
  | Rediscretized + rigid-body modes per land piece | 41 |
  | Lu et al. 2025 (diagonal only, step 0.5) | 14 |
  | Galerkin, normalized restriction, point Jacobi L0, 8 coarsest sweeps | 80 (diverges) |
  | Galerkin, $R = P^T$, block Jacobi 0.7, 8 coarsest sweeps | 10 |
  | Galerkin, $R = P^T$, block Jacobi 0.7, 30 or 100 coarsest sweeps | diverges |
  | Galerkin, $R = P^T$, $\ell_1$ block Jacobi, order-1 direct solve | 16 |
  | **Galerkin, $R = P^T$, block Jacobi 0.5 or 0.7, order-1 direct solve** | **7** |
  | Same, block Jacobi 0.85 | diverges |

- **Key lesson:** Iterative block Jacobi diverges as a coarsest solver on Galerkin matrices, necessitating the order-1 direct inverse.
- **GPU verification (2026-12-07, `1e15` drag):** `spin_pole` o6: `1.0` iter/step; `noise_earth` seed 6 o6: `4.5` mean (`8` max); `g2_earth` o7 500 My: `4.1` mean (`8` max; was `13.0` / `34`), $T_\text{max}$ `48.39` vs. `48.40 km`.

### [C-MG-03] $\ell_1$ Block Jacobi for Indefinite Coarse Blocks (`Fixed` · 2026-12-08)
- **Symbols / Files:** `GalSmoothInvCS`, `scripts/continuum/gpu_vcycle.py`, `gal_block_report.py`
- **Symptom:** o8 `noise_earth` seed 6 diverged at step 1065 (190 My, residual `6.4e3` after 200 iters).
- **Root Cause:** Four brittle cells (8–9 km, $C$ at floor) bordered two 430× stiffer cells; bilinear prolongation coupled stiff rows into a non-symmetric level-1 diagonal block with negative symmetric eigenvalue (`-1.7` vs. `70.9`), causing plain block Jacobi to amplify error.
- **Fix:** Add row off-diagonal $|a_{ij}|$ sums to diagonal blocks ($\ell_1$ Jacobi, Baker et al. 2011, weight 1.0).
- **Evidence:** Float64 replay (`gpu_vcycle.py`): block Jacobi 0.5 took 18 iters with jumps; $\ell_1$ 0.5 took 7; $\ell_1$ 1.0 took 5. o7 seed 6 500 My: mean `5.6`, max `15` iters (was `4.7` mean, `30` max), 21.2 s vs. 19.9 s.

### [C-MG-04] BiCGStab Tail, Viscosity Memory, and Restart Sweeps (`Tuned` · 2026-12-16)
- **Symbols / Files:** `--mg-max-iters`, `--bicg-restart`, `--edot-tau-my`, `solver_steps.csv`
- **Baseline (`s41` dispersed, $n=3$, gain 1.25):** o7 (674 steps): p50/p90/p99 `6/8/12`, max `22`. o8 (2581 steps): `7/10/14`, max `33` (at 1.7 My). Tail occurred in first 7 My settling and isolated single steps (33.6, 51, 252 My). Lagged $n=3$ viscosity caused ~half the tail ($n=1$ o7 max was `12`). Initial residual `0.5–1 |f|` even from warm start due to high-contrast operator sensitivity.
- **Sweep (o8 `s41` 400 My, Profile, cap 80):**

  | Trial | Mean iters | p99 | Max | GPU ms/step (solve) | Wall |
  |---|---|---|---|---|---|
  | Base (`edot-tau 0.65`, restart 10) | 7.33 | 14 | 33 | 83.3 (62.9) | 338 s |
  | `--edot-tau-my=1.3` | 7.43 | 14 | 23 | 84.1 (63.6) | 340 s |
  | `--edot-tau-my=2.6` | 7.60 | 15 | 43 | 85.5 (65.0) | 344 s |
  | `--bicg-restart=20` | 7.29 | 13 | 28 | 83.0 (62.5) | 337 s |
  | `--bicg-restart=1000` (none) | 7.31 | 14 | 29 | 83.1 (62.6) | 337 s |

- **Decision:** Keep `--edot-tau-my=0.65` (non-monotonic), raise default `--mg-max-iters=80` (safety margin; `tau=2.6` would fail at 40), and set `--bicg-restart=20` (restarting every 10 added ~2 iters).

### [C-MG-05] GPU Solver Optimization Progression (`Measured` · 2026-12-07 to 2026-12-17)
- **Symbols / Files:** `GalAssembleL0CS`, `CellNbrs`, `GalToFrameCS`, `GalResidualCS`, `GalPackHalfCS`, `GalSweepCS`, `GalApCS`, `GalRapCS`, `GalInvertCS`
- **Initial Nsight GPU Trace (2026-12-16, o8 `s41` step ~16 My, base clocks, 9 BiCGStab iters, ~157 ms GPU time):** 95% GPU busy, 1.3 ms barriers in 217 ms, ~8 ms host round-trip idle, DRAM-bound (85–97% long-scoreboard stalls, 80–90% DRAM peak):
  - `MgSetupProbe` (26 colors × 2 axes × 5 passes): 260 dispatches, `34.5 ms`
  - `MgSetupRapL1`–`L7` + setup: 36 dispatches, `13.4 ms`
  - BiCGStab (2 V-cycles/iter): 208 dispatches/iter, `9.3–9.9 ms/iter` (L0 smoother 38%, L1 27%)
  - `SmoothEdot` (162 sweeps at o8, scales $4\times$/order): `18.3 ms`
  - Rest (transport, markers, prep): ~50 dispatches, `4.3 ms`
- **Step-by-step Release gains (o8 `s41` 400 My, BARKBOX; note ~10% day-to-day clock drift on BARKBOX, so compare same-day builds):**
  1. **Probe baseline (2026-12-16):** `345.0 s` (`134 ms/step`).
  2. **Direct L0 assembly (`GalAssembleL0CS`):** `263.2 s` (`-24%`, `102 ms/step`). Setup L0 `34.5 → 2.6 ms`. Matched probe blocks within `5e-7` row scale at o6/o8 (`10.2M` entries, `61k` pairs > 100× contrast; `2e-5` coarse). Note: probe buffers must not be declared in direct mode (unused buffer triggers `VUID-VkBufferCreateInfo-None-09500`, hidden by `--dump-groups`).
  3. **Precomputed neighbor table (`CellNbrs`, `CellNbrW`, `CellLandCS`):** `216.8 s` (`84 ms/step`). `SmoothEdot` dropped `18.3 → 1.8 ms` (`113 → 10 us/sweep`) because working set shrank `110 → 37 MB`, fitting inside 4080's 64 MB L2. Step-0 solve bit-identical (42 buffers); 1.7% atlas pixel rounding drift at 400 My.
  4. **Coarse frame coords (`GalToFrameCS`) + 8-lane CSR vector residual (`GalResidualCS`, `WaveReadLaneAt`):** `180.7 s` (`70 ms/step`). L1 residual `226–289 → 117–130 us` (35% → 92% DRAM BW); iter `9.07 → 6.96 ms`.
  5. **16-bit row-scaled blocks (`GalPackHalfCS`) + assembled L0 + fused sweep (`GalSweepCS`, removing `GalUpdateCS` and later matrix-free L0 smoother on 2026-12-25):** `167.0 s` (fp16 coarse) → `154.4 s` (assembled L0) → `146.0 s` (`56.6 ms/step`, fused sweep; L0 residual `320 → 212 us`; iter `6.96 → 5.35 ms` unfused). At o7, assembled L0 was slightly slower (`4.35 s` vs. `3.97 s` / 100 My) because matrix-free L0 already fit in L2.
  6. **Two-pass `R A P` (`GalApCS` + `GalRapCS`, 2026-12-17):** `-9.7%` same-day (`161.4 / 160.5 s` one-pass vs. `146.1 / 144.2 / 145.4 s` two-pass); `R A P` `11.85 → 5.41 ms/step` (L1 `6.38 → 1.38 + 1.78`, L2 `3.41 → 0.82 + 0.61`). Cut index compares from ~830/thread to ~52 + ~120 (`ApBlocks` scratch ~180 MB at o8 L0; flat contribution list would need >600 MB / 163M entries). Matched one-pass within `1.2e-6` (L1) to `3e-5` (L7). Earlier 2026-12-07 o7 `R A P` rewrite cut step time `25 → 1.5 ms` (`11.5 → 3.9 s` / 100 My); `GalInvertCS` pre-inversion cut o7 100 My `3.9 → 3.53 s` (`0.19 ms` × 2/iter → few us).
- **Profiling caveat:** `RHI_GPU_TIMERS_ENABLED` is `0` in Release (`gpu_timers: compiled out`). Profile timers undercount (~13% blocks uncollected, `MgSetupGroup` credited to solve). Use `capture_runner --mode gputrace --trace-start-submits 1500 --trace-submit-count 30` for accurate splits.

### [C-MG-06] Reverted GPU `RunIf` Loop & Host Round-Trip Measurement (`Reverted` · 2026-12-16 / 2026-12-17)
- **Symbols / Files:** Loom `RunIf`, `vkQueueSubmit`
- **Tried:** Predicating N BiCGStab iterations per submit under Loom `RunIf` with a GPU convergence flag to eliminate host round-trips.
- **Symptom:** Matched step-for-step, but slower: o8 `136.6–138.0` vs. `130.5 ms/step` (+72% on predicated solve passes), o7 `24.7–27.0` vs. `20.2 ms/step` (+14%). Code reverted.
- **Round-trip measurement (2026-12-17):** Gap between 5 ms o8 submits was `0.94 ms` (`0.27 ms` host `Tick` + `0.67 ms` driver/OS `vkQueueSubmit` latency; ~7–8 ms/step total). Mapped host readback without transfer copy changed nothing (`140.4 / 136.2 s` vs. `137.4 / 136.5 s`). Closed as acceptable.

### [C-MG-07] Stale Multigrid Setup Divergence (`Fixed` · 2026-12-07)
- **Symbols / Files:** `SphereMgSetup.cpp`
- **Symptom:** Rebuilding the Galerkin hierarchy every 2 steps diverged on the first stale step (o7: level-6 correction `8.7e4`, level-0 `2e12` after one V-cycle).
- **Cause:** Coefficients change up to 26%/step and brittle transitions jump $C$ by ~260×, leaving stale diagonal smoother blocks vastly undersized. Setup must run every step.

### [C-MG-08] `BindByName` Graph Migration Verification (`Verified` · 2026-12-17)
- **Symbols / Files:** `Bindings.slang`, `SphereGraph.cpp`
- **Change:** Migrated all sphere passes to `BindByName`, cutting explicit binds from 255 to 87.
- **Evidence:** o6 30 My with `--dump-raw` bit-identical across 24 data files; zero `LM1xx` diagnostics; o6 `--validation=full` clean in direct and probe modes. (`ParameterBlock` reflection with `BindByName` tags was not yet tested here.)

### [C-MG-09] Two-Step Chebyshev Smoother (`Fixed` · 2026-12-28)
- **Symbols / Files:** `k_GalSweepOmegas`, `GalFirstSweepCS`, `GalSweepCS`
- **Problem:** The l1 smoother is safe but weak. Its error factors lie in 0 to 1 at strength 1.0, so the middle of the range fades slowly.
- **Idea:** From a second agent's review (author's request): give the two sweeps of a pair the strengths of a Chebyshev polynomial. No extra matrix reads.
- **Sweep (order 8 from 387 My, 1.5 to 2 My, mean iterations per step):**

  | Strengths | Inland Sea | Rifted plateau | Long coasts |
  |---|---|---|---|
  | 1.0 / 1.0 | 7.28 | 9.87 | 8.67 |
  | 1.1 / 2.4 on level 0 only | 5.06 | 7.47 | 6.50 |
  | **1.1 / 2.4 on all levels** | **4.56** | **6.60** | **6.00** |
  | 1.1 / 2.8 on all levels | 4.83 | 6.53 | 6.00 |
  | 1.1 / 2.0 on all levels | 5.06 | 6.93 | 7.11 |
  | 1.1 / 2.4, one pre-sweep on level 0 | 5.94 | 8.27 | 8.11 |

- **One pre- and one post-sweep on level 0 at 1.4:** 8.57 and 10.10 iterations. Fewer matrix reads per iteration, more iterations: about even.
- **Whole histories:** Order 7, four planets, old program against new: mean iterations 7.5 → 5.6, 9.9 → 7.4, 10.9 → 8.2, 9.9 → 7.3 (25% fewer), most 43 → 24, 27 → 22, 33 → 25, 35 → 23. Land within 0.3%, mean crust within 0.06 km. 0 of 16 nudged runs fail.

### [C-MG-10] GMRES and a Symmetric Matrix, Prototypes (`Measured` · 2026-12-28)
- **Symbols / Files:** `build/planetgen_captures/tools/{solve_dumps,gmres_proto,gmres_round,fe_proto}.py`, `--dump-groups`
- **Method:** float64 replay of seven real solves with the GPU's own matrices of every level. BiCGStab in the replay needs the V-cycles of the GPU on usual steps (10, 10, 14). V-cycles to `1e-3`, all with right preconditioning:

  | Solve | GPU BiCGStab | GMRES(16) | IDR(4) | CG on finite elements |
  |---|---|---|---|---|
  | order 8 Inland Sea / Rifted plateau / Long coasts, 388 My | 10 / 14 / 10 | 8 / 11 / 9 | 11 / 17 / 15 | - / 15 / - |
  | order 7, hard: Inland 88 My / Chains 65 / Rifted 7 / Coasts 1 | 48 / 48 / 40 / 46 | 14 / 22 / 23 / 32 | 21 / 23 / 29 / 35 | 13 / - / 57 / 53 |

- **BiCGStab loses its way in 32-bit:** Inland 88 My needs 24 V-cycles in float64, 34 with 32-bit vectors and 16-bit blocks, 48 on the GPU. GMRES(16) needs 14 each time.
- **Finite elements (idea of the second agent: bilinear quads around the cell corners):** exactly symmetric, 8.9 blocks per row in place of 13, a rigid turn makes 3 to 7 times less false force, velocities within 1.5 to 4% (rms) of ours. It needs no fewer V-cycles, and more on hard steps, with CG and with GMRES. The estimate of 5 to 6 per step did not hold.

### [C-MG-11] GMRES on the GPU, and Two Numbers per Vector (`Fixed` · 2026-12-29)
- **Symbols / Files:** `SphereMgGmres.cpp`, `Gmres.slang`, `GalSweepCS`, `MgXMid`, `k_GmresSize`
- **Reason:** Reliability (author's decision). BiCGStab loses its way in 32-bit (C-MG-10), and stopped at its own running estimate of the residual, never at the true one.
- **The floor of 32-bit:** The first version asked for a true residual of `1e-3` and needed 160 to 400 V-cycles at order 8. The true residual stops at about `2e-3`, because rounding the velocity to 32-bit alone makes `1.4e-3` to `1.8e-3` (float64 replay, `tools/gmres_floor.py`). It is one part in `1e7` of the velocity, so it does no harm. The check therefore allows the tolerance plus a bound for this rounding.
- **V-cycles, whole histories at order 7 (BiCGStab with C-MG-09 → GMRES), mean and most:** Inland Sea 11.1 → 8.6, 48 → 32; Rifted plateau 14.8 → 11.2, 44 → 31; Volcanic chains 16.5 → 12.0, 50 → 32; Long coasts 14.6 → 10.8, 46 → 32. Land within 0.5 points, mean crust within 0.13 km.
- **Checks:** 0 of 16 nudged runs fail (most V-cycles 58 → 31); repeat and resume bit for bit, also with another guess of the steps; a planted fault (the update left out) stops the run.
- **Time (RTX 5080, order 8 from 387 My, `tools/loop_time.py`):** whole step 40 to 43 ms before and after, because the GPU now waits for the side thread (39 ms of CPU work per step, 15 ms of waiting). With `--surface-delay=0`, Inland Sea 70 → 67 ms and Rifted plateau 75 → 68 ms; GMRES alone 72 and 71.
- **Memory:** 16 + 16 kept vectors, about 200 MB at order 8.
- **Trap:** `CopyBufferContents` copies the whole source, so a readback buffer needs the full size also for a few numbers.

### [C-MG-12] The Smoother Divided by Almost Zero on Tiny Islands (`Fixed in part` · 2026-12-30)
- **Symbols / Files:** `GalSmoothInvCS`, `k_GalMinSmoothShare`; tools `build/planetgen_captures/tools/seed_*.py`, `guard_bits.py`
- **Symptom:** 1 seed in 100 of the earthlike recipe stopped in the first steps with residual inf (4478, with the softer crust of before too). So did the low end of `Patchwork` with 12 blocks (seed 606, step 10).
- **Cause:** three hard, thick cells with four thin ones hang together as an island. On levels 1 to 3 its own 2x2 block is negative (for example [-4, -23; -45, -21]). It cancels the l1 sum, the smoother block is almost singular, and one V-cycle multiplies the error by 1e15.
- **Ruled out:** the exact matrix of each island has only positive eigenvalues; matrices in 32-bit and 64-bit behave alike; hard crust is 1e5 times stiffer than thin crust in healthy seeds too; a start from rest needs more V-cycles, not fewer.
- **Fix:** where the determinant of the smoother block is at most 0.4 of the product of its two row sums, the block is the row sums alone. In 12 solves healthy blocks have 0.57 and more, the harmful ones 0.25 and less.
- **Results:** 4478 and 606 with 12 blocks solve (most V-cycles 96 and 77). 0 of 100 seeds fail, was 1. Ten whole histories of healthy planets keep their bits (37 fields, orders 6 and 7).
- **Solved by C-MG-13 (checked 2027-01-01, C-STAB-01):** slow solves that stop just above the tolerance at step 1 (seeds 3590 and 3923 with `--start-craton-isolation=0.2`, 3923 with 12 blocks), and one at 182 My (seed 202, 20 hotspots, 5 floods per wave, residual 0.022). GMRES(32) in place of 16 (trial, reverted) solves two of the first three.
- **Stiffer crust makes hard solves harder.** Most V-cycles on 24 seeds, first 10 My, order 6:

  | Earthlike (argand 0.25, span 4) | Argand 0.4 | Span 3.5 | Mantle speed 0.8 | Before (argand 0.6, span 3.5, speed 0.8) |
  |---|---|---|---|---|
  | 304 | 112 | 112 | 240 | 78 |

### [C-MG-13] The Matrix Made Energy Where Crust Is Thin (`Replaced` · 2026-12-31)
- **Symbols / Files:** `Corner.slang`, `BuildCorners`, `GmresStats::Powers`, C30 to C33, `test_corners.cpp`; tools `dry_replay.py`, `dry_fe.py`, `dry_same.py`, `coast_try.py`, `sheet_ends.py`, `collapse.py`, `tiny_numbers.py`
- **Symptom:** 3 of 9 nearly dry planets (0.1 oceans, order 7) stopped after 396 to 444 My. The exact solution of their matrix has 583 to 4,000 km/My in a small patch of 9 km crust. So more rounds or a longer GMRES memory would accept a wrong velocity.
- **Cause:** the edge form is not symmetric. At coasts and jumps of stiffness its symmetric part has negative eigenvalues (-10 to -1,100), in healthy solves too: the sheet makes energy. The average $(A + A^T)/2$ is no way out: it is indefinite, and GMRES fails on a healthy step.
- **Fix:** elements round the cell corners, each a sum of squares.
- **Coast rule, measured on a round continent (order 7 against 8):** error 0.5 % with free bars, 0.7 % with bars that resist a turn, 1.6 % with edges; false force of a rigid turn 0.004, 1.1 and 2.8 times the drag.

  | | Edges | Corners |
  |---|---|---|
  | The three dry stops, order 7 | fail | at most 64 V-cycles |
  | 100 seeds, first 3 My, order 6, most V-cycles | (304 on 24 seeds, C-MG-12) | 144, none fails |
  | Starts 3590, 3923 with isolation 0.2 | fail | 48, 80 |
  | Mean V-cycles, order 7 and 8 (25 to 30 My) | 16.4, 16.1 | 13.0, 13.2 |
  | Wall time, order 8, 25 My | 15.1 s | 12.5 s |
  | Forces in the sheet against heat of its strain, worst step | 100 % apart | 1e-6 |

- **Where the old form made energy** (7 solves of 2 earthlike histories, `leak_where.py`; half the power of a cell's four edges below zero): 79 % of it in the 7 % of crust cells beside the jump in stiffness at the rupture thickness (9 km), mostly where thin crust slides along (61 %) or closes on (18 %) crust of 20 to 35 km. The open shoreline 1 %, crust over 50 km 0 %. It is 4 to 18 % of the heat of the strain. Drag pays most of the push, which hid it.
- **Smears of thin crust in the ocean are not a fault of the solver:** 9.7 and 10.0 % of the planet with the old and the new form (order 7, 3 seeds). They shrink with the cell: crust of 3 to 20 km, over 300 km from crust over 25 km, covers 6.0, 2.0 and 1.2 % at orders 6, 7 and 8 (3 seeds, last 4 frames). About 80 % is stretched continent. No trench takes crust under 20 km (`ForearcSinkCS`). Tools `smear_see.py`, `smear_sheet.py`.
- **Controls keep their meaning:** both ends of all five, 3 seeds, order 6, 66 whole histories: crust lost, land, high land and highest point agree within the spread of the seeds. Each planet is another one.
- **Weight and moving crust (C32):** crust loses 13 % (order 6) and 7 % (order 7) more height energy than the weight does as work, so none is made. At order 5 the first steps of a violent collapse (1.4 My each) break this: the flow is held too long.
- **Order 8:** 3 whole histories finish, at most 48 V-cycles. **Not done:** MSVC. The strain rate that softens the rock still comes from the cell gradient (`PtCellGradCS`).
- **Old form removed (2026-12-31):** `PtEdgeTractionCS`, `GalAssembleL0CS`, `SheetKind` and `--sheet`. Same bits as `--sheet=corners` before (5 planets, order 6, 37 fields, 445 My).
- **Undo:** none by flag. The last commit with both forms is `57cacd4c`.

### [C-SURF-15] Zero Over Zero on Dry Sea Floor (`Fixed` · 2026-12-31)
- **Symbols / Files:** `DenudeSinkCS`, `DenudeDepositCS`, C33; tools `nan_scan.py`, `nan_where.py`
- **Symptom:** the stored `mafic` had values that are not numbers, up to 218,000 over a run at 0.1 oceans, and a few on earthlike planets. Only cells without crust.
- **Cause:** wear scales the rock mix with crust after over crust before, 0 / 0 where bare floor stands dry. The next step cleans it (`max(NaN, 0)` is 0 on this GPU, but no rule says so).
- **Fix:** no crust, no rock mix.
- **Seen on the way:** no denormals in any stored field, but traces of crust shrink to 1.2e-38, where this GPU rounds to zero. Another GPU may keep them.

### [C-SURF-16] Mud Stays at Home (`Fixed` · 2026-12-31)
- **Symbols / Files:** `SphereMud.*`, `Sphere.MudShare`, `SeaState.z`, `DenudeSinkCS`, `DenudeSinkFinishCS`, `DenudeDepositCS`, C34, `test_mud.cpp`; tools `roi_lib.py`, `roi_past.py`, `take_away.py`, `pieces.py`, `mud_ab.py`, `c20_seeds.py`
- **Symptom:** a track of hotspot islands became a smooth ribbon, 300 km wide and 25 km thick, that folded up in mid-ocean ("wormtrack"). 48 % of the crust round it was mud.
- **Cause:** the margins shared the worn rock of the whole planet by their room alone. A drowned ridge far from land got as much as a coast.
- **Proof before the fix (order 7):** without hotspots the ribbon is gone; without wear it is a thin film.
- **Fix:** each piece of crust keeps its own mud; what a full one leaves goes to others that shed mud themselves. No new number.
- **Trap 1:** letting a full piece lose its mud cost a nearly dry planet 31 % of its crust in place of 26.
- **Trap 2:** the CPU sees the room after the step has filled it, so it cannot say how much mud finds no place. Only the GPU can.
- **Result (order 6, 3 seeds, old and new):** earthlike crust lost 6.7 ± 1.7 and 7.2 ± 1.3 %, land 34.1 and 34.8 %; nearly dry 26.3 ± 1.3 and 28.2 ± 0.5 %, land 25.5 and 25.2 %. C34: mud on plateaus without land 7.73 and 0.10 km.
- **Order 8, seed 7177, whole history:** mud on loose pieces of crust 43 and 16 % (last 3 frames), islands under 0.3 M km2 47 and 35, land 32.4 and 32.7 %. The ribbon is a faint chain. One seed: the planets part over the history.
- **Limit of C20:** its entry condition, the deepest basin fill, went from 5 to 4 km, because the new history has 4.9. C-SURF-17 changed it again.
- **Undo:** no flag. Without `updateMud` the shares stay at 1 and the old law is back.

### [C-SURF-17] Dotted Pits on Shelves (`Fixed` · 2026-12-31)
- **Symbols / Files:** `OceanStepCS`, `k_ForearcFlag`, `IsForearc`, `UnifiedElevationKm`, `SphereVolcanoes.cpp`, `SphereMud.cpp`, C35; tools `dotted.py`, `dotted_trial.py`, `dotted_laws.py`, `shelf_trench.py`, `c20_why.py`
- **Symptom:** single cells 0.7 to 1.5 km deeper than the shelf round them, in rings and fields, more of them on finer grids. All three reviewers saw "dotted dark rings". Height only; the crust is smooth there.
- **Causes:** (1) `OceanState.y` holds the trench depth on sea floor and a margin flag on land. Land that thinned under 20 km had its flag of 1 read as 1 km of trench. (2) Each cell at 20 km of crust beside thicker crust got a trench, also with no sea floor near. (3) A coast that moves ran over its old trench.
- **Fix:** the flag is below zero, land that thins starts as new floor with no trench, and the thinnest crust beside the cell limits the depth at once.
- **Tried and left:** fading the trench with the cell's own crust loses 60 % of the real trenches, because most lie on the blurred crust of the coast. Two laws from the slope of the crust keep the dots.
- **Result (order 6, C35):** trench on thin places of shelves 1.29 and 0.14 km; the deepest tenth at coasts starts at 3.28 and 3.18 km.
- **Order 8, seed 7177, whole history:** pits deeper than 0.3 km with no crust under 15 km beside them 337 and 9. What is left are trenches: lines beside deep sea, a little beaded.
- **Cost:** the shallow groove halfway down wide margins goes too. A trench at the foot of a wide slope would be a law of its own (sea floor pass).
- **Tests made sharper:** C20 looks at fill over 3 km (was 2): transport blurs fill more than the rock mix, and thin fill broke the bound by up to 0.8 km on 2 of 4 planets. Its old fault, planted again, is 15 km over. C29 counts from 4 My, because each run starts with the rain of Earth: 6 % off, was 14.
- **Undo:** no flag.

### [C-PERF-01] CPU and GPU Balance of a Step (`Measured` · 2026-12-28)
- **Case:** Order 8, Inland Sea from 387 My, one run alone, all volcano and wave dials on: 116 ms/step (107 with them off; volcanoes +7, waves +1, rock +1).
- **GPU idle 29%** (Nsight Graphics GPU Trace, 4 steps). GPU time: solver iterations 47%, solver setup 16%, flexure 15%, lower crust flow 8%, markers 4%, edot smoothing 3%, other 9%.
- **`SlowProcesses` is the bubble:** 121 ms per update, every 2.3 steps (temporary stopwatches):
  - 42 ms waiting for the GPU, about 20 of them flexure (130 sweeps of 155 us).
  - About 76 ms CPU work with the GPU idle: flood and basins 23, rivers 16, elevation and sea level 12, connected ocean 7.5, volcanoes 6.5, waves 5.6, other readbacks 5.
- **Solver:** 52 ms/step.
- **Two runs at once:** about 205 ms/step each, only 13% more total throughput.
- **Nsight Systems** needs admin rights and inflates CPU time (176 ms/step). Use its timeline for the pattern, not for durations.
- **Untested ideas:** Run the CPU part beside the GPU and apply it one update later (estimate: 266 → 187 ms per 2.3-step cycle); fewer flexure sweeps.

### [C-PERF-02] DRAM Traffic of Bending, Crust Flow and V-Cycle (`Fixed` · 2026-12-28)
- **Case:** As C-PERF-01, warm shader cache, one run alone.
- **Cause:** Most passes wait for memory (long scoreboard 80 to 97%), not for arithmetic. `FlexureStepCS` ran at 93% of peak DRAM with 19% L2 hits, because it went through `CellEdges`, `EdgeCells`, `EdgeNormalLen`, and `EdgeMidDist`.
- **Steps:**

  | Change | ms/step |
  |---|---|
  | Before | 122 |
  | Bending reads `CellNbrs` and `CellNbrW` (155 → 14 us per sweep, L2 hits 99%); crust flow in one pass that skips cells without flow (232 → 16 us per substep) | 101 |
  | First pre-sweep from zero without the matrix (`GalFirstSweepCS`) | 91 |
  | Fused BiCGStab passes, as in the climate solver | 90 |

- **Results:** The first two rows change rounding only. After one step thickness differs by 2e-5 km; after six steps the runs are as far apart as with Argand nudged by 1e-6. The fused passes give the same bits.
- **Compiler:** Lodestone cooks with `-fp-mode fast`, the SPIR-V has no `NoContraction`, and all block helpers are inlined. The driver can fuse multiply and add by itself, so `mad` by hand has nothing to add.
- **What is left on the GPU (4 steps, 213 ms):** level 0 sweeps 18% (88% of peak DRAM, 20% L2 hits; vectors are `float4` where `float2` in the cell frame is enough), `MantleDriveCS` 5% (arithmetic: 84% SM, `sincos` per cell and source), `GalAssembleL0CS` 5% (adds into the buffer in place of registers).
- **Trap:** The first run after a shader change compiles shaders. `tools/solo_time.py` needs a warm-up run, or a slow start looks like a fast step (it showed 69 for 101).

### [C-PERF-03] Slow Processes Beside the GPU (`Fixed` · 2026-12-28)
- **Symbols / Files:** `SphereSurfaceUpdate.cpp` (`SurfaceUpdate`, `SideThread`), `SphereRunner.cpp`, `--surface-delay`, `Pending.*` checkpoint blocks
- **Problem:** C-PERF-01: the GPU was idle while the CPU did about 76 ms of work every 2.3 steps.
- **Fix:** One thread does that work on data that it owns. Its result acts exactly one slow update (0.2 My) later. One atomic says whose turn it is. One packet is enough, because the main thread takes the old result before it hands over new data.
- **Results (order 8, Inland Sea from 387 My, one run alone, `tools/loop_time.py`, middle of 3):** before all of this 116 ms/step; C-PERF-02 91; side thread 56; smoother of C-MG-09 45.
- **Evidence:** `--surface-delay=0` gives the bits of the program before (37 fields, also from an old checkpoint). With the delay, repeat and resume are bit for bit (C10, C12).
- **Ocean rows:** The solver set-up also skips ocean rows (`GalAssembleL0CS`, `GalApCS`, `GalPackHalfCS`), with the same bits.
- **Trap:** `tools/solo_time.py` measures the whole program and gave numbers from 33 to 113 for the same code. `tools/loop_time.py` uses the clock of the step loop and two run lengths.

### [C-PERF-04] Less Work on the Side Thread (`Fixed` · 2026-12-29)
- **Symbols / Files:** `FloodLand`, `FindReceivers`, `SurfaceUpdate::findConnectedOcean`, `SolveSeaLevelForWaterVolume`, `SeaBedBelow`
- **Problem:** With GMRES and the RTX 5080 the GPU waited 15 ms per step for the side thread (85 ms per update, 39 per step).
- **Profile (Nsight Systems with CPU samples, 36 updates, `tools/nsys_side.py`):** flood 22 ms, rivers 19, sea level 12, connected ocean 7.5, volcanoes 6.2, heat rifts 5.8, waves 5.7. 94% is our own arithmetic; the kernel takes 2%.
- **Fixes:**
  1. The flood asks for its eight neighbours in one gather. Most cells have no new one.
  2. The river receivers are found in the order of the mesh, not of the flood, because neighbours are then close in memory.
  3. The connected ocean is the first part of the flood, so its own search is gone. The old search stays for runs without rivers and for planets without an ocean basin.
  4. The sea level comes from Newton's method in place of 40 bisections (10 passes with 15 levels).
- **Results (order 8 from 387 My, `tools/loop_time.py`):** Inland Sea 42 → 34 ms per step with fixes 1 to 3, → 31 with fix 4. With `--surface-delay=0`, 67 → 54 ms, so an update takes about 56 ms.
- **Evidence:** Fixes 1 to 3 give the same bits (37 fields, order 6 for 100 My and order 8 for 3 My). Fix 4 changes the last bits of the sea level.
- **Trap:** Nsight Systems does not find the names in our PDB. `tools/nsys_side.py` looks up the addresses with `llvm-symbolizer`. CPU samples need admin rights.

### [C-PERF-05] Mantle Pass, Land Bits, Readback (`Fixed` · 2027-01-01)
- **Case:** Order 8, seed 606, today's recipe, from 300 My, RTX 5080, `tools/loop606.py` (middle of 3; single runs scatter by 1 to 2 ms).
- **Limit:** the GPU. The side thread needs 15 ms per step (71 per update), the main thread 2.5 (uProf).
- **Fixes:**
  1. `MantleDriveCS` walked through all 405 sources in each cell, with a sine and a cosine per sample point. `MantleAwakeCS` lists the sources that are awake and their points once per step. The inner loop only sums weighted points; `ProjectTangent` at the end takes out the part along r. 4.9 → 2.2 ms in the trace.
  2. The solver passes read `CellCoeff` (16 bytes) to ask for land. `LandBits` has one bit per cell and level. Ocean cells are zeroed once per step (`MgClearOceanCS`), and the sweeps skip them. 1.6 GB less DRAM traffic per step.
  3. Each slow update kept the GPU empty for about 7 ms: ten fields, one at a time, copy, wait, memcpy. `SurfaceReadback` sends all copies at once, and the side thread does its own memcpys.
- **Results:** 22.6 → 18.8 ms per step (fast4; 18.3 when measured again). Whole run with start-up, 385 steps: fixes 1 and 2 about 29 → 26.2, fix 3 → 25.1.
- **Evidence:** Fixes 2 and 3 keep the bits (37 fields, 40 My, order 7). Fix 1 changes rounding: first difference 5e-7 km, then the runs part as with Argand nudged by 1e-6 (`tools/nudge.py`).
- **Mapped buffers:** all readback and upload buffers stay mapped (`MappedBuffer`, `WriteUpload`), so no map or unmap waits. The graph queue gets nothing for 4.9 ms per update, before 6.1 (`nsys_update.py`). Too small for the loop time: 18.3 ms per step both ways (middle of 5). 37 fields keep their bits.
- **The side thread is nearly the limit too:** it needs 71 ms, and an update comes every 88. In about 4 of 21 updates the main thread waits for it, 1 to 11 ms (`nsys_side.py`). A GPU step under about 15 ms needs a faster side thread: `FloodLand` 17.7 ms, `SolveRivers` 13.4, `SolveSeaMud` 9.3, `UpdateVolcanoes` 8.9.
- **What is left (trace, 17.7 ms per step):** 566 dispatches under 30 us take 4.0 ms, 116 of 30 to 100 us take 7.0. Level sweeps 4.5 ms (59% of peak DRAM, 78% occupancy), about 530 dispatches under 20 us, 3 ms together at 8 to 19% SM throughput (small levels), `MantleDriveCS` 2.2. Copies and uploads of an update, about 2.6 ms with an empty queue.
- **Traps:** GPU Trace runs at 2,292 MHz, a normal run at 2,950. `action_profile` names a very short dispatch after its neighbour, so count steps by dispatches over 100 us. Nsight Systems (2026.5) loses the start of many batches: use submits and waits. CPU samples need admin rights (`sudo`).

### [C-PERF-06] Packed Frame Weights, and What Does Not Overlap (`Fixed` · 2027-01-01)
- **Case:** As C-PERF-05. Traces of five programs (`tools/tr.sh`, `trace_cycle.py`).
- **Where a V-cycle goes (order 8, 726 us in the trace):** level 0 425, level 1 143, levels 2 to 6 151, direct solve 8.
- **Fix, packed weights (`PackTurn`):** `GalFrameW` had a 2x2 matrix for each of four targets, 64 bytes per cell. A frame change is almost a pure turn, so (cos, sin) times the weight in two 16-bit numbers is enough: 16 bytes. Transfers and R A P read the same numbers, so the coarse operator stays exactly P^T A P. Transfers of level 0: 115 → 59 us per V-cycle. VRAM 7.7 → 6.9 GB per step. **18.4 → 17.8 ms per step** in the clean run of the final program (17.5 to 17.8 across runs).
- **Evidence:** It changes the preconditioner, not the equations. V-cycles on 8 seeds, order 6, 60 My: mean 13.485 with both, the same most on each seed (`tools/cycles.py`). Drift as with Argand nudged by 1e-6 (`tools/nudge.py`).
- **Kept, same bits, gain inside the noise:** restriction entries in 4 bytes, not 8, and read eight at a time; `GalBottomCS`, one dispatch in place of nine (37 → 31 us per V-cycle).
- **Tried and taken out:**
  - A pass that loads the tables of the small levels into the cache: +10 us per V-cycle, no level faster. The small levels do not wait for DRAM.
  - Idle waves of `GalBottomCS` that load the matrices early: no change.
  - `GalInvertCS` with 1,024 threads and half the barriers: no faster (about 0.3 ms).
  - `GalInvertCS` first in the set-up, to hide it behind other work: 885 → 950 us, because the next pass waits for it at a barrier.
- **Open then, done in C-PERF-07:** at the end of the set-up one workgroup (`GalInvertCS`) runs for 0.29 ms per step while the other SMs wait. About 0.56 ms of passes before it (`GalSmoothInvCS`, `GalPackHalfCS` of all levels) do not depend on it. They cannot overlap: a sequence chains its passes, one level each, and each read of an earlier write gets a barrier of its own (`NeedsOf`).
- **Traps:**
  - The GPU launches the waves of the next dispatches early and parks them at their first instruction. The stall reason is `THDBAR`, and they count in the occupancy. `action_profile` named small dispatches after them; it now leaves them out.
  - Counters of dispatches under about 5 us are those of the neighbours.
  - Do not add up durations to find idle time. `trace_gaps.py` and `trace_slices.py` show what runs in a stretch.

### [C-PERF-07] Parallel Scopes in the Solver Set-Up (`Fixed` · 2027-01-01)
- **Case:** As C-PERF-05. Times from traces, from the end of `MantleDriveCS` to the first `CornerForceCS`, two steps each (`tools/setup_sum.py`).
- **Before:** 3,404 and 3,379 us.
- **First version:** `GalInvertCS`, then the smoothers and 16-bit copies of all levels in one scope: 3,262 and 3,301 us.
- **Now:** 3,243 and 3,235 us.
  - Land bits of a level beside the coarsening to the next one. Then all norms and clears in one scope.
  - Frame weights of all levels beside the level 0 assembly.
  - Smoothers of level 2 and smaller beside the A P of their level. Those of levels 0 and 1 beside the inversion.
- **Whole step:** 18.2 → 17.9 ms (`loop606.py`), inside the noise of that tool. The trace is the evidence.
- **Checks:** Same bits over 20 My (order 7), 75 unit, 41/41 physics, no validation messages.
- **Why not the full 0.29 ms of the inversion:** it takes 290 us alone and about 650 us beside the large smoothers. It is one workgroup, and waves of the other passes fill the rest of its SM. It still runs alone for about 180 us at the end.
- **Traps:**
  - Workgroups start in declaration order. A scope removes the wait for the last waves of a pass. It does not mix two full passes.
  - In the first version, the passes of level 2 and smaller started only after the inversion ended, although no barrier was between them. Cause not known.
  - A scope is one level: a long pass cannot run beside a chain of short ones (`ArcPropagateCS`, the small A P and R A P).
- **Not done:** `OceanStepCS`, `SeaMudStepCS` and `SlabStepCS` follow each other, but each already reads at the limit of the VRAM (840 to 875 GB/s). Overlap has little to gain there.

### [C-PERF-08] Listed Terms for A P and R A P (`Fixed` · 2027-01-01)
- **Case:** As C-PERF-07.
- **Problem:** Each thread makes one block of a product. To find the terms of its sum, `GalApCS` compared 36 (level 0) to about 108 pairs of a block and a slot, and used about 4 to 6 of them. `GalRapCS` searched one row of A P per restriction entry.
- **Fix:** The pattern depends on the mesh only, so the host lists the terms once. `ApTerms` has 8 bits per term, `RapTerms` 16. `ApEntry` packs the row and the first term into one word. The shaders load four terms at a time.
- **Result in the trace (A P and R A P, all levels, with the smoothers beside them):** 1,920 → 950 us. Level 0 A P 353 → 237, level 1 R A P 545 → 281. Both now read VRAM at about 800 GB/s, so the search was the limit before, and VRAM is now.
- **Whole step:** 18.0 → 17.4 ms (`loop606.py`, three rounds; the ranges overlap a little). The trace has a lower clock, so it shows a larger gain. With rivers and waves off, so that the side thread does not set the pace: 17.4 → 15.9 ms (C-PERF-09).
- **Checks:** Same bits over 20 My (order 7), 77 unit (two new: `test_multigrid.cpp`), 41/41 physics, no validation messages with both assemblies.
- **Cost:** 148 MB more GPU memory at order 8 (about four times that at order 9), and 0.7 s more start time at order 8 (`tools/startup.py`).
- **Limits of the packing:** 2^24 cells (order 10), 64 blocks per row, 256 restriction entries per row.
- **Trap, many programs at once:** about 39 programs can use the GPU at the same time. The next ones crash in `nvoglv64.dll` while the device starts (write to address 0x60). It is not memory: 45 planets of order 4 crash with 36 of 67 GB in use, and 30 of order 7 run with 59 GB and 15.6 GB on the GPU. The program before this change does the same (`tools/crash_many.py`). The physics tests start up to 45 programs when their three groups run together, so run the groups one after the other (`phys.sh`).

### [C-PERF-09] One Wait per Solve (`Rejected` · 2027-01-01)
- **Idea:** The host sends one step fewer than the last solve took, reads the state, sends more, and reads again at the end. 83 % of the solves need more than the first batch, and about 14 % waste V-cycles. Instead: send spare steps that do nothing on the GPU, and wait once.
- **With `RunIf` on each pass of a step:** same bits, but conditional rendering stalls about 3 us at each pass: 865 → 1,065 us per solver step in the trace.
- **With a flag that the V-cycle shaders read:** same bits, about 20 us more per solver step. The trace showed 1.1 ms less per step.
- **In a normal run: no gain.** 17.5 ms before, 17.6 to 17.9 with 0 to 3 spare steps. With rivers and waves off: 15.9 before, 15.8 to 16.2 after. The waits in the traces were mostly an effect of the trace. Taken out. The code is in `tools/skip_steps.patch`.
- **Found on the way:** the main thread waits 2 to 23 ms for the side thread in almost every slow update (`tools/nsys_side.py`). With rivers and waves off (`tools/free_side.py`), C-PERF-08 alone gives 17.4 → 15.9 ms. With them, most of that gain is hidden.
- **Trap:** Do not take GPU idle time from a trace with counters as a gain. Build the change, then measure a normal run.

### [C-STAB-01] Stability Checks Before the Lock (`Fixed` · 2027-01-01)
- **Symbols / Files:** `WearStepCS`, `GpuMgDebugPoint`, `Batch.inl`, `MathDoubleBackendAVX.inl`, C40, C41; tools `volc202.py`, `safe_controls.py`, `ledger_parts.py`, `flow_rounding.py`
- **Seed 202, 20 hotspots, 5 floods per wave** stopped at 182 My with the edge form. With corner elements (C-MG-13) the history ends: at most 80 V-cycles at order 6, 64 at order 7, of 400.
- **Random planets, first steps, today's recipe, all five controls at random:** 88 at order 7 (3 My) and 22 at order 8 (1.5 to 2 My), none stops. Most V-cycles 96 and 80. The hardest solves are steps 0 to 2. Two whole histories at order 8: at most 48.
- **Crust budget, rounding, accepted:** `ledger_rel_err` 2.8e-6 at order 6 to 2.0e-5 at order 8 after 445 My. It grows with the number of steps. Without lava 3e-7, without lower crust flow 6e-7 (order 6). `ChannelStepCS` replayed on a saved order 8 planet: no loss in 64-bit, a steady loss in one direction in 32-bit, about 4e-6 over a history (assuming two substeps). The rest was not traced. 2e-5 is under 1 m of crust.
- **`--wear=0`:** `worn_km` grew to 23 km in 20 My, because `WearStepCS` still counted rivers and waves. Now it finds no wear.
- **`--dump-groups`:** LM501, because a debug copy read the residual before the pass that now makes it. That copy is gone.
- **MSVC:** `std::lerp` of the library calls `std::fma`, and our lanes did not; the memory limit test was one page too strict.
- **Planets keep their bits:** 37 fields, 40 My.

