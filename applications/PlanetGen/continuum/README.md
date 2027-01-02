# PlanetGen Continuum (L0 Tectonics)

`PlanetContinuumSphere` (`sphere_main.cpp`) simulates global plate-scale continental tectonics using a thin-viscous-sheet continuum model on a nested HEALPix sphere. Compute shaders live in `assets/shaders/compute/PlanetContinuum/` (`ContinuumSphere.slang`). It is Stage 0 (L0) of the PlanetGen pipeline, feeding raw frames to [`PlanetPatchExtract`](../patch/README.md) and [`PlanetClimate`](../climate/README.md).

For parameter sweeps, rejected physics experiments, GPU profiling traces, and past bug post-mortems, see [`HISTORY.md`](HISTORY.md).

---

## Quick Start, Dials, and Tests

```powershell
PlanetContinuumSphere.exe --planet=<file> --out-dir=<folder>
```

Running with no extra flags simulates the descriptor's planet at order 8 for 600 My, capturing every 5 My and writing raw frames (~14 GB; pass `--no-dump-raw` to skip raw frames). Without `--planet`, the planet defaults to Earth. Command-line flags override the planet file. Run `--help` to list active dial groups (planet, rock/mountains, volcanic arcs, mantle drive, rifts, and test checks). Fixed internal constants live in `sphere/SphereConstants.hpp`.

### Controls

Most planets need only the `Controls` of the planet file and a seed ([`descriptor/README.md`](../descriptor/README.md)). `ApplyControls` (`sphere/SphereControls.cpp`) turns them into the settings below. A file with a control starts from the earthlike recipe (445 My, `WriteEarthlikeRecipe`), not from the defaults of the table. A setting that the file or the command line names wins. `descriptor/worlds/earthlike.json` has every control at 0.5.

| Control | Setting | 0 | 0.5 | 1 |
|---|---|---|---|---|
| `Land` | `--land-fraction` | 0.28 | 0.46 | 0.74 |
| | `--water-oceans` | 0.85 | 0.7 | 0.5 |
| `Relief` | `--river-wear` (even steps in its logarithm) | 1 | 0.25 | 0.0625 |
| `Patchwork` | `--voronoi-cratons` | 16 | 40 | 80 |
| | `--voronoi-belt-km` | 700 | 560 | 400 |
| | `--voronoi-belt-share` | 0.2 | 0.4 | 0.55 |
| | `--voronoi-mobile-share` | 0.05 | 0.2 | 0.3 |
| `Volcanoes` | `--drive-hotspots` | 3 | 10 | 20 |
| | `--hotspot-frequency` | 0.5 | 1 | 2 |
| | `--lip-scale` | 0 | 1 | 2.5 |
| | `--arc-rate` | 0.5 | 0.85 | 1.5 |
| `Dryness` | times the water of `Land` (even steps in its logarithm) | 2 | 1 | 1/7 |

With one seed, the large continents keep their places from 0 to 1. The number of floods (`--drive-lips`) is not a control, because it uses up the random numbers of the mantle and deals a new map.

### Key Dials

| Flag | Default | Role |
|---|---|---|
| `--planet=<file>` | Earth | JSON planet descriptor ([`descriptor/README.md`](../descriptor/README.md)); embedded verbatim in `raw_frames.json`. |
| `--order=N` | `8` | Nested HEALPix order ($12 \times 4^N$ cells; ~25 km cell width at order 8 on Earth). |
| `--span-my=T` | `600` | Simulation duration in My. |
| `--argand=A` | `0.6` | Dimensionless gravitational-spreading vs. viscous-strength ratio at Earth gravity (min `0.2`). |
| `--wear=S` | `0.25` | Relief-driven denudation multiplier. `0.5` alone is about the wear of `PlanetErosionPatch` at its default river law; the rivers below do the other half, so use `0.5` when they are off. `0` disables wear. Tune together with `--argand`. |
| `--rift-onset=D_w` | `0.15` | Strain-damage softening onset (art dial controlling rift sharpness). |
| `--arc-rate`, `--slab-depth-km`, `--slab-dip-deg`, `--arc-band-width-km` | Earth defaults | Volcanic arc volume and geometry; arcs form at $\text{depth} / \tan(\text{dip})$ inland from the coast. |
| `--drive-cells`, `--drive-wave-my`, `--drive-wave-blend`, `--drive-speed`, `--drive-segment-deg` | `6`, `210`, `45 My`, `1.0`, `15°` | Convection-cell mantle drive schedule and arc segmentation. |
| `--heat-threshold`, `--rift-cooldown-my`, `--rift-speed`, `--rift-radius-km`, `--rift-ramp-my` | `0.62`, `55`, `35`, `260`, `40` | Continental-insulation heat-driven rifting. |
| `--hotspot-scale=S`, `--hotspot-frequency=S` | `1`, `1` | Lava of one eruption pulse, and pulses per time (`1` = one in 22 to 32 My per hotspot). Total lava goes with the product. A lower frequency puts volcanoes farther apart. |
| `--arc-groups=F`, `--hotspot-groups=F` | `0`, `0` | Trial: separate volcanoes for arcs and hotspot chains (`1` = full effect, `0` = one even band per arc and one wide pile per pulse). |
| `--arc-pauses=F` | `0` | Two thirds of the arcs rest while the others flare up, with the same lava in all (`1` = full rests, as in the earthlike recipe, `0` = lava all along). Needs `--arc-groups`. |
| `--plate-drift=F` | `0` | Trial: share of the mantle's push that a continent takes as one stiff plate; the rest squeezes it. Rifts keep their whole push. |
| `--province-spread=F`, `--rock-density-contrast=S`, `--rock-flow-contrast=D` | `1`, `1`, `3` | Rock provinces: how much cratons differ, how much denser basalt is, how much stiffer hot basalt is (powers of ten). All `0`: all rock alike. |
| `--capture-every-my=T` | `5` | Capture interval (read-only; rounds to steps). |
| `--river-wear=S` | `0.25` | Rivers wear ground that stands above them, flat tops too (1 = rate in quiet basins on Earth). |
| `--river-closed-depth-km=D` | `0` | Rivers end in a closed basin at least this deep; shallower ones overflow (0 = all overflow). |
| `--river-valleys=S` | `0.25` | Large rivers cut valleys into their own cells, a way out of high basins too (1 = the full river law). |
| `--rain-from-sea=S` | `0` | A small sea means little rain, so water wears the land less (1 = rain goes with the share of the planet under water, as in the earthlike recipe). |
| `--wave-wear=S` | `0` | Trial: waves wear coasts down to 0.15 km under the sea (1 = 10 km/My in open sea). |
| `--wave-rock=F` | `1` | How strongly wave wear depends on rock type (`0` = all rock alike). |
| `--slab-pull=F` | `0.3` | Share of the weight of a sinking plate that pulls its trench seaward and opens seas behind arcs (`0` = off). |
| `--quiet-coast=V` | `0` | How much more push (km/My) a quiet coast needs to start a trench than a trench needs to go on (`0` = no more, `40` in the earthlike recipe). |
| `--trench-scrape=F` | `0` | Share of the sediment at a trench that is scraped off the sinking plate and lifts a coast range (`0` = off, `1` in the earthlike recipe). |
| `--surface-delay=N` | `1` | The sea, basins, rivers, waves, volcanoes, and heat rifts act N slow updates after the surface that they come from (`1` = their CPU work runs beside the GPU, `0` = the GPU waits). |
| `--no-compress-files` | compressed | Planet archive and checkpoints without file system compression: faster to write, about 2.7 times larger. |
| `--checkpoint-every-my=T`, `--stop-my=T`, `--resume=<ckpt>` | off | Bit-exact checkpointing and mid-run order refinement (`--resume=<oN> --order=N+1`). |

