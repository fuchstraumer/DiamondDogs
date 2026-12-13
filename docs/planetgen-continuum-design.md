# PlanetGen Continuum Design (L0 tectonics)

Status: **design for the prototype phase**, 2026-12-06. Owners: Opus (design, scenes, tripwires), Neon (review,
then the port), subagents (prototype runs). The author approves each gate by eye.

This document replaces the plate-based designs. It does not depend on the older PlanetGen design documents. If an
older document disagrees with this one, this one is correct. The origin notes (the author's verbatim idea and the
first Python prototype) stay in `docs/planetgen-continuum-idea.md`.

Contents:

1. Why the plate path failed
2. Decisions
3. The model (physical units)
4. Known traps
5. Prototype rules
6. Gates
7. Tripwires
8. Visual review protocol
9. Subagent dispatch plan
10. What survives from the plate code
11. Deferred and R&D track
12. Open questions

---

## 1. Why the plate path failed

- The rigid-plate bitmap gives each cell to exactly one plate. Thus every collision is a per-cell ownership
  decision. Polarity flips, suture blunting, pinholes, plowing and the "cheese-slicer" peninsula
  (`m1a_r3_earth_s42_o9_05my`, ROI 2, f58..f150) have one cause: the representation cannot express plastic
  deformation.
- Cortial et al. (2019) do not simulate collisions. A collision in their method is a discrete event (plate merge,
  terrane accretion) with a radial uplift kernel. Amplification adds the detail. They did not try to solve the
  problem that we tried to solve.
- Each M1a pass added rules to a representation that cannot carry the behaviour. More rules will not fix it.
- The second failure was in the process: for a week, agents (Opus included) reported success from metrics that fell,
  without a look at the animation. Section 8 prevents this.

---

## 2. Decisions

Each decision has its reason. Do not reverse a decision without the author.

### D1. Continents are a continuum

The surface is one HEALPix grid. Each cell stores continuous fields. Continental crust thickness `T` is the primary
field. There are no plates, no ownership bitmaps and no boundary classification. Velocity comes from a thin viscous
sheet solve (England and McKenzie 1982; Houseman and England). Geophysics uses this model for continental
deformation, Tibet in particular.

Reason: plastic deformation, rotation, the plateau stall and lateral spreading come from the physics. The first
prototype showed all four with no rules.

### D2. The ocean is not simulated

Oceanic crust is not tracked. Ocean cells have `T = 0`. Bathymetry (shelves, ridges, trenches, age-depth) is a
post-pass that reads the final continents and the recorded ocean history (section 3.8).

Reason: oceanic crust is recycled, and the continents keep the visible record. The ocean was the source of most
geometry problems (convexity, manifolds, trench polarity).

Costs that we accept:

- Plate motion is not emergent. The drive is a design input (D3).
- Two continents interact only by contact. In the plate model, a shared oceanic plate coupled them at a distance. A
  smooth drive gives nearby continents similar motion and hides most of this.
- Features that form in the ocean (island arcs, oceanic plateaus, terranes) need sources (section 3.6).

### D3. The drive is a design input (reversal of an old rule)

**The old rule** (mechanics redesign doc, section 7.3): "the mantle flow comes from slabs and plumes only, never from
a noise field." Its reason: in the plate model, plate motion had to agree with the slabs that pulled the plates. A
free field broke that agreement.

**The reversal:** the continuum model has no oceanic slabs, so no slab force exists to agree with. The drive is now
the main authored input.

**What stays from the old rule:**

- The drive is a smooth, low-degree spherical-harmonic field (D4). It is never per-cell noise.
- The drive is never set per continent.
- Each test scene has its drive written before the run. A change to a drive to make a gate pass is forbidden.

### D4. The drive is a spherical-harmonic field with two potentials

A tangent velocity field on a sphere needs two scalar potentials (Helmholtz decomposition):

```
u_d = grad_s(Phi) + r_hat x grad_s(Psi)
```

- `Phi` (poloidal) gives convergence and divergence: sinks at downwellings, sources at upwellings.
- `Psi` (toroidal) gives rotation and shear: strike-slip motion and continent spin.
- Both are spherical-harmonic expansions to degree `L_d` (8 to 16; `(L_d + 1)^2` = 81 to 289 coefficients each).
  Coefficient units: km^2/My, so the gradient is in km/My.
