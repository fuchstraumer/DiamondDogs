# PlanetGen continuum L0: GPU executables

`PlanetContinuumFlat` (`main.cpp`) and `PlanetContinuumSphere` (`sphere_main.cpp`) run the thin-viscous-sheet
continuum model. The shaders are `assets/shaders/compute/PlanetContinuum/ContinuumFlat.slang` and
`ContinuumSphere.slang`. The design is `docs/planetgen-continuum-design.md`; the Python reference is
`applications/PlanetGen/scripts/continuum/`.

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

### The V-cycle

- **Levels.** Level 0 is the simulation mesh; level k has order `order - k`, down to order 3. In nested HEALPix the
  children of coarse cell J are fine cells 4J to 4J+3, so the hierarchy needs no search.
- **Coarse coefficients** (`MgCoarsenCS`, every step). A coarse cell is land when any of its 4 children is land. Its
  drag and viscosity are the means over its land children.
- **Smoother** (`MgJacobiCS`). Damped Jacobi, `x += 0.9 (b - A x) / D`, with `D` the Gershgorin bound that the PT
  solve also uses (`MgDiagCS`). 2 sweeps before and 2 after the coarse correction; 8 on the coarsest level.
- **Prolongation** (`MgProlongAddCS`). Each fine cell interpolates from 4 coarse cells: its parent and the 3 nearest
  of the parent's neighbours and their neighbours, weights 9/16, 3/16, 3/16 and 1/16 (bilinear for cell centres).
  Only land coarse cells count, and the weights are normalized over them (`MgProlongNormCS`). The 4 cells and base
  weights are built once on the CPU (`BuildMultigridData`).
- **Restriction** (`MgRestrictCS`). The transpose of the prolongation, normalized per coarse cell. The CPU stores it
  as a list per coarse cell (CSR).

### Why these choices (tested in `scripts/continuum/mg_sphere_proto.py`)

The prototype is a numpy copy of the GPU operator: given the GPU's PT velocity it reproduces the GPU residual to 3
digits. On solve states that the sphere executable writes with `--dump-solve-step=N`:

- The operator is close to symmetric, but not exactly (the tangential correction in the edge traction). Conjugate
  gradients stalls at order 7; BiCGStab converges.
- The V-cycle alone diverged with 3 levels. As a preconditioner it converges at every order.
- Piecewise-constant transfers cost about 1.5x more iterations per order. Bilinear prolongation makes an all-land
  sphere order-independent (4 to 5 iterations at orders 5 and 6, with a 200x viscosity contrast).
- Coast rule. On typical states, "land when most children are land" needs the fewest iterations (6, 8 and 13 at
  orders 5, 6 and 7 from a zero start; "any child" needs 8 and 11 at orders 5 and 6). But the majority rule drops small
  islands and slivers from the coarse grid. Their near-rigid motion is then left to Jacobi, which barely damps it at
  order 8 (by about `a dx^2 / 8C`, 5e-4 per sweep), and the order 8 Earth scene stalls at 190 My. With "any child" that
  state converges in 6 iterations. Rescuing only the parents of cut-off cells was worse (15+).
- The coarsest sweep count does not change the iteration count between 4 and 60 sweeps.
- BiCGStab restarts from the true residual every 10 iterations: in float32 the updated residual drifts from `b - A x`.

### Bindings

Each level's buffers have the keys `<prefix><root>`, with the prefix `Sphere.` on level 0 and `Sphere.L<k>.` on level
k. The shader's `SameAs:<root>` tags give the roots, so every multigrid pass binds by name under its level's prefix.
The operator passes bind `VelIn` by name to the level's correction `MgX`. Explicit binds remain for the slots that
read another level (`Fine*`, `Coarse*`) and for the BiCGStab vectors.