### Verification

- **Integration tests** (Release, ~10 s): `py -3.13 applications/PlanetGen/scripts/continuum/test_tectonics.py` (pass test IDs such as `c1 c3` to filter). Checks crust volume conservation, constant ocean volume, 90° polar rotation transport, direct matrix assembly vs. probe reference, relief-driven wear, passive `SavedFrame` (C10), curved terrane borders (C11), bit-exact checkpoints (C12), order refinement (C13), desert clock (C14), the crust-heat field against its rule (C15), cold thick crust keeping its shape (C16), lava piles as cones that gravity lowers (C17), the weight and strength of rock (C18), the sinking of heavy roots (C19), volcanoes in groups (C21), hotspots that erupt once (C22), waves (C23), waves by rock (C24), the pull of sinking plates (C25), ridges that make floor at a steady rate (C26), no wear at `--wear=0` (C40), `--dump-groups` (C41), and `cold_strain` (C6).
- **C++ unit tests:** `planet_continuum_tests` (`CellSplit`, `MarkerSplit`, span-independent mantle schedule, hotspot frequency).
- **Python reference & solver prototypes:** `applications/PlanetGen/scripts/continuum/` (`mg_galerkin_proto.py`, `gpu_vcycle.py`, `gal_block_report.py`, `make_sheet_video.py`, `plot_shelf.py`).

---

## Technical Layout

| File(s) | Responsibility |
|---|---|
| `sphere_main.cpp`, `sphere/SphereOptions.*` | Entry point and CLI parsing. |
| `sphere/SphereControls.*` | The controls of the planet file: the earthlike recipe and the ends of each control. |
| `sphere/SphereRunner.*`, `sphere/Timeline.*` | Main simulation loop, fixed step sizing, `SlowProcesses` and `SavedFrame` scheduling, captures, and shelf metrics. |
| `sphere/SphereGraph.*`, `sphere/SphereGraphCommon.hpp`, `sphere/SphereGpu.*` | Loom compute graph construction, resource declarations, and GPU dispatch helpers. |
| `sphere/SphereSimPasses.cpp`, `sphere/SphereTransportPasses.cpp` | Rheology prep, strain/damage update, advection, channel flow, denudation, and marker passes. |
| `sphere/SphereMgSetup.cpp`, `SphereMgCycle.cpp`, `SphereMgGmres.cpp` | Galerkin multigrid setup, V-cycle passes, and GMRES velocity solver. |
| `sphere/SphereMesh.*`, `sphere/SphereContinents.*`, `sphere/SphereScene.*`, `sphere/SphereNoise.*` | Nested HEALPix topology, precomputed neighbor tables, `noise_earth` continent and Voronoi craton/belt seeding. |
| `sphere/MantleSchedule.*`, `sphere/MantleSources.*`, `sphere/SphereRifts.*` | Convection-cell schedules, arc segmentation, regularized spherical Green's-function drive, lobate LIP footprints, and heat-driven rifting. |
| `sphere/SphereSurface.*` | CPU `SlowProcesses` updates: exact-volume sea level, priority-flood depressions, basin fill targets, flexure, and desert clock. |
| `sphere/SphereSurfaceReadback.*` | Copies the surface fields to the CPU: the GPU waits for the copies, the side thread does the memory copies. Every readback and upload buffer stays mapped (`MappedBuffer`). |
| `sphere/SphereSurfaceUpdate.*` | Runs the CPU work of `SlowProcesses` on a side thread (`SideThread`, one atomic, no lock). |
| `sphere/SphereMud.*` | Which coasts the mud goes to (`Sphere.MudShare`), updated with `SlowProcesses`. |
| `sphere/SphereSeaMud.*` | Sediment that the rivers bring to the sea floor (`Sphere.SeaMudSource`), and which seas are closed. |
| `sphere/SphereRain.*` | Rain that scales the wear by water (`Sphere.Rain`): one value, or one per cell of a coarser order. |
| `sphere/SphereWaves.*` | Wave strength along coasts and the resulting wear (`Sphere.WaveWear`), updated with `SlowProcesses`. |
| `sphere/SphereArcPauses.*` | Which stretches of the arcs get much lava. |
| `sphere/SphereVolcanoes.*` | List of separate volcanoes, updated with `SlowProcesses`: creation, drift with the crust, removal, and lava per cell (`Sphere.VolcanoLava`). |
| `sphere/SphereFlood.*`, `SphereRivers.*` | CPU `SlowProcesses` updates: one flood of the land (water level, receiver, order) for basins and rivers; river wear |
| `sphere/Checkpoint.*`, `sphere/SphereCheckpoint.*` | Bit-exact checkpoint serialization and start-configuration hash validation. |
| `sphere/SphereRefine.*`, `sphere/CellSplit.*`, `sphere/MarkerSplit.*` | Mid-run nested HEALPix 1→4 refinement (`order N` → `order N+1`). |
| `sphere/SphereConstants.hpp`, `sphere/SphereTypes.hpp` | Tuned physics constants and host/GPU data structures. |

### Loom Bindings Convention

All graph passes bind resources by name (`BindByName`) using the `Sphere.` sequence prefix (`Sphere.L<k>.` inside multigrid level `k`). Shader tags (`SameAs:<root>`, `Access:WriteOnly`) supply keys and access modes automatically. Explicit binds appear only for:

