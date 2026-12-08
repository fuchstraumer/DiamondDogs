# PlanetGen continuum L0: GPU executables

`PlanetContinuumFlat` (`main.cpp`) and `PlanetContinuumSphere` (`sphere_main.cpp`) run the thin-viscous-sheet
continuum model. The shaders are `assets/shaders/compute/PlanetContinuum/ContinuumFlat.slang` and
`ContinuumSphere.slang`. The design is `docs/planetgen-continuum-design.md`; the Python reference is
`applications/PlanetGen/scripts/continuum/`.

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

## Scene `noise_earth` (sphere)

`--scene=noise_earth --seed=N --land-fraction=F`: continents and provinces from noise (`SeedNoiseContinents`), and a
drive from mantle sources that the seed also sets (`BuildSupercontinentCycle`, "Mantle sources" below). The noise is
the plate generator's (`loom/PlanetPresets.cpp`):

- **Continent score:** macro fBm on domain-warped positions (3 warp fields), plus unwarped detail fBm.
- **Land:** the `F` of cells with the highest score (default 0.30). Thickness rises from 0 at the coast to `T0` over
  `k_NoiseCoastRampKm`, by distance to the nearest ocean cell (Dijkstra over cell centres).
- **Provinces:** an independent warped fBm. Its rank among land cells sets the trait, uniform in [-1, 1], so the
  strong and weak crust fractions do not depend on the noise amplitude.

The noise is evaluated at cell centres, so a seed gives the same continents at every order.

The rediscretized multigrid (before the Galerkin change, below) stalled on these states within 5 My (5 of 6 seeds at
order 6): see "Why Galerkin".

## Mantle sources (sphere, 2026-12-07)

The drive is the mantle flow under the sheet. `MantleDriveCS` writes it every step (`Drive`, xyz = velocity, w = the
source map for the mantle panel): the scene's harmonic keyframes (`DriveA`, `DriveB`, blended) plus a list of sources.
The keyframes are zero on `noise_earth`; `g2_earth` and `spin_pole` keep them and have no driving sources.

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
the shader. The `g2_earth` plumes are now pulse windows of deposit-only sources (1 My ramps, so each pulse adds about
8% less than before).

**The `noise_earth` schedule** (`BuildSupercontinentCycle`, constants `k_Cycle*`): supercontinent cycles after Zhong et
al. (2007, EPSL 261), where mantle convection alternates between degree 1 and degree 2.

- **Assembly** (200 My, degree 1): a downwelling arc (50 degrees, 40 km/My, a seeded swirl of 10 km/My) at a seeded
  gathering point, and a broad upwelling (3000 km, 25 km/My) at its antipode. The continents gather on the arc.
- **Breakup** (150 My, degree 2): a rift upwelling (60-degree arc at a seeded angle, 35 km/My) across the gathering
  point, the antipode upwelling, and a downwelling ring (30 km/My) 90 degrees from both. A flood basalt (1.5 km^3/yr
  for 2 My, about the volume of CAMP, Marzoli et al. 1999) erupts at the gathering point when breakup starts.
- **The next cycle** gathers at a seeded point on that ring, 90 degrees from the last supercontinent (orthoversion,
  Mitchell et al. 2012, Nature 482). Phases cross-fade over 50 My. A cycle is 350 My here; Earth's are 400-600 My.
- **Hotspots:** 3 at seeded points, 150 km, 0.1 km^3/yr for the whole run (Hawaii supplies about 0.2 today).

A point upwelling under the supercontinent was tried first: it stretched the supercontinent radially into a ring of
thin crust. A rift arc splits it into two blocks that drift apart.

## Captures (sphere)

The sheet is 3 x 2 panels (2304 x 768): atlas, thickness, mantle / trait, strain rate, motion. The mantle panel shows
the source map (red upwelling, blue downwelling), coastlines, and the drive as arrows (full cell length at 50 km/My).
The motion panel shows the atlas, dimmed, with the crust velocity as arrows (fainter over ocean, where the crust moves
with the drive). The final polar sheet shows atlas, motion and mantle for both hemispheres.

`scripts/continuum/make_sheet_video.py <capture dir> <My per frame>` writes `sheet.mp4` (labelled panels, time) and
`atlas_mantle.gif` (atlas and mantle, every 5th frame) with ffmpeg. Use `--capture-every-my=1` for a smooth video.

