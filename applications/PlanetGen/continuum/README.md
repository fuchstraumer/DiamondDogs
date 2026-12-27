# PlanetGen continuum L0: GPU executables

`PlanetContinuumSphere` (`sphere_main.cpp`) runs the thin-viscous-sheet continuum model. The shaders are
`assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` and its folder. The design is `docs/planetgen-continuum-design.md`; the Python reference is
`applications/PlanetGen/scripts/continuum/`.

## Run it

```powershell
PlanetContinuumSphere.exe --planet=<file> --out-dir=<folder>
```

No other flag is needed (2026-12-25): the defaults are the values of our planet at order 8 for 600 My, with a frame each 5 My and the raw frames that the patch tool and the climate read (14 GB; `--no-dump-raw` leaves them out).
`--help` shows the dials in groups: the planet file, rock and mountains, volcanic arcs, mantle drive and rifts. The group "For tests" asks for a slow check. All other numbers are in `SphereConstants.hpp`.
Older parts of this file name flags of the time when they were written (`--ex-w`, `--rheology-n`, `--basal-drag`, `--flexure-te`, `--denude-margin` and others). They are gone.

`--arc-rate`, `--slab-depth-km`, `--slab-dip-deg` and `--arc-band-width-km` shape the volcanic arcs: the arc stands at depth / tan(dip) from the coast, and a flat dip puts it far inland.

Tests (Release, about 10 s): `py -3.13 applications/PlanetGen/scripts/continuum/test_tectonics.py`, or with names, `c1 c3`. They check the
ledger of the crust, the constant amount of water, a continent that turns by 90 degrees over the pole, and the direct assembly of the
solver's matrix against the probes, and that steep land wears faster than flat high land. The fourth one compares one solve: over many steps the two runs drift apart, because each solve stops
at a tolerance.

## The planet (sphere, 2026-12-24)

`--planet=<file>` reads a planet descriptor (`descriptor/README.md`). Without it, the planet is Earth and every option
keeps its default. An option on the command line wins over the file.

| From the file | Used for |
|---|---|
| Radius | cell size, distances, mantle sources, time step |
| Gravity (mass and radius), crust and mantle density | gravitational spreading, channel flow, flexure, isostasy, denudation |
| `Water`, `Salinity` | the volume of the sea ("Sea level") |
| `MeanThickness` | thickness of the continents at the start |
| `ElasticThickness` | flexure |
| `Seed`, `ContinentShare`, `LowerCrustFlow`, `HotspotScale`, `FloodBasaltScale` | the defaults of `--seed`, `--land-fraction`, `--channel-scale`, `--hotspot-scale`, `--lip-scale` |

`raw_frames.json` stores the whole descriptor in `planet`, for the patch tool.