- History reads (`BindFrameStart`), which `BindByName` never performs.
- Ping-pong and per-pass vectors (`SmoothIn`/`SmoothOut`, `VecSrcIn`, `OpXIn`, `SweepXIn`/`SweepXOut`, `ArcA`/`ArcB`, `FlexStateA`, `SmoothA`).
- Buffer aliases (`VelIn` aliases `GmresStep3` in the solver's operator, `Sphere.Vel` elsewhere, and `GalProbeX` in probe mode; `MarkerTileNeedRW` stays explicit).
- Cross-level slots (`Fine<root>In`, `Coarse<root>In`), bound via `bindOtherLevel()` in `SphereGraph` (missing calls fail with `LM103`).

`Bindings.slang` groups slots under reader-only comment headers by update cadence: `[static]`, `[step]`, `[setup]`, `[iteration]`, `[pass]`, and `[frame]`. Pass `--loom-diagnostics` to check for redundant explicit binds (`LM119`).

---

## Core Physics and Math

### Planet Descriptor Scaling

| Descriptor Field | Drives |
|---|---|
| `Radius` | Cell size, distances, mantle source scales, time step |
| `Gravity`, crust & mantle densities | Gravitational spreading, channel flow, flexure, isostasy, denudation |
| `Water`, `Salinity` | Constant ocean water volume |
| `MeanThickness` | Initial continental crust thickness |
| `ElasticThickness` | Lithospheric flexure |
| `Seed`, `ContinentShare`, `LowerCrustFlow`, `HotspotScale`, `HotspotFrequency`, `FloodBasaltScale` | Defaults for `--seed`, `--land-fraction`, `--channel-scale`, `--hotspot-scale`, `--hotspot-frequency`, `--lip-scale` |

- **Argand scaling:** `--argand` specifies rock behavior at Earth gravity and densities. The program scales it by the planet's gravitational spreading force (gravity × crust density × buoyancy) relative to Earth, so one value represents the same rock rheology on any world.
- **Lava height limit:** A pile of hotspot lava stands until its weight passes the strength of the rock: $h = \sigma / (\rho_\text{crust}\, g)$ with $\sigma$ = 110 MPa (`k_LavaStrengthPa`; 4.0 km on Earth, about 10 km on Mars). Deposition tapers from $h$ to $1.5h$. $h$ is multiplied by the footprint (1 at the vent, 0 at the edge), so a full pile is a cone.

### Thin-Viscous-Sheet Rheology and Basal Drag

On land cells, the velocity solve balances basal mantle drag against depth-integrated viscous stress and gravitational potential energy (England & McKenzie 1982):

$$a (\mathbf{v} - \mathbf{U}) = \nabla \cdot \boldsymbol{\tau}(\mathbf{v}) - \nabla \text{GPE}$$

- **Linear sheet stiffness (`PrepCellsCS`):** $C = L_C^2 \cdot \text{th}$, where $\text{th} = \text{clamp}(T / T_0, 0, 1)$ and $L_C$ comes from the Argand number at $T_0$. Multipliers then apply lithospheric trait contrast ($2^{\text{span} \cdot \text{trait}}$), thick-crust softening, and non-Newtonian strain-rate softening ($n = 3$).
- **Coupling length:** With basal drag $a = \text{th} + a_\text{floor}$, the viscous smoothing length $L = \sqrt{C / a}$ is independent of thickness (~1440 km for cratons, ~660 km for normal crust, ~290 km for weak belts at Argand `1.2`). Lowering `--argand` increases $L$ without accelerating orogen collapse.
- **Brittle rupture:** Crust thinner than $T_0 / \beta_r$ ($\beta_r = 4$, `k_RuptureStretchFactor` = 9 km; Perez-Gussinye & Reston 2001) loses ductile stiffness and drops $C$ to the `LMIN^2` floor. It remains in the mesh, conserves volume, and advects nearly passively with the mantle drive.
- **Rift damage memory (`UpdateEdotCS`):** Each cell tracks damage $D \ge 0$ (stored in `Sphere.Damage` as $T \cdot D$ and advected with crust):

  $$\frac{dD}{dt} = \nabla \cdot \mathbf{v} - \frac{D}{\tau_\text{heal}}, \quad \tau_\text{heal} = 62.8\text{ My}$$

  Here $\nabla \cdot \mathbf{v}$ is the areal divergence of the cell itself (`PostSolveStrainCS`), so extension creates a thermal weakening memory ($\ln \beta$ of McKenzie 1978) and compression removes it. `PrepCellsCS` divides $C$ by $30^{\text{smoothstep}(D_w, 3 D_w, D)}$.
- **Freezing lower-crust flow (`ChannelStepCS`, Clark & Royden 2000):** Hot lower crust creeps from thick to thin crust and builds plateaus. The flow freezes as the crust cools. Each cell tracks recent thickening $H = \ln(\text{thickness ratio})$ (stored in `Sphere.CrustHeat` as $T \cdot H$ and advected with crust). Squeezing, arcs, and mantle lava add to it, stretching removes it, and it cools by conduction (`UpdateEdotCS`):

  $$\tau_\text{cool} = \frac{T^2}{\pi^2 \kappa}, \quad \kappa = 8 \times 10^{-7}\text{ m}^2/\text{s} \quad (10\text{ My at 50 km}, 14\text{ My at 60 km})$$

  A cell without flow in two substeps in a row does no work. The hot-layer share is $\text{clamp}(H / \ln(50/35), 0, 1)$, so the layer is full where crust thickened from 35 to 50 km within its own cooling time. The flux scales with the cube of the hot-layer thickness. `--channel-scale` scales the whole flow; there is no separate cooling dial.

### Pull of Sinking Plates (`Sphere.Slab`, `--slab-pull`)

Each cell of an active margin (over 12 km/My, as for arcs) stores the length $S$ of plate that sank under it. `SlabStepCS` turns it into a pull toward the trench and a drag, which `PrepForceCS` and `PrepCellsCS` add to the next velocity solve:

$$F = f\, \rho_m \alpha \Delta T \cdot 2\sqrt{\kappa t / \pi}\; g \cos(\text{dip})\, h, \quad h = \min(S, 2H - S), \quad \text{drag} = 2 h$$

- $f$ is the dial and $t$ is the age of the sinking sea floor (at most 90 My). The drag acts on both faces of the plate, in units of the basal drag. Without it, a torn margin runs away.
- $H$ = 23.4 GPa / $(\rho_m g)$ is the depth of the bottom of the upper mantle. The pull fades to zero while the plate piles up there, so a basin stops by itself.
- A margin that moves takes over the length from the cell behind it. A plate without a trench is lost at its own sinking speed.
- The crust splits where rift damage finds it weakest; nothing places the basin. The drag acts in all directions, also along the coast, where a real plate slips more easily.
- **Depth of a trench (`OceanStepCS`):** up to 3.8 km, times $1 - \text{smoothstep}(0, 20\text{ km}, T)$ of the thinnest crust among the cell and its four sides. Only sea floor bends down, so a thin place in a shelf has no trench. `OceanState.y` is the trench depth on sea floor and a flag on land (`k_ForearcFlag`, below zero).
- **Where plates sink (`IsSeaFloor`):** beside crust of at most 20 km whose ground, without its trench, lies under the sea. Worn land that thin can stand dry when the sea is low. A planet without water has no trenches and no arcs.
- Above about `0.5`, wide shelves stretch to about 20 km of crust, the border between continent and sea floor. Cells inside a shelf then count as margin.

### Rock Provinces (`Sphere.Mafic`)

Each cell stores the km of basaltic rock in its column. The rest is granitic. The field moves with the crust (Superbee-limited, as `Lip`), and wear and deposits keep the mix of the cell. With $m$ = basaltic share and $\bar m = 1/3$ (average crust, the crust density of the planet file):

- **Source:** Each craton draws $m = \bar m (1 + \text{spread} \cdot u)$ from the seed (`--province-spread`). Belts and arcs are average crust. Hotspot lava, flood basalts and the ocean plateaus of the start are basalt ($m = 1$). Provinces without a belt between them blend over 150 km.
- **Height:** Dense rock floats lower by $T (m - \bar m)\, \Delta\rho / \rho_\text{mantle}$, $\Delta\rho$ = 300 kg/m³ (`--rock-density-contrast`; a 36 km basalt column floats 2.2 km below average crust). `FlexureCommitCS` puts this into `Sphere.FlexureOffset`, so every height law has it.
- **Spreading force:** `PrepCellsCS` scales it with $\rho (1 - \rho / \rho_\text{mantle})$.
- **Lower-crust flow:** `ChannelApplyCS` multiplies the flux by $10^{-D (m - \bar m)}$, $D$ = `--rock-flow-contrast` (3: hot basalt is 1000 times stiffer than hot granite).

Two trials build on the rock mix. Both are off by default (`0`), and `HISTORY.md` says how to remove each one:

- **Radioactive heat (`--rock-heat-contrast`, C-ROCK-01):** `CrustHeat` relaxes toward $\ln(1 + z / 35\text{ km})$ and not toward zero, with $z = \Delta A\, (\bar m - m)\, T^2 / (2 q_b)$. $\Delta A$ = 1.05 µW/m³ (granite over basalt), $q_b$ = a third of the heat flow of the planet. Average and basaltic crust get nothing.
- **Heavy deep basalt (`--deep-basalt-contrast`, C-ROCK-02):** Basalt under more than 1.4 GPa (51 km on Earth) is eclogite, 500 kg/m³ heavier. It lowers the surface and the spreading force, hotspot lava stops adding crust there, and the root sinks into the mantle with a time constant of 10 My (`ForearcSinkCS`, booked as subducted).

### Initial Continents, Trait Field, and Mantle Drive

- **Continents (`noise_earth`, `SeedNoiseContinents`):** Domain-warped macro fBm plus unwarped detail fBm evaluated at cell centers (order-independent). The highest `--land-fraction` cells (0.55 on Earth) become continents, ramping from 0 at the coast to $T_0$ over `k_NoiseCoastRampKm` via Dijkstra distance to ocean.
- **Voronoi cratons and suture belts (`Trait`):** Convex cratons come from a noise-warped spherical Voronoi partition (`--voronoi-cratons`, default 28). Cratons receive stiffness `+0.55` to `+0.95` (15% weak mobile blocks at `-0.35` to `-0.15`). A fraction `--voronoi-belt-share` (default `0.7`) of Voronoi edges carry weak suture belts with half-width `--voronoi-belt-km` (700 km) $\times 2^{\text{spread} \cdot u}$ (`--voronoi-belt-spread` 1.0 → 350–1400 km) $\times$ noise (0.7–1.3), floored near 350 km. `--voronoi-belt-gaps` (trial, default `0`) welds that share of the belts' length: there a belt is as stiff as its cratons. Edges without belts produce craton-craton collisions.
- **Mantle flow (`MantleDriveCS`):** Superposes point and great-circle arc sources (`MantleSourceSpec`, sampled every half-radius). Each sample uses a regularized spherical Green's function $-\ln(1 - \cos\gamma + \varepsilon)$ with $\varepsilon = 1 - \cos(r / R)$:
  - Poloidal flow (upwelling/downwelling): $(\mathbf{p} - (\mathbf{r}\cdot\mathbf{p})\mathbf{r}) / (1 - \mathbf{r}\cdot\mathbf{p} + \varepsilon)$.
  - Toroidal swirl: $(\mathbf{p} \times \mathbf{r}) / (1 - \mathbf{r}\cdot\mathbf{p} + \varepsilon)$.
  - Each source is normalized on the host to its peak profile speed (`MaxProfileSpeed`); overlapping sources add. Unbalanced sources are legal (the Green's function returns net flux uniformly over the sphere).
- **Sea floor motion (`Sphere.FloorFlow`, `RidgeOnItsLine`, `OceanStepCS`):** Plates are stiff, so a ridge opens on its line and not over the width of the mantle flow. The sum over the samples of an upwelling arc is close to an integral with an exact form; the floor moves with the drive plus that integral at zero width minus the one at the source width. The age of the floor follows this motion, and the room that opens in a cell fills with floor of age 0: $a \leftarrow (a + \Delta t) / (1 + \Delta t \max(\nabla\cdot v, 0))$ after advection. Only the age uses `FloorFlow`; continents, trenches and arcs use the smooth drive.
- **Convection schedule (`BuildConvectionCells`):** 210 My waves (`--drive-wave-my`) of 6 jittered Fibonacci cells (`--drive-cells`), with upwelling ridges through cell centers (44–60°, 550 km, 22–28 km/My), up to 7 downwelling belts on Voronoi edges $\ge 26^\circ$ (420 km, 22–28 km/My, 5–10 km/My swirl, lightly penalized above ~55° latitude), ±35 My switch jitter, and 45 My crossfades (`--drive-wave-blend`). The schedule does not depend on `--span-my`, so longer runs extend the same mantle history. Two LIPs erupt per wave (25% and 80%), and 7 drifting/pulsing hotspots persist across the run.
- **Plate drift (`--plate-drift`, trial, 0 = off; `SpherePlateDrift.cpp`):** Each slow update fits one rotation to the drive under each continent (least squares of $\mathbf{r} \times \mathbf{v}$ on order 4). The fit spreads through crust over 20 km thick, as far as stiff crust hands on a push, so a sea parts two plates and a collision joins them. On land the drive becomes $(1 - F)\,\mathbf{v} + F\,\boldsymbol\omega \times \mathbf{r}$. The push of heat rifts stays whole.
- **Segmented arcs (`SegmentDriveArcs`):** Drive arcs split on the host into ~15° segments (`--drive-segment-deg`) along a double-sine bent path (`--drive-bend` 0.15) with small gaps (≤ 8%), ±45% strength jitter, and ±35% timing jitter. Each segment retains the parent arc's kernel scale and divides dynamic-topography swell by segment count so swells do not stack.
- **Deposits (`MantleDepositCS`):** Gaussian deposition over all crust (ocean included), tracked in `Volc`, trait mass, and volume ledger. Flood basalts are below. Hotspots generate stretched, crescent-bent, lobed island pulses modulated by $1 - 0.7 \cdot \text{trait}$ on continents (`--eruption-ocean-share` 0.6 large pulses where $T \le 34$ km; 30% on thicker crust scaled by `--eruption-land-scale` 1.0).
- **Flood basalts (`SphereLava.cpp`):** A vent erupts a share of `k_LipTrapThickKm`'s volume between 5 % and all, even in the logarithm; its place sets the share. Three cracks run from the vent along the weakest crust, as long as the radius of a cone of this volume. Six equal flows start at random points of the cracks, one after the other, on the real surface (sea floor, plate bending and swells included). Each takes the lowest way, falls 3 m per km (the shape of real provinces, from memory), and meets fractal ground up to about 3 times longer or shorter to cross. Later flows go round earlier ones.
- **Volcanoes (`--arc-groups`, `--hotspot-groups`, trial, 0 = off; `SphereVolcanoes.cpp`):** The CPU keeps a list of volcanoes that ride with the crust. Every `0.2 My` it uploads the lava per cell (`Sphere.VolcanoLava`). Checkpoints store the list (`Host.Volcanoes`).
  - **Arcs:** Total lava matches the even band. 85% goes to volcanoes (exponential cones, 11 km radius, at least 0.45 cells) and 15% to a sheet with a sharp front (14 km) and a long tail behind it (50 km). A volcano starts at a random free spot near the front, at least 40 km from its neighbor *along* the arc, and persists until 3 My after the arc has moved away.
  - **Pauses (`--arc-pauses`, 0 = off; `SphereArcPauses.cpp`):** a fixed pattern of 24 random waves says which stretches flare up (a third, about three times the lava) and which sleep. A stretch is about 2,000 km long (a guess). The mean over many planets is the lava of the even arc. Each volcano stores its place in the pattern (`Volcano::Pattern`) and keeps it while it rides with the crust; a new one goes on from its nearest older neighbour. Sleeping stretches keep their volcanoes in the list, without lava.
  - **Hotspots:** A plume starts a new volcano once the crust has carried the last one 140 km (± 40%, divided by `--hotspot-frequency`), alternating between two rows. Each is a straight-sided shield, 120 km from vent to foot, with a random height; small ones stay submerged. At sea the height limit is measured from the seafloor (`VolcanoMagmaHead`), which keeps the gaps between volcanoes deep.
  - **Strength:** A pile that is mostly lava takes the strength of its thinnest neighbor (`PrepCellsCS`, `k_LavaFullStrengthKm`), because a stiff single-cell volcano breaks the velocity solve.
- **Heat-driven rifting (`SphereRifts.cpp`):** An order-4 thermal field relaxes ($\tau = 80$ My) toward 1500 km Gaussian-smoothed continental fraction ($T > 25$ km). When peak heat exceeds `--heat-threshold` (0.62) on continent after `--rift-cooldown-my` (55 My), a rift walks from the weakest of 18 headings in 100 km steps (turning ≤ 30° toward weakest crust 400 km ahead) up to 3500 km or until ocean, cold mantle, or stiff craton. It writes 500 km source segments (`--rift-radius-km` 260, `--rift-speed` 35 km/My, 40 My ramp, 160 My lifetime, shared swell) into 96 reserved `Sphere.MantleSources` slots, triggers a breakup LIP 5 My later, and resets heat within 3000 km.
- **Stiff plates (`--rift-plates`, 1; 0 = off; `SpeedOfPlates`):** Share of a rift's push that turns its two sides away from each other about one pole, square to the line, in place of a push away from each point of it. The side and the reach follow from the angle that the whole line fills, seen from the cell: full speed out to about half the rift's length, and even from end to end.
- **Start in weak crust (`--rift-weak-start`, 0.25; 0 = off):** Stiff crust needs more heat to rift and weak crust less. The rift starts in the coarse cell where heat minus the dial times mean stiffness is highest, once that value passes `--heat-threshold`.
- **Crack line (`--rift-crack`, 0.9; 0 = off; `CrackAt`):** In the first 1 My of a rift, crust within 75 km of its line gets at least this much damage $D$. `FloorFlow.w` carries it to `UpdateEdotCS`.

### Surface Processes, Denudation, and Sea Level

- **Relief-driven denudation (`WearStepCS`, `DenudeSinkCS`):** Calibrated against `PlanetErosionPatch` (its earlier linear river law, `K` 1.4e-5, 1.25 km cells):

  $$\text{wear} = 0.85\text{ My}^{-1} \cdot h \cdot \left(\frac{\text{cell}}{25\text{ km}}\right)^{-0.5} \cdot \frac{g}{g_\oplus} \cdot \text{wear\_scale}$$

  where $h$ is the RMS elevation step to the 4 neighbors (ocean counted as 0). Nothing erodes below `--denude-floor-km` (0.2 km) above current sea level. Removing 1 km of crust lowers surface elevation by ~0.15 km after isostatic rebound.
- **River wear (`--river-wear`, 0 = off; `SphereRivers.cpp`, `WearStepCS`):** Every `0.2 My` the land is routed along the flood of the depressions below. Rivers end in the sea or on the floor of a closed basin (`--river-closed-depth-km`). Under each cell lies a river. Ground that stands $R$ above it wears at $0.15\text{ My}^{-1} \cdot R \cdot g / g_\oplus$, and the river is as steep as it must be to cut as fast: $S\sqrt{A} = 250\text{ m} \cdot \sqrt{\text{wear} / 1\text{ mm yr}^{-1}} \cdot g_\oplus / g$. A cell takes the larger of this and the relief-driven wear. So flat tops wear too. Basin cells themselves never wear, so a closed basin matters only for the slopes above it.
- **Valleys (`--river-valleys`, 0 = off; `ValleyCutKmPerMy`):** A river also cuts its own cell, at $(S\sqrt{A} / 250\text{ m})^2$ mm/yr times the share of the cell that is valley. $S$ is the drop to the cell below it, and the valley is $1\text{ km} \cdot \sqrt{A / 100{,}000\text{ km}^2}$ wide (a guess). The cut is implicit in the drop, so no river cuts below the cell that it flows to. Water takes the steepest of eight ways, as a river sees them: each cell looks up to 60 % steeper or flatter than its mean height says, by its share of low ground, so that valleys wander on even ground. Each marker is low or high ground for life (one random bit), so low places move with the crust. With rivers on, the flood of the basins also sees eight neighbours, because a valley over corners is a chain of pits to a flood that sees only sides.
- **Mud stays at home (`SphereMud.cpp`, `Sphere.MudShare`):** A piece of crust (joined cells over 20 km thick, or dry) lays the mud of its own land on its own margins. Each `SlowProcesses` update gives every margin cell the share of its room that it fills: the mud of its piece over the room of its piece. What a full piece leaves goes to the others, in proportion to the mud that they shed themselves. So drowned plateaus and hotspot tracks without land get none. The GPU scales the shares to the mud of the step; no cell takes more than its room. Basins still take mud from the whole planet.
- **Quiet coasts (`--quiet-coast`, 0 = off; `SlabStepCS`, `IsQuietCoast`):** a coast with no plate under it (`Sphere.Slab.w` = 0) starts a trench only above 12 km/My plus this number. Until then it has no trench, no arc and no forearc loss, and sediment stays on its sea floor. A trench goes on above 12 km/My, and for as long as its old plate hangs there it can start again at 12. A coast that moves takes its plate along.
- **Coast ranges from trench sediment (`--trench-scrape`, 0 = off; `SphereSeaMud.cpp`, `SeaMudStepCS`, `ScrapeGrowthAt`):**
  - **Source:** each `SlowProcesses` update takes the trench share (30 %) of the wear down the rivers and over the shelf to the first sea floor, and spreads it in a fan of 300 km (one standard deviation, a guess). A closed sea (sea floor with land all round it, under 0.5 % of the planet, a guess) gets none.
  - **Way:** `Sphere.SeaMud` (km) moves with `FloorFlow`. New floor has none, and floor that sinks in the open sea takes its sediment down.
  - **Trench:** a coast where a plate sinks (over 12 km/My) takes thickness times speed, in km²/My per length. It travels inland in `ArcOut.w`.
  - **Range:** the share $F$ sticks where the plate is as deep as normal crust is thick (36 km), in a band a third as wide as its distance. It stops at the height $\tau / (\rho g \sin\text{dip})$ that the friction of the plate holds up, $\tau$ = 15 MPa (Lamb 2006).
  - **Books:** what comes back up counts as negative subducted crust and pays for no arc. It takes the stiffness of the rock that it sticks to. Rock family and terrane do not show it yet.
- **Rain (`--rain-from-sea`, 0 = off; `SphereRain.cpp`):** Rain is $(s / 0.71)^S$, with $s$ the share of the planet under water. It scales the slope wear, the river wear and the water that a river carries; waves do not see it. `RainField` stores it on the nested grid of `k_RainOrder`, today one value for the planet, and `cell >> Shift` finds the value of a cell. A climate takes over by filling the field in place of `SolveRain`.
- **Waves (`--wave-wear`, trial, 0 = off; `SphereWaves.cpp`, `WearStepCS`):** Wave strength is 1 where the connected ocean is deeper than 0.2 km and decays by $e$ per 40 km of shallower water. Each exposed side of a coastal cell retreats at 10 km/My and removes rock down to the wave base (0.15 km below the sea). Narrow land with sea on both sides therefore drowns, while a wide coast builds its own sheltering shelf. `--wave-rock` scales retreat by the marker rock families: hard 1, medium 3.4, weak 7.9, normalized to the mean coast.
- **Sediment routing (`k_Denude*Share`):** Removed volume splits 50% to submerged continental margins ($T > 20$ km adjacent to oceanic crust $T \le 20$ km, weighted by room below `--denude-shelf-km` 0.15 km under sea + dynamic topography; `DenudeDepositCS`; beside a sea so low that 20 km crust stands dry, the thinner crust at the foot of the coast takes it, `DenudeFootRoom`), 20% to closed inland basins, and 30% lost at trenches (`ArcBudget[1].zw`). Trench volume pays for volcanic arc crust first; `ForearcSinkCS` deducts only the remainder from forearcs.
- **Depressions and basin infill (`SphereFlood.cpp`, `SphereSurface.cpp`):** Priority-flood (Barnes et al. 2014), in which land sorted once by height and one bit per cell replace the priority queue, seeded from connected ocean ($T \le 20$ km below sea) computes spill heights and closed depression depths (`depression_depth_frames.f32`). L0 does not flood depressions into lakes (L1 decides lake hydrology). Every `0.2 My`, `Sphere.BasinTarget` sets a partial-fill floor that fills half the remaining basin depth in `k_BasinHalfFillMy` (5 My) at most. Basin cells are never denuded. `BasinFill` advects as an upwind tracer (`basin_fill_frames.f32`) and strips before basement rock on wear.
- **Exact-volume sea level (`SolveSeaLevelForWaterVolume`):** Solves sea level every `0.2 My` to conserve exact ocean water volume over seafloor age depth (initialized at 60 My), trenches, flexure, and dynamic swells. Dry worlds place sea level at the global elevation minimum.

### Velocity Solver (Galerkin Multigrid + GMRES)

- **Outer Krylov solver:** Restarted flexible GMRES(16) (Saad and Schultz 1986; Saad 1993). One step is one V-cycle. Tolerance `1e-3` relative, safety stop at 400 steps. Classical Gram-Schmidt runs twice per step, because once is not enough in 32-bit.
- **Who decides:** The GPU holds the loop state (`GmresScalars`). A step after the last one that counts changes nothing, so the host sends steps in batches, and its guess of their number changes the time and never the result.
- **Check of the result:** Each round ends with the true residual `b - A x`. A solve counts when it is below the tolerance plus the part that 32-bit rounding of the velocity makes (half an ulp times the diagonal of $A$; about `4e-3` at order 8, four times more per order). Else the solver starts a new round, and at the safety stop the run aborts.
- **Preconditioner:** One geometric-structure Galerkin V-cycle from simulation `order` down to order 1 (48 cells, 96 unknowns). Nested HEALPix children `4J..4J+3` require no spatial search. A coarse cell is land if *any* child is land (`MgCoarsenCS`), preserving small islands and slivers. Prolongation (`MgProlongAddCS`) uses bilinear 9/16, 3/16, 3/16, 1/16 weights normalized over land; restriction is $R = P^T$ (`MgRestrictCS`). Both read the frame weights of the set-up (`GalFrameW`): a frame change is almost a pure turn, so each is two 16-bit numbers (`PackTurn`), and R A P reads the same ones.
- **Vectors:** Two numbers per cell in its tangent frame, in GMRES and in the V-cycle. Only the outer operator reads velocities in space (`GmresToSpaceCS`). The two sweeps of a pair go from `MgX` to `MgXMid` and back.
- **Level-0 operator & direct assembly:** GMRES applies the exact matrix-free operator (`CornerForceCS`, then `OperatorAt`). The preconditioner assembles exact 2×2 tangent-frame blocks directly in one thread per row (`GalAssembleCornersCS`, no atomics; `--gal-assemble=probe` retains colored probing as a verification reference).
- **Ocean rows:** The set-up skips the rows of ocean cells, and no pass reads them. `LandBits` has one bit per cell of each level. `MgClearOceanCS` zeroes the ocean cells of the V-cycle vectors once per step, and the sweeps skip them.
- **Coarse operators ($A_{k+1} = P^T A_k P$):** Built every step via `GalFrameWeightsCS` followed by deterministic two-pass multiplication (`GalApCS` then `GalRapCS`, no atomics).
- **Smoother & coarsest solve:** Two pre- and two post-sweeps of $\ell_1$ block Jacobi (`GalSmoothInvCS`, Baker et al. 2011) with strengths 1.1 and 2.4, a two-step Chebyshev smoother (`k_GalSweepOmegas`), using row-scaled 16-bit packed blocks (`GalPackHalfCS`, `GalBlocksH`) and a fused 8-lane CSR vector sweep (`GalSweepCS`). The first pre-sweep starts from zero and reads no matrix (`GalFirstSweepCS`). Order-1 dense inversion runs once per setup via Gauss-Jordan with partial pivoting (`GalInvertCS`, 37 KB LDS); each V-cycle applies it. The bottom of the V-cycle, orders 2 and 1, is one workgroup with its vectors in groupshared memory (`GalBottomCS`, `Bottom.slang`). `--dump-groups` and order 2 use the separate passes (`GalDirectCS`), to the same bits. A row whose own block cancels its sum (tiny stiff islands on coarse levels) uses the row sums alone (`k_GalMinSmoothShare`).
- **Corner elements (`Corner.slang`):** The sheet is made of elements that join the crust cells round one cell corner: four make a bilinear quad (four Gauss points), three a triangle, two that share a side a bar. The force of an element is the slope of its energy, so $A$ is symmetric and the sheet cannot make energy. The stiffness of an element is the harmonic mean of its cells. A coastal triangle counts for its three quarter cells. A bar thins across as it stretches ($3C$) and turns freely, so a rigid turn costs nothing at a stepped coast. The slopes come from the cell positions in each pass; only the cells of a corner are stored (`CornerCells`, `CellCorners`). A row has 9 blocks. HISTORY.md, C-MG-13, has the edge form that these replaced.
- **Energy meter:** Each solve ends with five powers, summed over the cells (`GmresStartCS`, `CornerPowerCS`): of all pushes, of the drag, what the forces in the sheet take, what its strain turns into heat (a sum of squares), and of the mantle's push alone. The third and the fourth must agree. They do, to `1e-6`.
- **Diagnostics:** Writes `solver_steps.csv` (`*_power` = the energy meter, `iters` = V-cycles, `final_resid` = the true residual) and `summary.json` (`pt_iters_*`; the `Pt` prefix is a legacy name from an earlier pseudo-transient solver).

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **Fixed 36 km reference thickness:** `MeanThickness` changes initial continent thickness, but the zero-elevation reference (`k_T0Km = 36 km`) and shader thresholds remain calibrated to 36 km. Thicker continents simply sit higher. `Regime`, age, and heat flow are not yet hooked into planet scaling.
- **No thermal softening or magma buoyancy limit:** Thermal weakening of thinned crust is approximated only via rift damage $D$. Hotspot height limits come from rock strength against the weight of the pile, not magma neutral buoyancy.
- **`Sphere.Damage` stores $T \cdot D$, not $D$:** Any pass reading damage directly must divide by crust thickness $T$. The same holds for `Sphere.CrustHeat` ($T \cdot H$).
- **Lower-crust cooling omits radioactive heat:** Radioactive rock keeps a thick root warm for longer, so real plateaus may outlive ours.
- **`--rift-onset` is a resolution-dependent art dial:** Fault strain localizes over a few km while cells are ~50 km wide, so cell-averaged `D_w` is tuned empirically (`0.15`) rather than physically.
- **Denudation couples to erosion `K`:** Changing `--base-k` or `--stream-n` in `PlanetErosionPatch` requires recalibrating the `0.85/My` wear prefactor in `WearStepCS`. The current law (`--stream-n` 2, `K` 4e-6) asks for about half of it, a first estimate on 5 km cells (`HISTORY.md` C-SURF-07); the 1.25 km fit is still to do.
- **Basin infill thickness is ~2.5× overstated:** Infill uses crustal density (2800 kg/m³) in Airy isostasy (~6.6 $\Delta h$) rather than lighter water-displacing sediment (~2.6 $\Delta h$). Floor elevation is accurate; `BasinFill` thickness is ~2.5× larger than physical sediment.
- **Rock of sediment:** Basin fill and margin sediment take the basaltic share of the rock under them, at most the mean (1/3), not the mix of the land that wore off.
- **`BasinFill` does not change marker rock family:** Marker family controls whole-column stiffness (`Trait`). Cover must be read from `BasinFill` over the basement family. Similarly, metamorphic relabeling on unroofing is intentionally off so exhumed cratons stay stiff and old sutures stay weak.
- **No solver setup lag:** The Galerkin hierarchy must rebuild every step. Reusing it across steps diverges because coefficients shift up to 26%/step and brittle transitions jump $C$ by ~260×.
- **Coarse operators:** `GalApCS` and `GalRapCS` make one block per thread. The host lists the terms of each sum once, from the mesh (`BuildProductTerms`, `BuildCoarseTerms`), so the shaders do not search and the sum order is fixed.
- **Fixed `dt` ignores heat-driven rifts:** `dt` is computed once from the scheduled peak mantle drive (`max(50 km/My, peak)`), so late heat-driven rifts can raise local CFL above the initial estimate.
- **A few solves are too slow:** in some starting maps with few blocks or shallow cuts between them, the velocity solver reaches its safety stop. The run ends with a message (`HISTORY.md`, C-MG-12). Take another seed.
- **Some rift seas stay narrow** and keep a long strip of land in the middle.
- **GPU rounding sensitivity:** Shaders multiply by `InvCrustBuoyancy` rather than dividing by `CrustBuoyancy` to preserve bit-exact Earth regression outputs.
- **Deterministic marker tie-breaking:** Markers quantized to the same ~0.4 m position move together permanently and are ordered by content hash (`OrderTiedMarkersByContent`), never by atomic allocation slot.

---

## Timeline, Checkpoints, Refinement, and Data Contracts

### Timeline (`Timeline.hpp`)

`Timeline` owns the constant step size `dt`, current time, and listener schedule (each listener fires at start, nearest step to multiples of its interval, and end):

- **`SlowProcesses`** (every `k_SurfaceUpdateMy = 0.2 My`, or every step when `dt > 0.2 My`): updates sea level, depression spill heights, basin fill targets, flexure, heat-driven rifts, and `DesertClock`. This is the **only** listener that feeds back into physics.
  - The CPU part works beside the GPU. Each slow update reads the surface back, applies the result of the update before, and hands the new surface over. The delay is always one update, never "when it is ready", so that runs repeat. The first update of a run acts at once.
  - `SideThread` owns the surface and the host state of these processes until it is idle. Frames and checkpoints wait for that.
- **`SavedFrame`** (`--capture-every-my`): strictly read-only. Changing the capture cadence does not alter the simulation (test C10).

### Checkpoints (`Checkpoint.hpp`, `SphereCheckpoint.hpp`)

- Captures full simulation state **before** any listeners due at that timestamp execute. Because run end is always a `SlowProcesses` step, that final update runs after resuming rather than before saving.
- The `Pending.*` blocks hold the result that the next slow update applies. Older checkpoints do not have them: their first update acts at once.
- Resuming (`--resume=<file>`) is bit-exact across all fields and frames (test C12). Start-defining options (planet, seed, span, outline, mantle drive) are verified via a start hash; physics and output dials (`--wear`, `--argand`, `--capture-every-my`) may change to branch futures.
- Serializes all `createState` / `createHostState` / `createEmptyState` GPU buffers, `HostRunState`, and marker maps; omits per-step recomputed buffers (solver, drive, swells, arcs, connected ocean). Written atomically via `.part`. Bump `k_CheckpointVersion` when changing any serialized layout (now `4`, which added `Sphere.CrustHeat`; older files are refused).
- Footprint: ~7 MB (order 5), ~450 MB (order 8), ~1.8 GB (order 9).

### Mid-Run Order Refinement (`SphereRefine.hpp`, `CellSplit.hpp`, `MarkerSplit.hpp`)

`--resume=<order N ckpt> --order=N+1` splits every nested HEALPix cell into its 4 equal-area children (`4p..4p+3`), writes `checkpoint_<t>my_order<N+1>.ckpt`, and continues (one order per split; must occur on a `SlowProcesses` step):

- **Thickness & tracers:** Slope-limited least-squares plane fit to the 4 neighbors preserves exact parent mean (slope clamped to zero at cliffs so coasts do not ring). Fractional tracers (`Volc`, basalt, `BasinFill`, `T*trait`, `T*damage`, `T*crust heat`) fit thickness-weighted shares.
- **Seafloor & markers:** Thin continental children that drop into seafloor inherit neighbor seafloor age. Children with fewer than 3 markers copy the nearest parent markers (rotating deformation tensors to the child frame) so they are not misclassified as new crust.
- **Host state:** Cell-summed accumulators (`ArcBudget`) scale by 4; `Host.StartVolume` is preserved across orders. Any new state block requires an entry in `k_BlockRules` or refinement aborts.
- **Detail:** Splitting removes stair-stepping without inventing synthetic relief; subsequent My of simulation generate new fine features (~8 GB VRAM, ~12.5 s/My at order 9 vs. ~1 s/My at order 8).

### Passive Markers, Terranes, and Desert Clock

Markers carry geological history for [`PlanetPatchExtract`](../patch/README.md) without affecting continuum dynamics:

| Field | Encoding / Rule |
|---|---|
| `worn_km` | 11-bit (0.05 km steps, stochastic rounding, max 102 km); denudation of crust excluding `BasinFill`. |
| `peak_damage` | 8-bit (0–1.5); lifetime max of `Sphere.Damage / T`. |
| `meta_grade` | Derived from peak crustal thickness (crust-base metamorphic grade). |
| `cold_strain` | 12-bit (0–4.095); integrates `edot > 1e-3/My`, deducts `wear / 15 km` (scaled by heat flow); resets on new crust. |
| `rock_uplift` | 16-bit (0.0001 km/My steps); 7.5 My Lagrangian mean of $0.15 \times (\text{new\_arc} - T \nabla\cdot\mathbf{v})$ (excludes flexure, swells, hotspots). |
| `warm_carbonate_km`, `cool_clastic_km` | 0.01 km steps up to 20.47 km; margin deposits add clastic (encoded as negative `Sphere.WearStep`), clear shallow sea grows 40 m/My carbonate; wear strips both proportionally first. |
| `land_my`, `hot_my` | My since emergence (`-1` submerged); My since last stretching or magmatism. |
| `volc_intensity` | 4-bit eruption intensity. |
| low ground | 1 bit, random at birth, for life; the share per cell steers the rivers (not exported). |
| `terrane_id` | `< 8192`: initial craton blocks (~1600 km curved borders, `SeedTerraneIds`), belts, and ocean plateaus. `>= 8192`: runtime hash per province × 20 My for arcs/new crust/LIPs/hotspots. Saved maps weld pieces `< 10,000 km²` (`WeldSmallTerranes`, islands spared); in-sim markers keep true origin. |

`planet::patch::DesertClock` accumulates terrane-mean My spent as dry lowland (0.05–0.7 km elevation, 15–35° latitude) on each `SlowProcesses` step (`Host.DesertMy`, exported as `desert_my`).

### Captures and Raw Outputs

- **Visual sheets:** 3×2 panels (2304×768: atlas, thickness, mantle/trait, strain rate, motion) plus final polar hemispheres. Use `scripts/continuum/make_sheet_video.py <dir> <My/frame>` for `sheet.mp4` and `atlas_mantle.gif`.
- **Metrics & raw data:** `summary.json` logs shelf area/width/coast length (`MeasureShelf`), depressions, `heat_rifts`, `denuded_lost_vol_km3`, `basin_infill_vol_km3`, and solver histograms. `raw_frames.json` stores frame timestamps, sea level, elevation law constants, and the full `"planet"` descriptor. Raw channels include `crust_heat`.