- The toroidal `l = 1` terms are zero. They rotate the whole surface, which has no physical meaning.
- A buoyancy-only model (Hager and O'Connell, radial viscosity) gives the poloidal part only. That is not
  sufficient: a purely poloidal drive cannot spin a continent. On Earth, the toroidal part is about as large as the
  poloidal part.
- Time: keyframes of coefficients, with linear interpolation between them. Migrating downwellings give a
  supercontinent cycle with no extra logic.

Reasons:

- The field has no resolution. It gives the same drive at every HEALPix order (needed for D7).
- It is cheap: a few hundred coefficients for the whole planet.
- It gives the ocean a velocity (D5). The plate model had no equivalent.
- It matches two earlier proposals: the author's primordial mantle model (`l = 1` gives a hemispheric dichotomy,
  `l = 2` gives antipodal superplumes), and the Hager and O'Connell flow.

### D5. Ocean velocity is the drive; land velocity is the solve

- Land cells (`T > T_eps`): velocity comes from the viscous sheet solve (section 3.3).
- Ocean cells: velocity is `u_d`.

Reason: the ocean history (section 3.8) and islands that drift in the ocean need an ocean velocity. A land-only solve
does not give one.

### D6. Crust has sources and sinks; a ledger replaces "mass = 1.0"

- Sources: plumes, authored arc sources, brushed terrane sources.
- Sinks: the margin sink at advancing coasts (section 3.5), and the subsidence of inactive islands.
- The test is the ledger: `sum(sources) - sum(sinks) = change in total volume`, to a relative error of `1e-5` per
  run.

Reason: without subduction, nothing removes continental crust. Without a sink, every long run grows its continents
until they fill the oceans. On Earth, sediment subduction and subduction erosion balance arc growth.

### D7. Every parameter is in physical units

Every parameter is in km, My, or a combination of them. No parameter is in cells or in steps. The velocity solve
converges to a physical residual tolerance, not to a fixed iteration count.

Reason: the author edits at a coarse order and bakes at a fine order (the content compiler model). The planet must
have the same macroscopic shape at each order.

### D8. Resolution and time span

- Prototypes run at order 7 (cell ~51 km). The shipping product runs at order 8 minimum (cell ~25 km).
- Detail below ~100-200 km comes from later layers (L1 regional geomorphology, L2 view amplification). It does not
  come from L0.
- The prototype time span is **300 My**. That is about the time from Pangea's assembly to today. At 50 km/My, crust
  moves ~15,000 km: enough for one collision and one rift. We will measure what span gives interesting history, and
  change it from the results.
- The step count follows from the span and the CFL limit at each order. Substep choice is performance work for the
  MVP, after the dt test passes (gate G0).

**Expectation:** L0 frames show the macroscopic shape. At order 7 they look smooth and blobby. That is correct for
L0. Judge detail with the amplification proof (gate P1), not with the L0 atlas.

### D9. Sea level is tracked as an output

- Elevation from Airy isostasy: `e = (T - T_ref) * (1 - rho_c / rho_m)` (factor ~0.18) on land. The ocean floor
  has a fixed depth `d_o` in L0.
- Sea level `h_s` holds a fixed water volume `W`: `sum_cells A * max(h_s - e, 0) = W`. Solve by bisection on the
  hypsometric curve each output step.
- Sea level does not feed back into the solve (the solve uses `T` only). In L0 it only decides what is land.

Results: sea level rises after a supercontinent breaks up (the crust thins and spreads) and falls during collisions.
Thinned continents flood, which gives Zealandia-like submerged continents (see section 3.5).

### D10. L0 uses authored sources only

- Island arcs come from authored arc sources. Terranes come from brushed terrane sources.
- Automatic seeding at ocean convergence is on the R&D track (section 11). The author wants it eventually.

### D11. Metrics are tripwires; the author's eyes decide

See sections 7 and 8.

---

## 3. The model (physical units)

Units: length km, time My, velocity km/My (1 km/My = 1 mm/yr), thickness km. Planet radius `R = 6371 km`. Cell area at
order `N`: `A = 4 pi R^2 / (12 * 4^N)`.

| Order | Cells | Cell width |
|---|---|---|
| 5 | 12,288 | ~204 km |
| 6 | 49,152 | ~102 km |
| 7 | 196,608 | ~51 km |
| 8 | 786,432 | ~25 km |
| 9 | 3,145,728 | ~12.8 km |

### 3.1 State per cell