- `MeanThickness` sets only the start. The crust that floats at height 0 stays 36 km (`k_T0Km`), so thicker continents stand higher, and many limits in the shaders are tuned to 36 km. `Regime`, age and heat flow have no rule yet.
- **Argand number:** `--argand` is the value at Earth's gravity and densities. The program multiplies it by the spreading force of the planet (gravity, crust density, buoyancy) over that of Earth. So one value means one kind of rock on every planet (the author's decision, 2026-12-24).
- **Height of hot spot volcanoes:** new crust tapers off between 4 and 6 km above the sea on Earth, and at 1 / g times that on another planet: a pile stops when it spreads under its own weight (the author's choice, 2026-12-24). Olympus Mons on Mars is about 22 km high. The height to which magma can float does not depend on gravity, and the model does not have that limit.
- The shaders multiply by `InvCrustBuoyancy`. A division by `CrustBuoyancy` on the GPU rounds differently and changes the bytes of Earth.

## Sheet stiffness (sphere)

`PrepCellsCS` sets the sheet coefficient `C = LC^2 * th`, with `th = clamp(T / T0, 0, 1)`, then applies the trait,
thick-crust and strain-rate softening factors. `LC` comes from the Argand number at `T = T0`.

The stiffness is linear in thickness. The thin viscous sheet (England and McKenzie 1982) is a membrane: its
depth-integrated stress is the mean viscosity times the layer thickness. Under uniform stretching (McKenzie 1978) the
lithosphere thins by the same factor as the crust, so thickness `T` is a proxy for the strong layer. A cube of
thickness is the bending stiffness of a plate, which this model does not have. The first port used `th^3`: thin
crust was then about 80 times softer than crust at `T0` (at 8 km), and stretched margins became long thin ribbons.
Linear stiffness keeps them compact (2026-12-07 captures, 500 My at order 7). The cost is more solve iterations:
thin slivers stay coupled to the sheet over long distances.

Weakening of hot, thinned crust is a separate law (thermal softening, not yet in the model). It does not belong in
the thickness exponent.

## Rupture: brittle crust has no ductile stiffness (sphere)

Crust thinner than the rupture thickness `T0 / beta_r` has no ductile stiffness: `C` drops to the `LMIN^2` floor
(`PrepCellsCS`). It stays in the mesh, keeps its volume, and is still coupled to the drive, so it moves almost
passively (coupling length `sqrt(LMIN^2 / a)`, about one cell at order 7). `beta_r = 4` (`k_RuptureStretchFactor`,
9 km): at stretching factors of 3 to 5 the whole crust becomes brittle, faults cut into the mantle, and the crust no
longer forms a continuous ductile layer (Perez-Gussinye and Reston 2001, JGR 106).

Why it is needed: with linear stiffness, `C / a` is the same for all crust below `T0`, so a speck of 0.5 km film left
behind by two separating continents is as stiff, relative to its drag, as a craton. Chains of 1 to 3 such cells
cannot be represented on the coarse grid, and Jacobi cannot damp them: the order 8 Earth scene diverged at 205 My
(relative residual 2e3; the float64 prototype gives the same value from the same state).

Why a coefficient drop and not a mask: removing thin crust from the sheet (velocity = drive) was tried first. A
stretched margin that sits near 9 km then breaks into a lace of sheet and non-sheet cells, with the same one-cell
chains; order 8 stalled at 147 My. A jump in `C` keeps the sheet connected, and the multigrid handles the contrast
(about 260x, like the trait contrast). The law also replaces the earlier rupture sink (`RuptureSinkCS`), which
deleted crust and needed three gates.

Result (2026-12-07, Earth scene, 1e15 Pa s/m drag, 500 My): every step converges at orders 7 and 8 (13.0 and 17.0
iterations per step on average, 34 and 38 at most; order 8 in 161 s); the two orders give the same continents and
Tmax 48.4 km.

## The lower crust flows while it is hot (2026-12-27)

Under very thick crust the lower crust is hot and soft, and it creeps from thick to thin crust (Clark and Royden 2000; `ChannelFluxCS`). That makes plateaus like Tibet. Until 2026-12-27 the layer was hot forever, in all crust over 35 km. It moved 3,650 km2 per My,
so every range spread over about 1,200 km in 100 My and became a broad dome.

- **The layer now cools.** `Sphere.CrustHeat` is the thickness times the recent thickening `H` (a logarithm, like the damage). Squeezing, arcs and lava add to it, stretching takes it away, and it fades with `T^2 / (pi^2 kappa)`: 10 My under 50 km of crust, 14 My under 60 km (`UpdateEdotCS`).
- **The flow** goes with the cube of the thickness of the hot layer. The layer is full where the crust thickened from 35 to 50 km (`H` = ln(50 / 35)) within its own cooling time. So there is no new dial. `--channel-scale` still scales all of it.
- **Left out:** the heat of radioactive rock, which keeps a thick root warm for longer. So real plateaus may live longer than ours.
- **Order 6, whole runs:** width of the ground over 2.5 km 1,864 -> 1,092 km (Long coasts) and 1,563 -> 477 km (Rifted plateau), relief within 200 km 0.74 -> 1.62 km and 0.56 -> 1.27 km. With no flow at all: 888 and 565 km, 1.48 and 1.51 km.
- Channel `crust_heat` in the captures. Tests C15 (the field against its rule) and C16 (cold thick crust keeps its shape: the flow moves 0.06 km, with the old program 3.56 km). Checkpoints have version 4, and older ones are refused.

## Rift damage: thinning memory (sphere, M1, 2026-12-08)

The sheet carries a damage value `D` per cell (`Sphere.Damage`, stored as `T * D` and advected with the crust).
`UpdateEdotCS` steps `dD/dt = div(v) - D / tau_heal` exactly, with `D >= 0`. `div(v)` is the smoothed areal
divergence (`PostSolveStrainCS`, then the `L_W` smoothing), so `D` is the log stretching factor `ln(beta)` of
McKenzie (1978) with a memory. `tau_heal = 62.8 My` is McKenzie's lithosphere cooling time: the weakness is the heat
of the thinned lithosphere, and it decays as the lithosphere cools. `PrepCellsCS` divides `C` by
`30^smoothstep(D_w, 3 D_w, D)`.

Why divergence and not the strain-rate invariant: the stress of the law at steady state (`D = edot * tau_heal`)
falls as the strain rate rises over most of the ramp (slope `d ln(stress) / d ln(edot)` down to -4.4). Any region
that strains in that range splits into slow and fast bands. With the invariant as the source, the compressed plateau
of `noise_earth` (seed 6, order 7) did this at 500 My (striped thickness, edotMax 1.25 /My). Only extension makes a
heat anomaly, so compression now removes damage. The plateau stays smooth (edotMax 0.13 /My).

**`--rift-onset=D_w` is a tuning parameter, not a physical value** (default 0.15, `k_DamageSoftScale`; the table
below says why). The 30x
weakening over strain 0.5 to 1.5 comes from fault-scale models (Huismans and Beaumont 2003, 2011; Brune et al. 2014).
A sheet cell is about 50 km wide, and fault strain concentrates in zones a few km wide, so the cell-average strain at
the onset of weakening is smaller by an unknown factor. At `D_w = 0.5` the ramp engages only after the stretching zone
is already wide (about 230 My in seed 6, when the stretching zone is about 1500 km wide), so damage follows the
drive's divergence and does not narrow it.

`D_w` sweep (seed 6, order 7, 500 My, `--basal-drag=1e15`; `scripts/continuum/plot_shelf.py`,
`compare_runs.py`, captures `2026-12-08/s6_o7_500my_thin_onset*`):

| `D_w` | Peak shelf (% of sphere) | Shelf width at 300 My | Final shelf | Look |
|---|---|---|---|---|
| 0.5 | 21.1 | 950 km | 16.5% | wide diffuse stretching zone |
| 0.15 | 18.6 | 670 km | 14.5% | one linear rift, then breakup |
| 0.05 | 21.8 | 850 km | 17.5% | weakening starts everywhere, rifts spread |

The response is not monotonic: too high, and weakening starts too late; too low, and all stretching crust weakens at
once. The 1D prototype (`scripts/continuum/m1_damage_proto.py`) gives the same trend and the same result at 50 km
and 25 km cells. The knob is an art control for how sharp rifts are. Every value converges (pt_max 30).

## Scene `noise_earth` (sphere)

`--scene=noise_earth --seed=N --land-fraction=F`: continents and provinces from noise (`SeedNoiseContinents`), and a
drive from mantle sources that the seed also sets (`BuildConvectionCells`, "Mantle sources" below). The noise is
the plate generator's (`loom/PlanetPresets.cpp`):

- **Continent score:** macro fBm on domain-warped positions (3 warp fields), plus unwarped detail fBm.
- **Land:** the `F` of cells with the highest score (0.55 on Earth). Thickness rises from 0 at the coast to `T0` over
  `k_NoiseCoastRampKm`, by distance to the nearest ocean cell (Dijkstra over cell centres).
- **Provinces:** see "Trait field".

The noise is evaluated at cell centres, so a seed gives the same continents at every order.

The rediscretized multigrid (before the Galerkin change, below) stalled on these states within 5 My (5 of 6 seeds at
order 6): see "Why Galerkin".

## Mantle sources (sphere, 2026-12-07)

The drive is the mantle flow under the sheet. `MantleDriveCS` writes it every step (`Drive`, xyz = velocity, w = the
source map for the mantle panel): the scene's harmonic keyframes (`DriveA`, `DriveB`, blended) plus a list of sources.
The keyframes are zero on `noise_earth`; `spin_pole` (a rigid rotation, the transport test) has no sources.

**A source** (`MantleSourceSpec`) is a point, or a great-circle arc sampled every half radius (a subduction zone or a
rift). It has a radius, a peak upwelling speed (negative for a downwelling), a peak swirl speed, a crust deposit rate
(km^3/yr) with the trait of the new crust, and a time window with linear ramps in and out.

**The flow law.** Poloidal flow `u = -grad(Phi)` with `Laplacian(Phi) = q`, a point source `q` at each sample. On the
unit sphere the Green's function is `-ln(1 - cos(gamma)) / (4 pi)`; the source radius regularizes it:
`-ln(1 - cos(gamma) + eps)`, `eps = 1 - cos(radius / R)`. Its tangent gradient is `(p - (r.p) r) / (1 - r.p + eps)`, so a
source pushes flow away from itself and a sink pulls it in. Swirl is the toroidal flow of the same function,
`(p x r) / (1 - r.p + eps)`. An unbalanced set of sources is legal: the Green's function returns the net volume as a
uniform flow over the whole sphere. The host scales each source so that its own peak speed equals its stated speed
(`MaxProfileSpeed`, on the great circle through its midpoint, normal to it): speeds add where sources overlap.

**Time step.** The drive is affine in time between source breakpoints, so its peak speed is at a breakpoint.
`EvaluatePeakDrive` finds it (on one cell per order 6 cell), and `dt` uses the larger of 50 km/My and that peak.

**Deposit** (`MantleDepositCS`, after transport). A Gaussian of width = the source radius at each sample. The samples
share the volume rate, `Q / (count * 2 pi sigma^2)` at each peak, so the source adds `Q` per year in total. The crust
goes everywhere, ocean included (oceanic plateaus, hotspot tracks), with `Volc` and the trait mass. The volume ledger
counts it. This replaces the earlier plume law, which deposited only on crust thicker than 20 km and was pulsed in
the shader.

**The `noise_earth` schedule** (`BuildConvectionCells`, `MantleSchedule.cpp`): waves of convection cells, 210 My each
(`--drive-wave-my`). The numbers below are for the default of six cells (`--drive-cells`); more cells make shorter,
narrower arcs. `--drive-speed` scales the speeds.
The function returns a list of `MantleSourceSpec` and nothing else, so another generator can replace it.

- **Cells:** six centres per wave, a Fibonacci lattice in a random orientation, each centre moved by up to 15 degrees.
- **Ridges:** one upwelling arc through each centre (44 to 60 degrees long, 550 km, 22 to 28 km/My).
- **Belts:** downwelling arcs on the Voronoi edges between the cells (420 km, 22 to 28 km/My, a swirl of 5 to 10
  km/My). At most 7 per wave, drawn at random; an edge above about 55 degrees of latitude is a little less likely. Edges
  shorter than 26 degrees get none.
- **Switch times:** each source starts and ends up to 35 My from the wave limits, with fades of 45 My
  (`--drive-wave-blend`, a share of the wave).
- **The schedule does not know where the run ends.** A fade can pass the end, and a wave starts as soon as its fade in
  reaches into the run. So about one wave is on at every time, and a longer run has the same mantle for longer
  (`planet_continuum_tests`). Until 2026-12-25 a source whose fade passed the end stayed fully on, and the drive was up to
  twice as strong in the last 25 to 135 My.
- **Flood basalts:** two per wave (`--drive-lips`), at a random cell centre, 25 % and 80 % into the wave.
- **Hotspots:** 7 for the whole run (`--drive-hotspots`), with random numbers of their own from the seed, 95 km, about 0.07 km^3/yr, drifting and pulsing.

The supercontinent cycle schedules (`legacy`, `dispersed`, `ribbon`) and the scene `g2_earth` were removed on
2026-12-23. Results below that name them were made before that.

**Segmented drive (2026-12-18).** `--drive-segment-deg=D` (default 15 since 2026-12-18 evening; 0 = the straight arcs) cuts each drive arc of the
schedule into segments about D degrees long (`SegmentDriveArcs`, host only; the shader is unchanged).
The segments follow a bent path (`--drive-bend`, offset as a fraction of the arc length, default 0.15; two sine waves
with seeded phases), leave small gaps (up to 8 % of a segment at each end), and each has its own strength
(`--drive-strength-jitter`, default +-45 %) and on/off times (`--drive-time-jitter`, default +-35 % of the fade).
Each segment keeps the whole arc's kernel scale, so the segments together give about the arc's field. Deposit
sources (LIPs, hotspots) are not cut.

o8 `s41` Swiss f4 settings, 400 My, segments 15 deg (`seg15_o8_swiss_f4_b20_f50`) against straight arcs
(`nometa_o8_swiss_f4_b20_f50`): 77 sources (27); peak drive 68.5 km/My (57.5, from the strength jitter); land 40.5 %
(43.5 %); Tmax 84.8 km (75.1); ledger 6.9e-8. The arcs bend and break, the belts and coasts change, but the ocean that
opens at the breakup rift is still an oval: one smooth upwelling opens a smooth hole whatever the source line looks
like. The rift must follow weak crust (heating-driven rifting, the next step) to break the oval.

**Irregular LIPs and island shapes (2026-12-18).** Flood basalts already pond on the terrain (priority flood from the
vent in `BuildLobateLipFootprint`), but the lava's slope cost was the same in every direction, so on flat interiors
they were discs. The cost and the reach limit now carry a seeded lobe factor, `exp(0.45 sin 2t + 0.30 sin 3t + 0.20
sin 5t)` around the vent, so flows run out as tongues. Hotspot deposits (`MantleDepositCS`) give each LFO pulse its own
island shape: a seeded long axis, a stretch of 1.2 to 2.5 (area kept), a bend that makes crescents, and 3- and 5-fold
lobes on the outline. On continent, the deposit rate is `1 - 0.7 trait` (0.3 to 1.7): melt rises through weak crust. Large pulses erupt 2.5 to 5 times the
base rate. Where the crust is at most 34 km thick (ocean and growing islands: Airy puts 34 km at -0.3 km, above the
sea), `--eruption-ocean-share` of the pulses are large (default 0.6). On thicker crust 30 % are, with their excess size
scaled by `--eruption-land-scale` (default 1.0): hero stratovolcanoes on land. A magma-head height limit
(`1 - smoothstep(4, 6, freeboard_km)`) tapers the deposit, so volcanic piles spread rather than spire above 6 km. o7
at 430 My, volcanic island cells above the sea: 62 before large pulses, 1782 with every ocean pulse large and 15 % on
land, 1370 at the defaults (`islands2_o7`).

**Heat-driven rifting.** `SphereRifts.cpp`. Continents insulate
the mantle: at each capture a heat field on an order-4 grid relaxes (80 My, `k_MantleHeatTauMy`) toward the continental
fraction (T > 25 km) smoothed with a 1500 km Gaussian. When its peak passes `--heat-threshold` (0.62) on continent, and
`--rift-cooldown-my` (55) has passed since the last rift, a rift is placed: from the hot spot, the weakest of 18
headings, then a walk in 100 km steps both ways that turns up to 30 degrees toward the weakest crust 400 km ahead,
until ocean, cold mantle, a stiff craton or 3500 km. The line becomes source segments of 500 km (`--rift-radius-km` 260), scaled so the chain peaks
at `--rift-speed` (35 km/My), switched on over `--rift-ramp-my` (40) and off after 160 My; a breakup flood basalt
erupts over the hot spot 5 My later. The heat within 3000 km resets. Sources go into 96 reserved slots of `Sphere.MantleSources` (now host-written). `summary.json` lists
`heat_rifts`.

o7 `s41`, Voronoi 500 km, segments 15 deg, 500 My (`vor500_heat2_o7` against `vor500_sched_o7`): rifts at 120, 210,
290, 370 and 460 My, each 4000 km (the walk reached its limit both ways every time). The rifts start where the
continents are big and the timing comes out of the run. But the openings are still ovals: the upwelling kernel pushes
crust away from the line in all directions whatever the line's path, so the shape of the opening is the kernel's.
CFL 0.54 (scheduled 0.35): dt comes from the scene's peak drive, which does not include rifts placed later.

Swell is shared, not stacked: the dynamic-topography kernel is at least 1800 km wide, wider than a segment, so every
segment carrying the full swell summed it to the 2.5 km clamp over the whole rift (+2.2 km at 490 My), and the rift
floor stood above the sea inside a flooded ring. Each segment now has swell / count (rift segments and the segmented
drive arcs alike). `vor500_heat3_o7`: rift swell 1.1 to 1.2 km at most, the raised floors are gone, ledger 1.1e-9.

## The timeline (`Timeline.hpp`)

`Timeline` owns the time of a run: the step length, the time now, and the steps at which each listener is due. Nothing else decides when something happens.

- **`SlowProcesses`** (every `k_SurfaceUpdateMy`): sea level, basin targets, plate bending and rifts. Only this listener writes what the physics reads.
  The interval is 0.2 My since 2026-12-26 (her decision, for new planets), or one step where a step is longer (order 7 and below). It was 1 My. The crust moved under the old basin map, so the fill made knobs on the wrong cells.
  Rifted plateau, 387 to 445 My, order 8: 5.1, 3.5, 0.07 and 0.00 knobs per million km2 of filled ground with 3, 1, 0.2 and 0.1 My, and 23.5, 16.7, 12.7 and 12.1 million km3 of fill. A whole run at order 8 takes about 11 minutes with it. Planets made before (the four chosen ones) come from the program of their time and do not repeat with this one.
- **`SavedFrame`** (`--capture-every-my`): only watches. It measures the surface as it is now, with the plate bending of the last slow update, and writes nothing back.
  Until 2026-12-26 each saved frame was also a slow update, so frames between whole My changed the planet: at order 5 and 200 My, 5 % of the land stood in another place with a frame every 0.7 My. Test C10.
- Each listener is due at the start, at the step nearest to each multiple of its interval, and at the end.
- The step has one length for the whole run, from the strongest drive of the span. So the span still changes the planet a little.

## Checkpoints (`Checkpoint.hpp`, `SphereCheckpoint.hpp`)

A checkpoint is the whole state of a run at one moment, in one file. A run that goes on from it gives the same bits as a run that never stopped (test C12).

- `--checkpoint-every-my=50` writes one every 50 My and one at the end. `--stop-my=200` writes one at 200 My and stops. The length of the step and all due times stay those of the whole span.
- `--resume=<file>` goes on. Give the options of the run again. Options that set the start (planet, seed, span, outline, drive) must be the same: the file has a hash of the start, and another start is refused.
  Other options may change (`--wear`, `--argand`, `--capture-every-my`), so one checkpoint can have several futures. The output folder has only the frames from the checkpoint on.
- **The moment is before all work that is due then.** The slow update of that time belongs to the run that goes on. So the end of a run, which is always a slow update, never gets into a checkpoint.
- **What is in it:** every buffer that `CreateSimResources` makes with `createState`, `createHostState` or `createEmptyState`, and `HostRunState` (live mantle sources, heat under the continents, rifts, the active flood basalt, the volume at the start, desert time).
  A new buffer that a later step reads must go through one of these. The maps of the markers are in it too, because a frame at that moment shows them.
- **What is not:** all that a step makes again before it reads it (solver, drive, mantle swells, arcs, connected ocean).
- Zero one block of the file and go on: the planet differs. This was done for each block (2026-12-26); only `Host.RiftEvents` changes no field, because it is the list for `summary.json`. At a time when a slow update is due, the sea state, the basin targets and the plate bending are made again, so only a stop between two updates tests them.
- The file has the name `.part` until it is whole and on the disk. Raise `k_CheckpointVersion` when the meaning of a block changes, such as the layout of a marker.
- Size: 7 MB at order 5, 450 MB at order 8, 1.8 GB at order 9.
- Order 8 (Rifted plateau, stop at 252 My): all 34 fields of all 90 frames the same (2026-12-26).

## A new order during a run (`SphereRefine.hpp`, `CellSplit.hpp`, `MarkerSplit.hpp`)

`--resume=<checkpoint of order 8> --order=9` splits every cell in four and goes on. Give the other options of the run again. The split is a file of its own (`checkpoint_0430.0my_order9.ckpt`), and the run starts from it as from any checkpoint. It goes up one order at a time.

HEALPix is nested: cell p has the children 4p to 4p + 3, all of one area. So a split needs no resampling between two grids, and "the mean of the children is the parent" is the law of mass.

- **Thickness:** a plane through the parent, from a least squares fit to its four neighbours. The offsets of the children add up to zero, so the mean stays. The slope is cut until no child leaves the range of the parent and its neighbours. At a cliff the slope is zero, so a coast stays a coast and gets no false ridge.
- **Parts of the crust** (volcanic crust, basalt, basin fill, thickness x stiffness, thickness x damage): the plane belongs to their share of the thickness, weighted with the thickness of the children. So the sum stays, and thin crust gets no impossible stiffness.
- **Sea floor:** its age has a slope too. The child of a continent can be thin enough to be sea floor. It takes the age of the sea floor beside it. The height follows from the age.
- **Markers** keep their place and their words. A child needs three; the missing ones are copies of the nearest markers of the parent cell. Without them the marker pass takes the child for new crust and gives it basalt and a new terrane. A copy turns its deformation into the axes of its new place.
- **Sums over cells** (`ArcBudget`) grow by four, because a cell has a quarter of the area. The start volume is state (`Host.StartVolume`), because the noise of the start is another planet at another order.
- **The moment** must be a slow update. The sea level, the basins and the plate bending are then made again at the new order at once. The time moves to the nearest step of the new order, less than one coarse step.
- **A new block needs a rule** in `k_BlockRules`. Without one the split stops.

**The split adds no detail.** It gives the same planet without stairs. The physics makes the detail, in the My that follow. Rifted plateau, split at 430 My and run for 15 My at order 9 (2026-12-26): the same land and sea on 99.6 % of the planet, heights 51 m apart (rms, on land), highest point 4.58 against 4.57 km. Coasts and scarps get finer. The inside of old, wide ranges does not: half of the inland cells of order 8 have less than 7 m of relief between their children.
Order 9 needs about 8 GB on the GPU and 12.5 s per My (order 8 alone: about 1 s). Test C13, and `CellSplit` and `MarkerSplit` in `planet_continuum_tests`.

## Captures (sphere)

The sheet is 3 x 2 panels (2304 x 768): atlas, thickness, mantle / trait, strain rate, motion. The mantle panel shows
the source map (red upwelling, blue downwelling), coastlines, and the drive as arrows (full cell length at 50 km/My).
The motion panel shows the atlas, dimmed, with the crust velocity as arrows (fainter over ocean, where the crust moves
with the drive). The final polar sheet shows atlas, motion and mantle for both hemispheres.

The smallest capture interval is one time step (`dt`: 0.36 My at order 7, about 0.18 My at
order 8); `--capture-every-my` rounds to steps.

`scripts/continuum/make_sheet_video.py <capture dir> <My per frame>` writes `sheet.mp4` (labelled panels, time) and
`atlas_mantle.gif` (atlas and mantle, every 5th frame) with ffmpeg. Use `--capture-every-my=1` for a smooth video.

**Shelf measure.** At each capture, `summary.json` gets one `shelf` entry (`MeasureShelf`): land, crust and shelf
area as fractions of the sphere, shelf area as a fraction of crust area, coast length, and mean shelf width. A shelf
cell is crust below sea level and above the ocean floor (`k_OceanFloorKm`), with the atlas elevation law. Coast length
is the sum of the mesh edges between a land cell and a water cell. Mean shelf width is shelf area / coast length.
The console line prints the final shelf fraction and width. `scripts/continuum/plot_shelf.py <png> <label>=<dir> ...`
plots the entries over time.

## Denudation sink (sphere)

### How fast land wears (2026-12-25)

Steep land wears, a flat plateau does not. `WearStepCS` finds the crust that each cell loses in a step, `DenudeSinkCS` removes it, and the markers add the same number to `worn_km`.

`wear = 0.85 per My x h x (cell / 25 km)^-0.5`, with `h` the rms height step to the four neighbours (the sea counts as 0). Gravity scales it, as it scales the rivers. Nothing wears below 0.2 km above the sea.

- **Where the numbers come from:** our own erosion program with its default K (`PlanetErosionPatch`, 1.25 km cells, no ice, three places of our planet, up to 22 My). The rock that left each block of 25 km was compared with what a planet
  cell can see. Relief explains the wear (power 0.98, rank correlation 0.81), height almost not (power 0.13). Young, rough land wears up to four times faster for the same step; the factor settles after about 14 My, and that value is used.
  At 12 to 100 km cells the same place needs a smaller factor on larger cells, hence the power. Orders 6 and 7 then give the same planet (mean land 1.13 and 1.19 km).
- **A new K in the erosion needs a new factor here.** The river law of 2026-12-27 (steepness power 2, K 4e-6) asks for about half of 0.85: on eight regions of 5 km cells without ice, 2 to 5 My, the factor fell from 1.37 to 0.72 per My. So `--wear=0.5`, the default, is now about "as in our erosion".
  A first estimate: cells of 1.25 km and longer runs, as in the first fit, are still to do.
- **`--wear=S`** scales it: 0.5 = default (the author's choice, 2026-12-25), 1 = as in our erosion, 0 = none. Tune it together with `--argand`.
- **Before:** every km above the plains wore 0.016 mm per year, steep or flat (`--denude-tau-my=420`). High ranges lost 0.09 mm per year (99th percentile), real ones lose 0.2 to several. With `--wear=1` and Argand 0.6 it is 0.65.
- **More wear needs more mountain building**, and a higher `--argand` gives it. Order 6, our planet at 425 My (old wear, Argand 0.32: mean land 1.86 km, 30 % land):

  | `--wear` | `--argand` | Mean land | Land | Land that lost over 40 km of rock |
  |---|---|---|---|---|
  | 0.5 | 0.45 (default) | 1.56 km | 29 % | 1.9 % |
  | 0.5 | 0.6 | 1.84 km | 28 % | - |
  | 1 | 0.32 | 0.77 km | 27 % | - |
  | 1 | 0.6 | 1.21 km | 27.5 % | 7.4 % |
  | 1 | 1.2 | 1.72 km | 24 % | 7.4 % |

- **Worn rock feeds the arcs.** What sinks at the trenches pays for the new crust of the arcs first, and the forearcs give only the rest (`ForearcSinkCS`). Before, the continents paid twice.

Removing 1 km of crust lowers the ground by 0.15 km, because the column rises back as it thins. Transport along slopes (tried 2026-12-16, removed) could not lower flat high ground.

**Where the worn rock goes** (`k_Denude*Share`): half goes back as crust on submerged margin crust (T > 20 km, freeboard <= 0,
weighted toward the shallowest cells; `DenudeDepositCS`), a fifth fills closed basins, and 30 % leaves the model at the
trenches. The parts must make 1. A step with no margin cell sends all its volume out. `ArcBudget[1].zw` holds the volume
that left; `summary.json` has `denuded_lost_vol_km3`. The "deep fill" in the results below went into the sea floor and raised
the sea too far; it is gone.

Results of the old law: o8 `s41` 400 My with the standard flags (`--land-fraction=0.65 --cycle-style=dispersed --argand=1.2 --ex-w=0
--channel-scale=0 --trait-span=2.5 --rheology-n=3.0 --arc-rate=0.6 --flexure-te=40 --flexure-gain=1.25`, as Neon's
`u54_o8_s41_400my`), land at the last raw frame (390 My, `--dump-raw-window=380,400`), BARKBOX:

| Run (tau My / margin / trench) | Land | < 0.5 km | > 2 km | > 3 km | Mean / p50 / p90 / max (km) | Sea (km) |
|---|---|---|---|---|---|---|
| off | 43.3 % | 8.3 % | 43.4 % | 25.0 % | 2.14 / 1.75 / 4.39 / 8.63 | -0.66 |
| 300 / 0.7 / 0.2 | 29.7 % | 34.5 % | 24.6 % | 11.7 % | 1.31 / 0.84 / 3.19 / 6.81 | -0.01 |
| 300 / 0.7 / 0.3 (no deep fill) | 49.5 % | 32.0 % | 22.6 % | 11.9 % | 1.32 / 0.88 / 3.24 / 7.47 | -0.68 |
| 100 / 0.9 / 0.05 | 20.1 % | 45.2 % | 16.9 % | 6.2 % | 1.00 / 0.62 / 2.59 / 5.38 | -0.03 |
| 100 / 0.9 / 0.1 (no deep fill) | 55.0 % | 53.9 % | 10.3 % | 4.7 % | 0.80 / 0.44 / 2.04 / 6.05 | -0.69 |

The sink brings the plateau down (median land 1.75 -> 0.84 km at tau 300, land above 3 km 25 -> 12 %) and the margin
deposit grows crust area (66 % -> 67-70 %). Deep fill as written over-sizes the sea level effect: 2.1e8 km^3 over
about 1.7e8 km^2 of ocean raises the sea about 0.65 km and drowns a third of the land. Real deep-sea sediment compacts
and much of it subducts. Until that is modelled, use no deep fill (margin + trench = 1). Cost: wall 142 s off, 146-154 s
with the sink. Ledger 4e-9 to 1e-7. An earlier A/B on the code defaults (land fraction 0.30) is superseded by this one.

**Margin pile-up, fixed (2026-12-18).** The first deposit favoured the shallowest margin cells, and the sink shaved
anything above the reference sea, so 10-12 % of all crust locked onto one flat level (freeboard 0, elevation
-0.5 km). Flexure and dynamic topography then flipped that plain between land and sea pixel by pixel in the atlas.
Now each margin cell has room, the crust it can take before its top reaches `--denude-shelf-km` (default 0.15)
below the reference sea; a step places min(margin share x removed, total room) in proportion to room (deeper cells
take more), and the rest leaves with the trench share. Crust within 20 m of the reference: 12.3 % -> 1.3 %; 2.5 %
now sits at the shelf target. That target (-0.65 km) is about 20 m from the capture sea in these runs, so some
speckle can remain; try `--denude-shelf-km=0.3`. The real fix is to measure against the actual sea level per step.

o8 `s41` 400 My, standard flags, tau 300 / margin 0.7 / trench 0.3 with the fix: fbm land 45.4 %, median 1.00 km,
> 3 km 13.1 %; cratons with wide belts (`--belt-freq=2 --belt-width=0.18`) 45.9 %, 0.98 km, 12.3 %. Wall 145-148 s.

**Inland lakes from the deposit, fixed (2026-12-18).** The deposit treated every submerged cell with T > 20 km as
margin, inland foreland basins and rifts included, and filled them to the shelf target, a few metres from the capture
sea; a -50 m dynamic topography dip then flooded them as flat lakes (flooded continental cells, T > 30 km: 3.8 % with
the sink off, 11.4 % with it on). Now:

- Margin room needs an edge neighbour of oceanic crust (T <= 20 km). Inland basins keep their depth: they are lakes,
  for the planned lake solve (spill height), not shelves.
- The sink and the room measure land height against the sea of the last update (`Sphere.SeaState`, written
  by the CPU after each solve), plus dynamic topography, not against the fixed -0.5 km.
- The sink relaxes land toward `--denude-floor-km` (default 0.2) above that sea, not to the sea itself, so plains stay
  clear of dynamic topography dips.

Swiss f4, tau 300 / margin 0.7 / trench 0.3, 390 My: flooded continental 11.4 % -> 4.5 % (off: 3.8 %); the rest sit
in dynamic topography lows (median -0.17 km). Sea -0.81 km (was -0.66: less crust fills the basins), land 43.3 %,
median 1.23 km (was 0.99), > 3 km 16.0 % (was 12.4 %). Run `floor_o8_swiss_f4_t300`.

## What a marker remembers of wear and damage (2026-12-24)

- **`worn_km`:** the rock that the denudation sink took off the top of the crust, by the same law as `DenudeSinkCS`. Basin fill lies on top and goes first, so it does not count.
  New crust (an arc, a hot spot, a flood basalt plateau) starts at 0. It has 11 bits in steps of 0.05 km up to 102 km, rounded by chance, because one step of time wears less than that.
  Against the wear rebuilt from the frames, with the old law: mean 2.0 and 2.0 km, correlation 0.94 where the crust moved least. `--erosion-d` is not in it.
- **`peak_damage`:** the greatest damage, 8 bits from 0 to 1.5. `Sphere.Damage` is thickness x damage. Until 2026-12-24 the markers read it as damage, so they saw about 35 times
  too much: half of the land was at the limit, and rift eruptions, the lowest metamorphic grade and the kind of shelf sediment came from that.
- **`meta_grade`** comes from the greatest thickness, so it is the grade at the bottom of the crust.
- **`cold_strain`:** the strain that cracked the rock which is now at the surface, 12 bits from 0 to 4.095. Each step adds the strain rate (`edot`, only above 1e-3 per My) and takes away a share `wear / 15 km`, because wear brings up rock
  that was too warm to break. The 15 km belong to the heat flow of Earth (0.09 W/m2) and shrink as the heat flow grows. New crust starts at 0. On rock that can be followed the marker is 1.01 (5 My) to 1.06 (425 My) times its rule (median).
- **`rock_uplift`:** how fast thicker crust lifts the rock, before the wear, in km per My (= mm per year), the mean of the last 7.5 My along the rock. It is 0.15 x (new arc crust - thickness x divergence), 16 bits in steps of 0.0001. Sea floor that
  arrives at a coast is no squeeze. Not in it: the bending of the plate, the mantle swells and hot spots. Against the height change of the rock plus its wear, inland: correlation 0.80, slope 1.03. The old rule of the patch tool (height change of a cell) had 0.24 and 0.19.
- **`warm_carbonate_km`, `cool_clastic_km`:** the shelf rock that is left, steps of 0.01 km up to 20.47. Where the planet lays its worn rock on a margin (`DenudeDepositCS`), the marker gets that thickness, as clastic rock. Other shallow sea grows 40 m per My,
  limestone in warm clear water. Wear takes shelf rock first, both kinds in the shares that they have. `Sphere.WearStep` holds the laid rock as a negative number.
- **`land_my`:** My since the rock came above the sea, -1 under it. Land at the start has the age of the run. It agrees with a walk back over 150 My for 97 % of the land (order 6).
- **`hot_my`:** My since the crust was stretched or magma came in. Crust that never was has the age of the run.
- **`volc_intensity`** has 4 bits.
- `--capture-every-my` does not change the planet ("The timeline").
- **`terrane_id`** ("Terranes" below).
- None of these acts on the crust: heights, terranes and velocities stay the same bit for bit.

**The order of the markers in a cell** comes from a hash of their place, and for two markers at one place from their content (`OrderTiedMarkersByContent`). It must not come from the slot, because an atomic counter gives the slot. Two markers can round to one place (steps of about 0.4 m), and then they move as one for good.
Order 8 has a few such pairs; until 2026-12-26 they changed the last digit of a few averages from run to run. Proof: a program that turns the slot order round gives the same bits (34 fields, 90 frames, order 8). With many pairs, forced in a small run, the slot order changed the whole planet.

## Desert time

The erosion wants to know how long each terrane was dry lowland (0.05 to 0.7 km above the sea) between 15 and 35 degrees of latitude: that made its sand. `planet::patch::DesertClock` counts it on the CPU at each slow update, as a mean over the cells of the terrane, and the frames have it as `desert_my`.
It only counts, and nothing in the physics reads it. It is state (`Host.DesertMy`), so a run that goes on keeps the count. Test C14 counts it again from saved frames.

## Terranes

A terrane is a piece of crust with one origin. Each marker carries the id of its terrane; the patch tool gives each terrane its rock layers.

- **At the start** (`SeedTerraneIds`): a craton is split into blocks about 1,600 km wide with bent borders, and no block crosses the border of its craton. A weak belt between two cratons is one terrane, and so is each plateau in the ocean. Until 2026-12-26 the terranes were coarse blocks of the grid, with straight borders (test C11).
- **During the run:** arcs, new crust, traps and hot spots make terranes. Arcs and new crust take one id per province and 20 My. A province is a fixed place with the same bent borders. New crust had 4 My before, and margins were full of thin strips.
- **Ids:** below 8,192 the start, above it the run. An id of the run is a hash, so two far terranes can share one. No id is used up.
- **Small pieces:** in the saved map a piece under 10,000 km2 (about 100 km wide) takes the id of the neighbour with the longest shared border (`WeldSmallTerranes`). Islands keep theirs. The markers keep the true origin: a merge inside the run would lose the history of small pieces for good.
- Order 7, 445 My: 453 ids where there were 887, and 210 single cells where there were 983. All other fields are the same bit for bit.

## Depressions (sphere, 2026-12-18)

At each capture the CPU runs a priority-flood (Barnes, Lehman and Mulla 2014) on the atlas surface, seeded from the
true ocean (crust <= 20 km below the sea): each cell gets its spill height, the lowest level at which its water reaches
the ocean. Cells more than 20 m below a spill height above the sea, and below-sea basins with no path to the ocean, are
closed depressions; `depression_depth_frames.f32` (raw frames, `depression_depth_file` in `raw_frames.json`) holds the
depth below the spill height, and `summary.json` has `depressions` (count, cell share, max depth, spill range).

L0 does not draw these as lakes. Filling every closed depression floods the smooth L0 surface (o8 `s41` Swiss f4,
400 My: 562 basins, 5.2 % of all cells), and a breach depth for the river cuts L0 cannot resolve (Lindsay 2016) is a
fudge (0.3 km: 131 basins, 1.3 %). Whether a depression holds water is the result of river incision, sediment infill
and climate: L1 erosion decides it. L0 keeps the depressions alive (the margin deposit skips inland basins) and hands
their depth to L1.

**Partial basin infill (`k_DenudeBasinShare`, `k_BasinHalfFillMy`).** A fifth of the denuded volume goes into closed inland basins. Every 0.2 My the depression solve writes a fill
target per basin cell to `Sphere.BasinTarget`: a flat floor a part of the basin's depth up from
its deepest point. The part is so large that a basin fills half of the depth that it has left in 5 My at most, however often the target is set. So a deep basin stays a basin (Baikal: about 7 km of sediment under
1.6 km of water). The sink fills basin cells by room up to that target, and never denudes a basin cell (so the room it
counts is the room the deposit pass sees; the ledger closes). Sink partials are now float4 (removed, margin room,
basin room); `ArcBudget[2]` holds the basin placement and the cumulative infill (`basin_infill_vol_km3`).

The infill is crust (2800 kg/m3) in the Airy measure: raising a floor by dh takes 6.6 dh of thickness. Sediment
(about 2400) replacing water would take about 2.6 dh, so L0 overstates the infill thickness about 2.5x; the floor
height is right.

**Infill record.** `BasinFill` (km per cell) holds the infill thickness and moves with the crust like `Volc` (upwind
tracer in the advection and channel passes, `BasinFillStage1`/`Scratch`, copy-back). The deposit pass adds to it; the
sink strips it first when it denudes a cell (infill is on top). Raw frames: `basin_fill_frames.f32`
(`basin_fill_file`). The record does not set the marker family: the family sets the stiffness (Trait) of the whole
crustal column, and a stamp of sandstone/shale on 0.5 km of cover made 20 % of continental area soft (stiff fraction 60 %
-> 39 % at 390 My, pixel noise in orogens). Read the cover from `BasinFill` over the basement family.

**No metamorphic relabel.** Markers once became metamorphic (stiffness 0.10) when unroofed by 15 km. Because the family
sets the stiffness of the whole column, that made exhumed granitic cratons weak (stiff continental fraction at 280 My
0.594 without the guard, 0.628 with granitic spared) and made collapsing orogen belts stiff (shale -0.70 -> +0.10,
about 4000 cells at 120 My), against the Wilson cycle (old sutures stay weak and rift again). The relabel is off; the
board has the surface-only label.

o8 `s41` Swiss f4, tau 300, margin 0.5 / basin 0.2 / trench 0.3, fill 0.5, 390 My (`basin_o8_swiss_f4_b20_f50`)
against the same run without basins (`floor_o8_swiss_f4_t300`, margin 0.7):

| Basins with max depth | No infill | Infill |
|---|---|---|
| > 0.25 km | 124 (20.7 Mkm2) | 71 (6.7 Mkm2) |
| > 0.5 km | 59 (13.5 Mkm2) | 24 (1.9 Mkm2) |
| > 1.0 km | 16 (7.4 Mkm2) | 3 (0.4 Mkm2) |
| deepest | 2.70 km | 1.66 km |

Infill 2.8e8 km3 over 400 My, ledger 1.4e-9, land 43.7 %, median 1.31 km. More small shallow basins (1124 against
567): partial fills split some large basins.

## Drive coupling: basal drag (sphere, 2026-12-18)

The drive is a basal drag, not a force on a stiff plate and not a set velocity. Per land cell the solve balances
`a (v - U) = div(tau) - grad(GPE)`: `U` is the mantle velocity (`DriveIn`), `a = th + AFloor` the drag, and the
sheet stiffness `C ~ LC^2 th 2^(span trait)` smooths the drive over `L = sqrt(C / a)`. Both scale with `th`, so `L`
does not depend on thickness: at Argand 1.2, about 1440 km for a craton, 660 km for normal crust and 290 km for a belt.
A rift upwelling pulls each cell over it outward, so an opening takes the shape of the drive (ovals), whatever the
strength. Run `vor500_heat3_o7`: within 500 km of a rift, crust of all strengths opened; at 460 My the opened crust
was stiffer than its surroundings (trait +0.40 against +0.14).

Lower drag is the same as a lower Argand number: dividing the balance by `f` turns drag x 1/f into `C` x f and GPE x f,
and `--argand` scales only `C`, so it lowers drag without faster orogen collapse. At 0.2 (the lowest
the parser and the `LC` formula allow; the default is 0.45): `L` about 2.4 times longer, opened crust weak (trait -0.27 against +0.35), and
stiff crust 500 to 1000 km from the rift stays closed. Cost: about 2x solver iterations. The 500 km core of a rift
still opens whatever the crust.

Rejected: flank pull (downwellings on both sides of the rift, no upwelling under it). Under drag, each downwelling pulls
all crust within reach toward it, so continents gathered into one blob (land 13 to 31 %, CFL up to 87) and no rift
opened. The code was removed.

## Trait field (sphere, 2026-12-18)

The seed makes convex cratons: the cells of a spherical Voronoi diagram on noise-warped
positions (`--voronoi-cratons`, default 28 seeds on the whole sphere). Weak belts run along the cell edges, with a
half-width of `--voronoi-belt-km` times a noise factor of 0.7 to 1.3, so no belt is
thinner than about 350 km and the belts form a connected suture network. Each craton has its own stiffness (+0.55 to
+0.95); 15 % are weak mobile blocks (-0.35 to -0.15). Three other seeds are gone (noise by rank, round cratons, Swiss
crests): the last made long, thin, folded ribbons.

Per-edge belts (2026-12-18): each cell edge (seed pair) decides for itself. `--voronoi-belt-share` (default 0.7) of the
edges have a belt; on the others craton meets craton, which gives craton-craton collisions and narrow, high ranges.
Each belt's width is `--voronoi-belt-km` (default 700) times `2^(spread * u)`, u uniform in -1..1,
`--voronoi-belt-spread` default 1.0 (350 to 1400 km). With a belt on every edge, all convergence went into the belts
and the continents moved as cubes in a bowl; the author judged `edge_s70_l55_o7` (share 0.7, land 0.55, Argand 0.2)
more varied: less uniform interior plateaus, and more relief between ranges and plains.

o8 `s41` 400 My, standard flags: the hypsometry barely moves with the seed (off: median land 1.75 km fbm, 1.70 km
cratons; with tau 300 / margin 0.7 / trench 0.3: 0.88 and 0.87 km). The seed changes where strain localizes, not the
height distribution; judge it by eye (`crat_o8_*` against `den3_o8_*` in `build/planetgen_captures/2026-12-18`).

## Sea level (sphere)

The sea holds the water of the planet file (`Water`, with the density from `Salinity`), and the amount never changes (2026-12-25).
Every 0.2 My (`k_SurfaceUpdateMy`) `SolveSeaLevelForWaterVolume` finds the level at which the surface holds that volume, with the depth of the sea floor from its age, trenches,
flexure and swells. The wear and the volcanoes measure height against that sea until the next update. The same update sets the lakes, the basin targets, the bending of the plate and the heat rifts. Saving a frame changes none of them (test C10); until 2026-12-25 all of this happened only when a frame was saved. A planet with no water has its sea level at its lowest point.

- **Size matters.** One Earth ocean on a planet of 0.6 Earth radii is 2.8 times as deep, and drowns it.
- The sea floor starts with the depth of its age (60 My). With a flat floor at -4 km the sea fell by about 1 km in the first 5 My.
- Three laws came before: a volume that followed the area of the basins, the volume of the first step, and a fixed level. The first one was there because continents grew thicker without wear and
  the sea drained. With wear it is not needed: our planet at order 6 over 600 My has its sea between -1.4 and -0.9 km, and land between 28 and 39 %.

## Slice: erosion on one region (offline experiment, 2026-12-08)

`scripts/continuum/continuum_slice.py` amplifies one region of a sphere run with an erosion layer (fastscapelib,
GPL-3.0, offline only; the erosion parts come from `scripts/planet_slice.py`).

1. Run the sphere with raw frames around the time you want. Keep the same `--span-my` as the run you picked the
   region from: `noise_earth` builds its mantle schedule from the span. Example:
   `--order=8 --span-my=500 --capture-every-my=1 --dump-raw-window=76,86` (o8 raw frames are 19 MB each; the window
   keeps the dump small). The run writes `raw_frames.json`: time and sea level per raw frame, and the elevation
   law, so that readers such as PlanetView keep no copy of its constants.
2. Save the inspector's ROI text (Shift+Drag, copy) to a file.
3. `python continuum_slice.py --run <capture dir> --roi <roi file> --params slice_params.json --size 1024 --out <dir>`

Outputs: `0_sheet.png` (the sheet's elevation, bilinear on the cells), `1_fields_uplift_trait_damage.png`,
`2_eroded.png`, `2b_drowned.png` (the sea raised by `drowning_m`: flooded valley mouths), `3_rock.png` (pink: craton
basement; strata colours; dark: basalt), `eroded_m.npy`, `slice.json`.
The uplift rate is the change of `T` between the two raw frames around the ROI time, times `1 - rho_c / rho_m`
(km/My = mm/yr). The surface relaxes toward the sheet's elevation moved forward at that rate, so the slice follows
the sheet during the erosion run (a closing strait keeps closing). The coast is free: fractal noise (`noise_m`,
`noise_hurst`, `noise_largest_km`) goes on land and sea, the sea is 0 m, erosion runs only above it, and rivers grade
to the shore. Rock types blend over smoothstep ramps with fractal noise on their input (`craton_trait_lo/hi`,
`volcanic_lo/hi`, `rock_edge_noise`), so their borders are soft and irregular. All of these are art parameters. `slice_params.json` holds the erosion values from the plate-era slice tests (K 4e-6, kd 1.5 m^2/yr,
MFD 1.1, 3 My). A 1024-pixel patch takes about 6 minutes on the CPU.

## Velocity solve (sphere)

The solve finds the sheet velocity `v` on land cells from `A v = f`, with `A v = a v - div(tau(v))`: drive coupling
`a`, and the England and McKenzie (1982) stress `tau` from the strain rate (`PtCellGradCS` and `PtEdgeTractionCS` give
the edge tractions). Ocean cells take the drive.

The solver is BiCGStab (van der Vorst 1992) preconditioned with one geometric multigrid V-cycle. It stops the run when a step
ends above the tolerance (1e-3 relative): a velocity that did not converge is wrong, and its frames look valid.

The first solver was an accelerated pseudo-transient one (FastIceFlo; Sandip, Raess and Morlighem 2024). It is gone since
2026-12-25: with n = 3 rock it converged only in the first steps on a grid of 400 km. There it agreed with this solver to 0.02 of 19 km/My.
The names that start with `Pt` (`PtCellGradCS`, `PtEdgeTractionCS`, `pt_iters_*`) come from it.

**Solver log (2026-12-16).** Each run writes `solver_steps.csv` (step, time, iterations, relative residual before the
first iteration and at exit), and `summary.json` gets `pt_iters_p50_p90_p99`, `pt_iters_cap` (80,
`k_BicgMaxIters`), `pt_steps_at_cap` and `pt_iters_histogram`. Reference run (`s41` dispersed, n = 3, gain 1.25):

| Order | Steps | p50 / p90 / p99 | Max | At cap |
|---|---|---|---|---|
| 7, 240 My | 674 | 6 / 8 / 12 | 22 | 0 |
| 8, 400 My | 2581 | 7 / 10 / 14 | 33 (at 1.7 My) | 0 |

The tail is the first 7 My (the start state settles) and a few single steps later (33.6, 51 and 252 My at o8). The
residual before the first iteration is 0.5-1 of `|f|` even though the previous velocity is the start: in a
high-contrast operator a small change in the stiff regions gives a large `A x` change, so it measures little.
n = 1 at o7 gives max 12 (against 22 for n = 3): the lagged nonlinear viscosity makes about half of the tail.
The histogram dips at 11 and rises at 12-13: the restart every 10 iterations (`k_BicgRestartIters`) costs about two.

**Tail trials (2026-12-16, o8 `s41` 400 My, Profile build, cap 80):**

| Trial | Mean | p99 | Max | GPU ms/step (solve) | Wall |
|---|---|---|---|---|---|
| base (edot tau 0.65 My, restart 10) | 7.33 | 14 | 33 | 83.3 (62.9) | 338 s |
| `--edot-tau-my=1.3` | 7.43 | 14 | 23 | 84.1 (63.6) | 340 s |
| `--edot-tau-my=2.6` | 7.60 | 15 | 43 | 85.5 (65.0) | 344 s |
| `--bicg-restart=20` | 7.29 | 13 | 28 | 83.0 (62.5) | 337 s |
| `--bicg-restart=1000` (none) | 7.31 | 14 | 29 | 83.1 (62.6) | 337 s |

The final atlases look the same. The maximum is a single step that moves between 23 and 43 with small changes, so no
knob removes it; a longer edot memory (`--edot-tau-my`, which under-relaxes the n = 3 viscosity) is not monotonic and
stays at 0.65 My. Defaults now: `--mg-max-iters=80` (insurance: no cost on normal steps; tau 2.6 would have failed at
40) and restart every 20 (`--bicg-restart`; float32 drift did not stall a run with no restart at all).

**Where the time goes (o8, Nsight GPU Trace, 2026-12-16).** One traced step (s41 at about 16 My, Profile, GPU clocks
locked to base, 9 BiCGStab iterations) is about 157 ms of GPU time. The GPU is busy for 95 % of the traced span: the
barriers between dispatches total 1.3 ms in 217 ms, and the idle time between submits (host round trips) is about 8 ms
per step. Every heavy pass is DRAM-bound (long-scoreboard stalls 85-97 %, DRAM 80-90 % of peak).

| Part of one step | Dispatches | GPU ms (base clocks) |
|---|---|---|
| `MgSetupProbe` (26 colours x 2 axes x 5 passes; now `--gal-assemble=probe` only, "Direct assembly") | 260 | 34.5 |
| `MgSetupRapL1`-`L7` and the rest of the setup | 36 | 13.4 |
| BiCGStab iterations (two V-cycles each) | 208 per iteration | 9.3-9.9 per iteration |
| `SmoothEdot.*` (`SmoothSweeps` = 162 at o8) | 162 | 18.3 |
| Rest of the velocity group, transport, markers, prep | about 50 | 4.3 |

`SmoothSweeps` grows as `(Lw/dx)^2`, so it is 4 times larger at each order; the probing count does not depend on the
order. Inside an iteration, the level 0 smoother sweeps take about 38 % and level 1 about 27 %.

**After direct assembly and the neighbour table (second trace, same step).** Setup 15.9 ms (`MgSetupAssembleL0`
2.6, `MgSetupRapL1` 6.4), BiCGStab 9.1 ms per iteration, `SmoothEdot` 1.8 ms for all sweeps (10 us each, was 113),
everything else about 5 ms. The iterations are now about three quarters of a step. o8 s41 400 My Release: 345.0 s
(probes) -> 263.2 s (direct assembly) -> 216.8 s (neighbour table), 84 ms per step.

**The neighbour table (`CellNbrs`, `CellNbrW`, `CellLand`, 2026-12-16).** Cell kernels found a neighbour through
`CellEdges` -> `EdgeCells` -> `OtherCell`, and loaded a 16-byte `CellCoeff` only to test it for land. The mesh now
stores each cell's 4 neighbours (`CellNbrs`, in `CellEdges` slot order) and its Laplacian weights
`invArea * L_k / max(d_k, eps)` (`CellNbrW`, static); `CellLandCS` writes one word per cell after `PrepCellsCS` (bit 0
the cell, bit 1 + k neighbour k; level 0 only). `SmoothEdotCS` reads only these and `SmoothIn`; `PtCellGradCS` and
the assembly use them for neighbours and land tests. The step-0 solve is bit-identical to before (42 dumped buffers
through 3 iterations); `SmoothEdot` changes by rounding (1.7 % of atlas pixels at 400 My). Most of the `SmoothEdot`
gain is cache, not bytes: its working set is now about 37 MB, inside the 4080's 64 MB L2, where the old one (about
110 MB of edge and cell data) went to DRAM on every sweep. Working sets that fit in L2 are the next lever for the
solver.

**Coarse residual: frame coordinates and 8 lanes per row (2026-12-16).** The level 1 residual ran at 35 % of DRAM
bandwidth, 3 % SM: one thread per row walked about 26 blocks, and the lanes of a wave read slots about 400 bytes
apart, so each step of the loop touched 32 cache lines. Two changes:
- `GalToFrameCS` writes each coarse level's `MgX` as `float2` frame coordinates (`GalXF`) before every residual, so a
  column gather is 8 bytes with no `CellPos` load and no basis. Alone this gave level 1 only 8-12 % (level 2+ 36 %):
  the gather was not the limit.
- `GalResidualCS` runs `k_GalRowLanes` = 8 lanes per row (CSR "vector" kernel): lane j takes slots j, j + 8, ..., so
  a wave reads consecutive blocks, and `WaveReadLaneAt` with `lane ^ offset` (a subgroup shuffle) adds the 8 partial
  sums. Level 1 residual 226-289 -> 117-130 us, at 92 % of DRAM bandwidth.
Per BiCGStab iteration (o8, base clocks): 9.07 -> 6.96 ms; level 1 2.93 -> 1.42, level 2+ 1.05 -> 0.61, level 0
unchanged at 3.98. Results change by summation order only (step-0 dumps within 7e-5 of each buffer's scale after 3
iterations). o8 s41 400 My Release: 216.8 -> 180.7 s (70 ms per step; 345.0 s at the start of 2026-12-16), iterations
7.31 mean, p50/p90/p99 7/10/13, max 29; o6 `--validation=full` clean.

**Assembled level 0 smoother, 16-bit blocks, fused sweep (2026-12-16).** The matrix-free smoother of level 0 is gone (2026-12-25). Level 0 is DRAM-bound (87-91 %), so only fewer bytes help:
- `GalPackHalfCS` (setup, every level that smooths) writes `GalBlocksH`: each block divided by its row's largest
  magnitude (`GalRowScale`) and packed as 4 halves in 2 words (`f32tof16` / `f16tof32`, so no 16-bit device feature).
  Only the V-cycle reads this copy; R A P and the smoother blocks read the float blocks, and BiCGStab applies the
  exact matrix-free operator, so the 16-bit error (about 5e-4 of a row's largest entry) only changes the
  preconditioner. Iterations did not change.
- In `assembled` mode level 0 smooths and takes its residual like the coarse levels (`GalToFrameCS`, then the 8-lane
  `GalResidualCS` or `GalSweepCS`) instead of `PtCellGradCS` + `PtEdgeTractionCS` + `GalJacobiFineCS`. With float
  blocks it moved the same bytes as matrix-free (163 MB of blocks per pass) and was no faster; with 16-bit blocks the
  level 0 residual is 212 us against about 320.
- `GalSweepCS` fuses the residual and the update: the first lane of a row applies `x += omega B S^-1 r` itself. This is
  safe because every lane gathers the old x from `GalXF`, not from `MgX`. A sweep is 2 passes (`GalToFrameCS`,
  `GalSweepCS`); `GalUpdateCS` is gone. With `--dump-groups`, the `DbgAfterPreR` copy no longer shows a sweep residual
  (sweeps do not write `MgR`).
Per BiCGStab iteration (o8, base clocks): 6.96 ms -> 6.18 (16-bit coarse levels, matrix-free level 0) -> 5.35
(assembled level 0, before the fused sweep). o8 s41 400 My Release: 180.7 s -> 167.0 (matrix-free level 0) -> 154.4
(assembled, unfused) -> 146.0 (fused sweep; 56.6 ms per step, 345.0 s at the start of 2026-12-16; iterations 7.31
mean, max 28, none at the cap). Two-pass R A P (2026-12-17, "Coarse operators"): -9.7 % against the same build on the
same day. At o7 the assembled level 0 is slower (4.35 s against 3.97 s for 100 My): there the matrix-free
working set is small enough to stay in L2. o6 `--validation=full` clean in both modes.

The Profile timers (`gpu_ms_*`) under-count this: `MgSetupGroup` is credited to the "solve" slot, and about 13 % of
the timer blocks are never collected (`gpu_blocks_seen` / `gpu_submits`). GPU timers exist only in the Profile and Debug
configurations (`RHI_GPU_TIMERS_ENABLED` is 0 in Release, so Release prints `gpu_timers: compiled out`). `TickGroup`
credits each collected timer block by its pass names (`GpuTimeBook`), because `LatestTimings()` is the previous group's
frame. Use the trace for the split: `capture_runner --mode gputrace --trace-start-submits 1500 --trace-submit-count 30`.

**A RunIf trial (2026-12-16, reverted).** A trial stopped the solve on the GPU (a convergence kernel wrote a run word;
N iterations per submit, each under Loom's RunIf). Results matched the host loop step for step, but it was slower: o8
136.6-138.0 ms/step against 130.5, o7 24.7-27.0 against 20.2. Each predicated pass that ran cost more (+14 % on the
solve at o7, +72 % at o8). The trace later showed that the host round trips are only about 8 ms per step, so the trial
had little to gain. The trial code was removed; these numbers are its record.

**The round trip, measured (2026-12-17, closed).** Each BiCGStab iteration is one submit (about 5 ms at o8) and a gap
of about 0.94 ms before the next. The host spends 0.27 ms of it in Tick (record and submit); the rest, about 0.67 ms,
is driver and OS latency from `vkQueueSubmit` to the GPU start. A readback from mapped host memory (no transfer copy)
changed nothing: o8 400 My 140.4 / 136.2 s against 137.4 / 136.5 s. Only fewer round trips would help (speculative
submits, or a GPU stop); the author closed the item at about 7 ms per step, as good enough.

Why not the pseudo-transient solve: its iteration count doubles per order (384, 1376 and over 2048 at orders 5, 6 and 7 on the Earth
scene at 150 My), so it stops at the cap at order 7 and diverges at order 8.

### The V-cycle (Galerkin, 2026-12-07)

- **Levels.** Level 0 is the simulation mesh; level k has order `order - k`, down to order 1 (48 cells). In nested
  HEALPix the children of coarse cell J are fine cells 4J to 4J+3, so the hierarchy needs no search.
- **Level 0 is matrix-free** (`PtCellGradCS`, `PtEdgeTractionCS`, `MgResidualCS`), as before.
- **Probing** (`GalProbeSetCS`, the operator, `GalProbeScatterCS`, every step). The level 0 matrix has 2x2 blocks (in
  each cell's tangent frame, `BuildTangentBasis`) for a cell and its neighbours and theirs. The CPU colours the cells
  so that no matrix row holds two cells of one colour (about 26 colours). Applying the operator to "frame axis k on
  every cell of colour c" then gives column k of every block of colour c, without overlap: 2 x colours applications
  give the whole matrix. `--gal-assemble=probe` keeps this path, as the reference for direct assembly.
- **Direct assembly** (`GalAssembleL0CS`, every step, the default since 2026-12-16). The same blocks, written down
  instead of probed: one thread per row, no atomics. The operator is linear, so the kernel differentiates
  `PtCellGradCS`, `PtEdgeTractionCS` and `ApplyOpCS` by hand:
  - row `i` gets `a_i I` on its diagonal, then `-invArea_i * sgn_e * traction_e` for each of its 4 edges;
  - an edge traction (land on both sides) is `M_u (x_B - x_A) / dist + M_q dV/dt`, with
    `M_u = L C ((4 / cN) n n^T + (1 / cN) t t^T)` and `M_q = L C (-(4 cT / cN) n n^T + 2 n t^T - (cT / cN) t t^T + t n^T)`
    (`L` the edge length, `C` the harmonic edge coefficient, `cN` and `cT` the chord terms of the FVM correction);
  - `dV/dt = 0.5 (grad_A t + grad_B t)`, and a land cell's gradient along `t` is `P_c sum_k h_k (x_nb - x_c)`
    over its land neighbours, `h_k = 0.5 invArea_c len_k (n_out_k . P_c t)`;
  - each term goes into block `(i, j)` as `B_i^T M (P B_j)`; ocean columns and ocean rows stay zero, as with probes.
  Check: `--dump-groups-step=0` with each `--gal-assemble` mode, then compare the `GalBlocks` dumps. The two agree
  within 5e-7 of each row's largest entry on every level 0 entry at o6 and o8 (10.2 M entries at o8, 61 k neighbour
  pairs with C contrast above 100x), and within 2e-5 on the coarse levels. A planted error (one traction term dropped)
  showed 190 k entries off by up to 8 %. A comparison at a later step does not work: the two runs drift apart within
  the solver tolerance (964 land flips by step 200 at o8). o8 s41 400 My, Release, BARKBOX: 263.2 s against 345.0 s
  with probes (-24 %, 102 against 134 ms per step); iterations 7.34 against 7.29 mean, p50/p90/p99 7/10/14 against
  7/10/13, max 44 against 28 (the tail is chaotic: one-step changes moved it between 23 and 43 before). The atlases show
  the same world; 2 % of pixels differ at 400 My. o6 `--validation=full`: exit 0, no messages, in both modes. The probe
  buffers (`GalColour`, `GalProbeX`, `GalProbeY`) exist only in probe mode: a declared buffer that no pass uses gets
  usage 0 (VUID-VkBufferCreateInfo-None-09500), and `--dump-groups` hides that by adding readback usage.
- **Coarse operators** (`GalFrameWeightsCS`, then `GalRapCS`, every step). `A_{k+1} = R A_k P` with `R = P^T`, on block
  patterns that the CPU builds once (`BuildGalerkinPatterns`, the union over all land masks). Each block includes the
  change between the fine and coarse cells' tangent frames.
  - `GalFrameWeightsCS` (one thread per fine cell) stores `W[a, q] = (B_a^T B_c) P[a, c]` for each of the 4
    prolongation targets `c`, zero when `a` or `c` is ocean. The restriction factor is its transpose,
    `(B_c^T B_a) P[a, c] = W[a, q]^T`, so one array serves both sides.
  - Two passes per coarse level, `A_c = P^T (A P)` (2026-12-17). `GalApCS` (bound on the fine level) runs one thread
    per block of `A P`: `(A P)[a, J] = sum of A[a, b] W[b, q]` over the blocks `(a, b)` of row `a` and the slots `q` of
    `b` whose target is `J`. `GalRapCS` (bound on the coarse level) runs one thread per coarse block:
    `A_c[I, J] = sum of W[a, q]^T (A P)[a, J]` over the restriction entries `(a, q)` of row `I`; it finds column `J` in
    row `a` of `A P` by a short scan (columns ascend, about 14 per row). Each thread owns its block, so there are no
    atomics and the sum order is fixed (deterministic). The host builds the `A P` pattern once (`ApRowStart`, `ApCols`,
    `ApRowOf`, per level but the coarsest); `ApBlocks` is scratch, about 180 MB at o8 level 0.
  - Why: the one-pass version (one thread per coarse block, scanning every fine block of every restriction entry for
    targets equal to its column) did about 830 index compares per thread, about 26x the useful products. The two
    passes do about 52 + about 120. A list of every contribution would remove the compares, but has about 163 M
    entries at o8 level 0 (more than 600 MB).
  - Result (o8, 2026-12-17): R A P per step 11.85 ms -> 5.41 ms at base clocks (level 1: 6.38 -> 1.38 + 1.78; level 2:
    3.41 -> 0.82 + 0.61). The coarse blocks match the one-pass blocks within 1.2e-6 (level 1) to 3e-5 (level 7) of
    each row's scale; level 0 is bit-identical. s41 400 My Release, same day, same command: 161.4 / 160.5 s (one pass)
    against 146.1 / 144.2 / 145.4 s (two passes), -9.7 %. Wall times on BARKBOX move about 10 % between days (the
    one-pass build ran in 146.0 s on 2026-12-16), so compare builds only on the same day. o6 `--validation=full` clean.
  - Cost (o7, 2026-12-07): the first version (one thread per coarse row, frames rebuilt in the inner loop) took
    25 ms per step, 63% of the GPU time; the coarse levels ran a few hundred threads at under 1% occupancy. This version
    takes about 1.5 ms, and o7 100 My runs in 3.9 s instead of 11.5 s. The blocks match the old ones within 2.4e-6 of
    each level's scale.
- **Smoother.** l1 block Jacobi, `x += B S^-1 B^T (b - A x)`: matrix-free residual on level 0 (`GalJacobiFineCS`),
  assembled on coarse levels (`GalResidualCS`, `GalUpdateCS`). 2 sweeps before and 2 after the coarse correction.
  `S` is the diagonal 2x2 block plus, on each of its two rows, the sum of `|a_ij|` over the off-diagonal blocks of
  that row (l1 Jacobi; Baker, Falgout, Kolev and Yang 2011, SIAM J. Sci. Comput. 33). `GalSmoothInvCS` stores
  `S^-1` once per setup. The weight is 1.
  - Why (2026-12-08): order 8, `noise_earth` seed 6, 500 My diverged at step 1065 (190 My; residual 6.4e3 after 200
    iterations). One level-1 diagonal block had a negative symmetric eigenvalue (-1.7 against 70.9): its four fine
    cells are brittle crust (8 to 9 km, `C` at the floor) and two neighbours just above 9 km are 430x stiffer. The
    bilinear prolongation brings the stiff rows into the coarse block, and the non-symmetric operator makes it
    indefinite; plain block Jacobi then amplifies the error. The same mechanism caused the 500 My order 7 failure
    that the harmonic edge mean fixed. The l1 term keeps every smoother block dominant. It changes only the
    preconditioner, not the solution.
  - Replay of that step on the GPU's own hierarchy in float64 (`scripts/continuum/gpu_vcycle.py`): block Jacobi 0.5,
    18 iterations with jumps back to 0.27; l1 0.5, 7; l1 1.0, 5. Order 7, 500 My, seed 6: mean 5.6 and at most 15
    iterations per step (block Jacobi 0.5: 4.7 and 30), 21.2 s instead of 19.9 s.
  - Tools: `--dump-groups=<dir> --dump-groups-step=N` also writes each level's block pattern and prolongation;
    `scripts/continuum/gal_block_report.py` lists the worst diagonal blocks per level with their positions.
- **Coarsest level** (`GalInvertCS` once per setup, `GalDirectCS` per V-cycle). Order 1, 96 unknowns. The setup
  builds the dense matrix and inverts it in place (Gauss-Jordan with partial pivoting in one workgroup, groupshared
  37 KB; the row swaps are undone as column swaps at the end) into `GalInverse`. Each V-cycle multiplies by it. The
  elimination in every V-cycle took 0.19 ms twice per BiCGStab iteration (about 1.7 ms per o7 step); the product
  takes a few microseconds. o7 100 My: 3.53 s (was 3.9 s); results match within 2e-6 of scale.
- **No lag.** The setup must run every step. Rebuilding every 2 steps diverges at
  the first stale step (o7: level 6 correction 8.7e4, level 0 2e12 after one V-cycle): coefficients change by up to
  26% per step, and the brittle-crust law changes C by about 260x where crust crosses 9 km, so a stale diagonal block
  can be far too small and block Jacobi amplifies the error.
- **Transfers.** Prolongation as before (`MgProlongAddCS`): each fine cell interpolates from its parent and the 3
  nearest coarse cells, weights 9/16, 3/16, 3/16 and 1/16, normalized over land coarse cells. A coarse cell is land when
  any child is land (`MgCoarsenCS`). Restriction (`MgRestrictCS`) is the plain transpose of the prolongation, the same
  weights `GalRapCS` uses.

### Why Galerkin

A rediscretized coarse grid (coarse drag and viscosity averaged from the children, the operator rebuilt on the coarse
mesh) fails when the viscosity jumps sharply along long, ragged coasts: the 260x brittle-crust jump on `noise_earth`
continents. The coarse grid then sees a stiffness that its soft children do not have, and its corrections point the
wrong way. Galerkin builds each coarse operator from the fine one, so the two cannot disagree. This is the standard
answer for high-contrast coefficients; Lu et al. (2025, "Fast Galerkin Multigrid Method for Unstructured Meshes", ACM
TOG 44(6)) take the same route for elastic bodies, with only the diagonal of each coarse operator (one step per coarse
level). Tested on that scheme too: 14 iterations against 7 for the full coarse operators, and a hand-tuned step size.

Prototype results (float64, `noise_earth` seed 6, order 6, a state where the old solver stalls), iterations to 1e-3:

| Coarse levels | Iterations |
|---|---|
| Rediscretized (old) | 43, with blow-ups |
| Rediscretized, geometric or harmonic coarse viscosity | diverges / worse |
| Rediscretized plus rigid-body modes per land piece | 41 |
| Lu et al. 2025 (diagonal only, step 0.5) | 14 |
| Galerkin, restriction normalized per coarse cell, point Jacobi on level 0, 8 coarsest sweeps | 80 (diverges) |
| Galerkin, `R = P^T`, block Jacobi 0.7, 8 coarsest sweeps | 10 |
| Galerkin, `R = P^T`, block Jacobi 0.7, 30 or 100 coarsest sweeps | diverges |
| Galerkin, `R = P^T`, l1 block Jacobi, coarsest direct at order 1 | 16 |
| **Galerkin, `R = P^T`, block Jacobi 0.5 or 0.7, coarsest direct at order 1** | **7** |
| same, block Jacobi 0.85 | diverges |

So: block Jacobi is not safe as an iterative coarsest solver on the Galerkin matrices (more sweeps diverge), which is
why the hierarchy goes down to order 1 and solves it directly. 0.5 keeps a margin below the 0.85 that diverges.

GPU results (2026-12-07, 1e15 Pa s/m drag): spin_pole order 6, 1.0 iteration per step; `noise_earth` seed 6 order 6,
4.5 (8 at most); `g2_earth` order 7 to 500 My, 4.1 (8 at most; it was 13.0 and 34), Tmax 48.39 km (48.40 before). The
probing costs more than the iterations save at order 7 (56 s against about 30 s for 500 My): an element-wise assembly
of the level 0 blocks (as Lu et al. do) would remove it.

### Earlier tests (rediscretized coarse grid, `scripts/continuum/mg_sphere_proto.py`)

The prototype is a numpy copy of the GPU operator: given the GPU's velocity it reproduces the GPU residual to 3
digits. On solve states that the sphere executable writes with `--dump-solve-step=N`:

- The operator is close to symmetric, but not exactly (the tangential correction in the edge traction). Conjugate
  gradients stalls at order 7; BiCGStab converges.
- Piecewise-constant transfers cost about 1.5x more iterations per order than bilinear prolongation.
- Coast rule: "any child is land" keeps small islands and slivers on the coarse grid. The majority rule dropped them,
  and their near-rigid motion was left to the smoother (the order 8 Earth scene stalled at 190 My).
- BiCGStab restarts from the true residual every 10 iterations: in float32 the updated residual drifts from `b - A x`.
### Bindings

Every pass of the sphere graph binds by name (2026-12-17). The sequence prefix is `Sphere.`; the multigrid passes set
their level's prefix (`Sphere.L<k>.` on level k) and restore `Sphere.` after. The shader's `SameAs:<root>` and
`Access:WriteOnly` tags give each slot its key root and its access, so a pass needs no bind that repeats them.
Explicit binds remain only where a pass chooses a buffer the slot's name cannot give (87 of 255 before the change):

- history reads (`BindFrameStart`, 11): `BindByName` never reads history;
- ping-pong and per-pass vectors (`SmoothIn`/`SmoothOut`, `VecSrcIn`, `OpXIn`, `DotAIn`, `ArcA`/`ArcB`,
  `FlexStateA`, `SmoothA`, `BiR`): the `[pass]` group of `Bindings.slang`, and the passes that alternate two keys;
- aliases: `VelIn` is `SameAs:MgX` for the multigrid, so the level 0 operator passes bind it to `Sphere.Vel`; the
  probe passes bind it to `GalProbeX`; `MarkerTileNeedRW` stays explicit because the marker passes bind it by name
  as read-write;
- other levels: a slot named `Fine<root>In` or `Coarse<root>In` reads `<root>` of the level below or above.
  `bindOtherLevel(pass, bindings, side, level)` (SphereGraph) binds each such name in the shader's list to
  `<level prefix><root>`. This rule is ours, not Loom's: Loom has no level-relative tag. A pass that forgets the call
  fails with LM103, because no key has the slot's own name.

`Bindings.slang` groups the slots by how often their buffers change, with a header per group,
`// ==== [frequency] Title ====`: `[static]` (mesh, uniforms), `[step]` (state, drive, scratch, markers), `[setup]`
(Galerkin operators and factors, rebuilt once per step), `[iteration]` (V-cycle and BiCGStab vectors), `[pass]`
(slots the host binds per pass) and `[frame]` (capture output). Loom does not use the groups; they are for readers
and scripts. Parameter blocks per group are not done: Lodestone reflects a `ParameterBlock`'s uniform data, but
whether Loom binds the resources inside one by name, with their tags, is not tested.

Check of the change: an o6 30 My run with `--dump-raw` is bit-identical to the run before (24 data files), Loom
reports no LM1xx, and o6 `--validation=full` is clean in the default and `--gal-assemble=probe` modes. `--loom-diagnostics` prints Loom's notes and warnings after a compile that works
(LM119 names an explicit bind that `BindByName` makes redundant).

The Galerkin prototype is `scripts/continuum/mg_galerkin_proto.py`: it probes the operator of a dumped state, builds
the same hierarchy, and runs BiCGStab with it.