## Velocity solve (sphere)

The solve finds the sheet velocity `v` on land cells from `A v = f`, with `A v = a v - div(tau(v))`: drive coupling
`a`, and the England and McKenzie (1982) stress `tau` from the strain rate (`PtCellGradCS` and `PtEdgeTractionCS` give
the edge tractions). Ocean cells take the drive.

`--solver=mg` (the default) is BiCGStab (van der Vorst 1992) preconditioned with one geometric multigrid V-cycle.
`--solver=pt` keeps the accelerated pseudo-transient solve (FastIceFlo; Sandip, Raess and Morlighem 2024) for
comparison. Both stop the run when a step ends above the tolerance (`--pt-tol`, 1e-3 relative): a velocity that did not
converge is wrong, and its frames look valid.

Why not PT alone: its iteration count doubles per order (384, 1376 and over 2048 at orders 5, 6 and 7 on the Earth
scene at 150 My), so it stops at the cap at order 7 and diverges at order 8.

### The V-cycle (Galerkin, 2026-12-07)

- **Levels.** Level 0 is the simulation mesh; level k has order `order - k`, down to order 1 (48 cells). In nested
  HEALPix the children of coarse cell J are fine cells 4J to 4J+3, so the hierarchy needs no search.
- **Level 0 is matrix-free** (`PtCellGradCS`, `PtEdgeTractionCS`, `MgResidualCS`), as before.
- **Probing** (`GalProbeSetCS`, the operator, `GalProbeScatterCS`, every step). The level 0 matrix has 2x2 blocks (in
  each cell's tangent frame, `BuildTangentBasis`) for a cell and its neighbours and theirs. The CPU colours the cells
  so that no matrix row holds two cells of one colour (about 26 colours). Applying the operator to "frame axis k on
  every cell of colour c" then gives column k of every block of colour c, without overlap: 2 x colours applications
  give the whole matrix.
- **Coarse operators** (`GalRapCS`, every step). `A_{k+1} = R A_k P` with `R = P^T`, row by row, on block patterns that
  the CPU builds once (`BuildGalerkinPatterns`, the union over all land masks). Each block includes the change between
  the fine and coarse cells' tangent frames.
- **Smoother.** Block Jacobi, `x += 0.5 B D^-1 B^T (b - A x)` with `D` the diagonal 2x2 block: matrix-free on level 0
  (`GalJacobiFineCS`), assembled on coarse levels (`GalResidualCS`, `GalUpdateCS`). 2 sweeps before and 2 after the
  coarse correction.
- **Coarsest level** (`GalDirectCS`). Order 1, 96 unknowns: Gauss-Jordan elimination with partial pivoting in one
  workgroup (groupshared, 37 KB).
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

The prototype is a numpy copy of the GPU operator: given the GPU's PT velocity it reproduces the GPU residual to 3
digits. On solve states that the sphere executable writes with `--dump-solve-step=N`:

- The operator is close to symmetric, but not exactly (the tangential correction in the edge traction). Conjugate
  gradients stalls at order 7; BiCGStab converges.
- Piecewise-constant transfers cost about 1.5x more iterations per order than bilinear prolongation.
- Coast rule: "any child is land" keeps small islands and slivers on the coarse grid. The majority rule dropped them,
  and their near-rigid motion was left to the smoother (the order 8 Earth scene stalled at 190 My).
- BiCGStab restarts from the true residual every 10 iterations: in float32 the updated residual drifts from `b - A x`.
### Bindings

Each level's buffers have the keys `<prefix><root>`, with the prefix `Sphere.` on level 0 and `Sphere.L<k>.` on level
k. The shader's `SameAs:<root>` tags give the roots, so every multigrid pass binds by name under its level's prefix.
The operator passes bind `VelIn` by name to the level's correction `MgX`. Every level has `GalRowStart`, `GalCols`
and `GalBlocks`; level 0 also has `GalColour`, `GalProbeX` and `GalProbeY`. Explicit binds remain for the slots that
read another level (`Fine*`, `Coarse*`), for the probe vectors in the operator passes, and for the BiCGStab vectors.

The Galerkin prototype is `scripts/continuum/mg_galerkin_proto.py`: it probes the operator of a dumped state, builds
the same hierarchy, and runs BiCGStab with it.