| Field | Units | Transport |
|---|---|---|
| `T`, continental crust thickness | km | conservative flux |
| Lithology `q_k = T * f_k` (`craton`, `volcanic`, `arc`, `metamorphic`, `sediment`) | km | conservative flux, `T`-weighted |
| `orogeny_age * T` | My km | conservative flux, `T`-weighted |
| Accumulated strain tensor `S` (2x2, local tangent frame) and its scalar magnitude | 1 | `T`-weighted, decays with `tau_s` |
| Ocean divergence age | My | ocean cells only (section 3.8) |
| Trailing velocity | km/My | ocean cells only (section 3.8) |

Traits are Eulerian in L0. Markers are on the R&D track (section 11).

### 3.2 Drive

`u_d` from D4, evaluated per cell at each step from the interpolated coefficients.

### 3.3 Velocity solve (land cells)

Thin viscous sheet with no inertia, on cells with `T > T_eps`, with a stress-free boundary at the coast:

```
a(T) * v - div( eta * grad(v) ) = a(T) * s(T) * u_d - k_g * grad( max(T - T_0, 0)^2 )
```

- `a(T)`: basal coupling to the drive. It increases with `T` (cratons couple strongly).
- `s(T) = 1 / (1 + (max(T - T_0, 0) / T_stall)^2)`: the drive stalls on thick crust.
- `k_g * grad(max(T - T_0, 0)^2)`: the gravitational potential energy (GPE) term. Thick crust spreads sideways.
- `eta`: effective viscosity (section 3.4).
- `L_c = sqrt(eta / a)` is the coupling length in km: how far stress travels in the sheet. It is the main physical
  length of the model. A large `L_c` gives continents that move as near-rigid bodies.

The prototype on the flat grid uses a sparse direct solve (`splu`). Use `pyamg` if a run is too slow. The GPU
version is gate G3.

### 3.4 Viscosity and weakening

```
eta = eta_0 * (T / T_0)^n / (1 + max(T - T_0, 0) / T_w) / (1 + edot_bar / edot_y) / (1 + plume_heat / H_y)
eta = max(eta, eta_min)
```

- `edot_bar` is the strain rate (1/My). It is **smoothed over a physical radius `l_w` (km)** and has a memory
  `tau_e` (My), applied as `exp(-dt / tau_e)`. See trap K2.
- `plume_heat` weakens crust over a plume. This is the rift trigger (section 3.7).

### 3.5 Margin sink

At an advancing coast with ocean ahead, crust is removed (subduction erosion):

```
dT/dt = -r_s * max(v . n_out, 0) * T / w_s     in a band of width w_s (km) behind the coast
```

- `n_out`: outward coast normal, from the smoothed `T` gradient.
- **Ocean-ahead test:** `T` sampled at a distance `d_a` (km) ahead along `n_out` must be below `T_eps`. If it is not,
  the coast is a continent-to-continent contact, and no sink acts. Without this test, every collision eats itself.
- Every removed volume goes into the ledger.

Expected result: an asymmetric continent. The active side is thick and high, and the trailing side is low and
flooded. This is South America (the Andes against the Atlantic passive margin, drainage to the east).

New Zealand is a different mechanism. Zealandia is a continent thinned by rifting to ~20-25 km, so ~94% of it is
under water. In this model it comes from stretching (conservative) plus sea level (D9). The Southern Alps are
transpression on top of that: an oblique authored drive.

### 3.6 Sources

| Source | Rule |
|---|---|
| Plume | Fixed position in the mantle frame, rate in km^3/My, Gaussian radius in km. Deposits on crust above a threshold thickness, adds `volcanic`. Pulsed or steady, in My. |
| Arc source | Authored curve in the ocean, rate in km^3/My. Stamps `T ~ 20-32 km` islands, adds `arc`. Islands drift with `u_d` (D5) and accrete on contact. |
| Terrane source | Brushed region with a travel direction and a duration in My. |
| Island subsidence | Inactive islands lose `T` with a time constant in My (atolls, seamounts). This is a sink. |

### 3.7 Rifting

No hand-placed weak strips. A rift starts from drive divergence plus plume heat weakening (section 3.4). Strain
weakening then concentrates it. Weakening is a feedback, so continuity in the inputs is weaker near a rift
threshold. That is acceptable: a rift is where a decision is wanted.

### 3.8 Ocean history (recorded for the post-pass)

- Divergence age: in ocean cells, time in My since the cell last had `div(u_d)` above a threshold (a ridge proxy).
- Trailing velocity: a decayed average of `u_d` (`exp(-dt / tau_v)`).
- Two floats per cell. They feed the bathymetry post-pass. They do not feed the solve.

### 3.9 Advection

- Conservative flux form with MUSCL and a minmod limiter, for `T` and every `T`-weighted field. The first prototype
  uses this form.
- CFL: `dt <= C * dx / max|v|` with `C = 0.5`. Substep when necessary.
- No velocity clamp. The prototype has `vmax`; it goes. A speed above 200 km/My is a tripwire (section 7).
- On HEALPix: flux across each cell face. The 8 base-pixel corners have 7 neighbours. Handle them explicitly.

### 3.10 Outputs to later layers

`T`, elevation and sea level, the strain-rate tensor (principal shortening axis = fold and ridge strike; shear =
transform grain), accumulated strain (fold intensity), `orogeny_age`, lithology fractions, ocean history.

---

## 4. Known traps

### K1. The first prototype works in grid units

`proto_r2.py` is not resolution-invariant as written:

- `edot_field` uses velocity differences between neighbour cells with no division by `dx`.
- The GPE gradient is `0.5 * (gpe[i+1] - gpe[i-1])` with no `dx`.
- `a`, `eta`, `kg`, `stall` and the plume radius are per cell.
- `edot = 0.5 * edot + 0.5 * new` and `vav = 0.97 * vav + 0.03 * v` are per-step memories. They change with `dt`.
- `vmax` clamps speed per step.

Gate G0 rewrites all of these in physical units before any other gate.

### K2. Strain weakening depends on the mesh

A strain-weakening viscoplastic material concentrates shear into bands one cell wide at any resolution (a known
geodynamics result). At order 5 a rift is ~200 km wide; at order 7 it is ~50 km wide. Physical units alone do not
fix this. The fix is a physical length: smooth `edot` over radius `l_w` (km) before it weakens `eta`. `l_w` must be
at least 2 cells at the coarsest order in a resolution test.

Without this fix, gate G2b cannot pass, and an agent will try to make it pass by tuning. That is forbidden.

### K3. Per-scene parameters

The first prototype runs the glancing case with `eta0 = 1500` (10x the default), `a2 = 10`, `ey = 1.0` (25x the
default) and `ex_w = 40`. Per-scene numbers repeat the M1a failure. Section 5 forbids them.

### K4. Seeding loss

A feature narrower than ~4-6 cells cannot exist at a given order. A test peninsula must be at least that wide at the
test resolution. Otherwise the test measures seeding loss, not physics.

### K5. Continents only grow without a sink

See D6 and section 3.5.

### K6. Viscosity contrast on the GPU

The GPU solve will not rebuild a land mask per step. The ocean gets a very low viscosity and zero drive. A contrast
of `10^3`-`10^6` slows standard multigrid badly. Known fixes: smoothers that respect the viscosity, and Galerkin
coarsening. This is the hardest numerical part of the port (gate G3).

### K8. Advection widens coasts (measured, G0b)

MUSCL with minmod triples a coastal ramp (119 to 349-431 km) in 150 My of pure rigid translation at Courant 0.45.
MC gives 200 km and superbee 132 km. Two widened ramps that meet make a thin trough that welds slowly under head-on
convergence and not at all under oblique shear. Crust below `EPS` is also stranded (zero velocity). The coast needs
a sharper transport (a compressive limiter, interface tracking, or markers for `T`) before G1. Markers may move from
the R&D track into L0.

### K7. Metrics that fall are not success

See D11 and section 8.

---

## 5. Prototype rules

1. **One frozen parameter file** per gate: `params.py` in the prototype folder. Each report gives its hash.
2. **No per-scene parameters.** A scene file sets geometry, drive coefficients and sources only.
3. **A change to a parameter reruns every scene of the gate,** and the report includes every run, failures too.
4. **Scenes and their drives are written before any run** (Opus writes them). The agent that runs a gate does not
   edit scenes.
5. **No clamps and no special cases** to hide a failure. If a clamp seems necessary, stop and report.
6. **Physical units everywhere** (D7).
7. Location: `applications/PlanetGen/scripts/continuum/`. Captures:
   `build/planetgen_captures/<date>/<name>/`.
8. Tools: numpy, scipy, Pillow, `pyamg` (if the solve is slow), `astropy-healpix` (pixel index and neighbours),
   `ducc0` (spherical-harmonic transforms), imageio or ffmpeg for animations, SlangPy for the GPU spike only.
   **healpy has no Windows wheel; do not try to use it.** Reuse the HEALPix helpers in
   `applications/PlanetGen/scripts/planet_healpix_analysis.py` and `planet_inspector.py` where they fit.
9. Install packages with pip as necessary.

---

## 6. Gates

Gates run in order. Stop and report after each. A gate passes only when the author approves the frames (section 8).

### G0. Physical units and dt invariance (flat grid)

- Rewrite the prototype per K1 and K2: parameters in km and My, `dx` in km, decays as `exp(-dt / tau)`, no clamp.
- Replace the per-continent drive tracers (`c1`, `c2`) with a smooth drive field over the flat grid (the flat
  analogue of D4: a potential plus a stream function).
- Test: two circles and peninsula, each at `dt` and `dt / 2`. Coastlines must match (tripwire T7).

### G1. Ideal scenes (flat grid, one parameter set)

| Scene | What the author looks for |
|---|---|
| Two circles, head-on | Rigid glide before contact, no bow wave, a smooth curved plateau that stalls, lateral widening, no pinholes |
| Peninsula + plume | The peninsula bends and folds, it is not sliced; the lower continent rotates; a clean age-graded volcanic chain |
| Glancing | Rotation of both bodies, shear along the contact, no ownership-like cut |
| Rift | Opens from drive divergence and plume heat only; flooded thinned margins; no straight seeded strip |
| Arc accretion | An authored arc source makes islands; they drift and accrete onto a margin and do not vanish |
| Advancing margin | The margin sink makes the asymmetric (South America) profile; a continent-to-continent contact has no sink |

Run each at a grid spacing of 50 km (order 7 equivalent).

**One law per round.** G1 adds new physics, so it runs in rounds, and each round adds one law to the frozen G0 model:

| Round | New law | Scenes |
|---|---|---|
| G1.1 | none (the G0 model) | two circles, peninsula + plume, glancing |
| G1.2 | plume heat weakening (rift trigger) | rift |
| G1.3 | margin sink | advancing margin, then G1.1 again (a contact must have no sink) |
| G1.4 | arc sources and island subsidence | arc accretion |

Each round reruns every earlier scene with the new parameter file. G1-adv runs after G1.4.

### G1-adv. Adversarial scene (flat grid, same parameter file as G1)

One messy scene, all at once: a head-on collision, an oblique pointy peninsula, a rifting continent, an arc that
accretes, and an advancing margin, with one drive field. Opus writes it. It passes only with the G1 parameter file,
unchanged.

### G1b. Flat resolution test

The G1 scenes at 100, 50 and 25 km spacing, same parameter file. Coastlines and collision timing must match
(tripwire T8).

### G2. Sphere (order 7, 300 My)

- NumPy on HEALPix (nested), the spherical-harmonic drive (D4) with keyframes, ocean velocity = drive (D5), the
  ledger (D6), sea level (D9), ocean history (section 3.8).
- Scene: an Earth-like seed (spherical harmonics plus noise, thresholded to continents) with authored drive
  keyframes that assemble and break one supercontinent.

### G2b. Sphere resolution test

The G2 scene at orders 5, 6 and 7, same parameters. Outlines and collision timing must match (tripwire T8).

### P1. Amplification proof (after G2)

Feed G2 output (`T`, strain tensor, lithology) into `planet_slice.py` (FastScape, Cordonnier strata, hillshade) for one
`1024 x 1024` terrain and lithology render. This is where the author judges detail.

### G3. GPU solver spike (SlangPy)

A standalone HEALPix order-8 multigrid velocity solve with a `10^4` viscosity jump across a curved coastline. Report
the iterations to a relative residual of `1e-3` and the ms per solve. Target: under 15 ms per solve at order 8.

### G4. Port

Into the PlanetGen exe through Lodestone, after G2b, P1 and G3 pass and the author decides. Neon leads. SlangPy code
from G3 is a reference, not code for the build.

If G0 or G1 fails (no single parameter set works), stop and rethink before G2.

---

## 7. Tripwires

A tripwire detects a broken sim. **A green tripwire is never evidence of success.** A red tripwire stops the run, and
the report says so.

| Id | Tripwire | Red when |
|---|---|---|
| T1 | NaN or Inf in any field | any |
| T2 | Ledger error (D6) | relative error > `1e-5` |
| T3 | Negative thickness | `T < -1e-6` anywhere |
| T4 | Thickness ceiling | `T > 90 km` (~ yield-strength limit `sigma_y / (rho g)` for Earth) |
| T5 | Speed | `|v| > 200 km/My` anywhere |
| T6 | Solver | residual tolerance not reached |
| T7 | dt invariance (G0) | coastline Hausdorff distance at `dt` vs `dt / 2` > 1 cell |
| T8 | Resolution invariance (G1b, G2b) | coastline Hausdorff distance > 2 coarse cells at the end, or first-contact time differs by > 5% of the span |
| T9 | Numerical confetti | a new land component smaller than 4 cells that no source made |
| T10 | Jagged coast | a continent's `perimeter^2 / area` rises > 2x with no collision on it |

Informative only (report the value, no pass or fail): `T_max` (the first prototype stalled at ~57 km), land fraction,
sea level, rotation angle per continent, the number of continents.

---

## 8. Visual review protocol

The animation is the most important test. Only a visual system can judge it.

1. Each run writes frames every 5 My (61 frames for 300 My) to `build/planetgen_captures/<date>/<name>/`:
   - atlas (elevation with sea level)
   - `T`
   - speed with arrows
   - strain: principal axis and magnitude
   - lithology (`volcanic`, `arc`)
2. Each run also writes an animation (GIF or MP4) of the atlas and a contact sheet of 6 frames (0, 20%, 40%, 60%, 80%,
   100%).
3. The report says **"ready for visual review"**. It never says "pass". It lists:
   - the frame paths
   - the tripwires (all of them)
   - the hash of the parameter file
   - **what looks wrong**, in the agent's own words
4. The agent looks at its own contact sheet first and states every doubt. A report with no doubts listed is suspect.
5. Report often. A short run with frames is better than a long run with numbers.
6. A gate passes only when the author has looked at the frames and said so.

---

## 9. Subagent dispatch plan

Roles:

- **Opus:** writes the scene files, the drive coefficients and this tripwire list before each gate. Reviews each
  report against sections 5 to 8 before the author sees it.
- **Subagents:** one gate per agent, run in order (G0, then G1 and G1-adv, then G1b, then G2 and G2b, then P1). G3 can
  run in parallel with G1-G2, because it shares no code.
- **Neon:** reviews each report and the code, and leads G4.
- **The author:** approves each gate from the frames.

Each brief to a subagent includes:

- the gate and its scenes, with paths
- the parameter file rules (section 5)
- the tripwires (section 7) and the visual protocol (section 8)
- the tools note (healpy does not install on Windows)
- the stop rule: stop and report after the gate, and do not start the next one

---

## 10. What survives from the plate code

- **Keep:**
  - the HEALPix grid and its indexing and neighbour code
  - plumes and provinces
  - the capture, inspector, `.pghp` and regression tools (with new fields)
  - the Loom graph structure
  - the collision test, as a scene
- **Drop:**
  - plate bitmaps, `OwnersCS`
  - the QP solver
  - `EdgeChains`, `Spreading`, `RemoveSubducted`, `BluntSutures`
  - the L0 use of the sparse tile allocator (L1 may still use sparse tiles for land and shelf)

---

## 11. Deferred and R&D track

Not in L0. Each item can start after the MVP and does not block it:

- **Marker-in-cell for traits** (~4 markers per land cell; Gerya, "Introduction to Numerical Geodynamic Modelling").
  Eulerian traits blur over long runs. Markers do not. Needed for 500+ My runs and sharp Cordonnier stratigraphy.
- **Dynamic island arcs and terranes:** automatic seeding where the drive converges in the ocean.
- **Emergent drive feedback:** downwellings that come from active margins, and plume-triggered breakup.
- **Order 9-10 solve:** viscosity-aware Galerkin multigrid (G3, scaled up).
- **Mineral history window `M_c`** and `half` / `unorm16` packing.

Cut:

- Oceanic transforms.
- Emergent subduction polarity flips (New Zealand uses an authored oblique drive).
- Voronoi ocean-age, ridge and trench seeding (obsolete with no ocean simulation).

---

## 12. Closed questions (author, 2026-12-06)

- The water volume `W` is set so that the G2 seed starts with ~30% land. Then it is held fixed.
- Seeding: spherical harmonics plus noise for test planets, author brushes for art. The test seeds use the first.

No questions are open. G0 is briefed in `docs/planetgen-continuum-g0-brief.md`; its scenes are in
`applications/PlanetGen/scripts/continuum/scenes_flat.py`.
