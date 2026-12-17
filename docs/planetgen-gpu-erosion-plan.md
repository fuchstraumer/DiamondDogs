# PlanetGen L1: GPU erosion plan (Opus; draft 2026-12-08, revised 2026-12-12)

The erosion layer (L1) on the GPU. Input: the continuum sheet (L0) frames. Output: eroded terrain tiles with rivers
and rock. Today the offline slice (`applications/PlanetGen/scripts/continuum/continuum_slice.py`, fastscapelib on the
CPU) takes about 6 minutes per 1024-pixel patch. Nothing is built yet.

Revision 2026-12-12 (author review): a global drainage classification pass comes first (E0.5); patches get river
inflow at their edges from it; the guide goes into the uplift and erodibility fields, not into the start height;
erosion runs as a cascade of levels.

Revision 2026-12-14: `docs/planetgen-architecture.md` section 3 adds two lock-in decisions for this plan. LD4: E4
reads rock through a shared 3D stratigraphy function `s(p)`, not a 2D strata index. LD5: the E1 buffer layout carries
sediment provenance channels and a bedrock plus sediment stack from the start.

Citations marked (check) are from memory: read the paper before we rely on a number from it.

## 1. What the CPU slice does, and what it costs

Measured 2026-12-08, one step on a 1024 x 903 grid (0.92 M nodes), fastscapelib 0.3.0, Python 3.13:

| Part | ms | Share | Parallel structure |
|---|---|---|---|
| Flow routing: D8 receivers, MST sink resolver, multiple flow directions | 592 | 68% | receivers: local; sinks: global (the hard part) |
| Stream power (implicit, Braun and Willett 2013) | 100 | 12% | sequential down the flow tree on the CPU |
| Hillslope diffusion (ADI) | 65 | 8% | tridiagonal lines; on the GPU, Jacobi or multigrid |
| Talus and other numpy work | 45 | 5% | local |
| Drainage area (accumulate) | 35 | 4% | a sum up the flow tree |
| Gaussian smooth (uplift relaxation) | 28 | 3% | local (separable) |
| Total | 866 | | the slice adds strata and rock blending: about 1.2 s per step |

300 steps (3 My at 10 ky) make one patch.

## 2. Target budgets

| Use | Patch | Steps | Budget |
|---|---|---|---|
| Global classification | whole sphere at L0 order (o7: 196 k cells, o8: 786 k) | one pass per frame | under 10 ms |
| Live preview | 512^2 | runs until the user stops it | under 2 ms per step |
| Quick look | 1024^2 | 300 | under 1 s per patch |
| Bake | 2048^2 | 300 to 1000 | seconds per patch |

First-principles estimate at 1 M nodes: local passes are memory bound at about 10 passes x 16 to 32 B per node, so
0.2 to 0.5 ms; drainage area and stream power about 1 to 2 ms each with the exact tree methods. 1 to 5 ms per step in
all. Not measured.

## 3. Structure: three scales

1. **Global drainage classification (sphere, L0 resolution).** No height edit. It finds where water goes on the
   whole planet, so that each patch knows what flows into it.
2. **Coarse patch levels (about 2 km per pixel).** Erosion with river inflow pinned at the patch edges. The large
   river network forms here.
3. **Fine patch levels (down to about 250 m, later finer).** Each level upsamples the level above 2x (C1
   resample plus a small structured perturbation) and erodes again. The network from the coarse level stays; the fine
   levels add valleys, hillslopes and talus.

The cascade has two reasons. On one fine grid, large basins take very many steps to organize (drainage area moves
slowly, worst with the Jacobi area of section 5). And the coarse levels are cheap, so exact methods are affordable
where they matter most. Schott et al. (2023, ACM TOG) and Cordonnier et al. use multi-level structures (check).

### 3.1 The guide: inputs, not start height

Erosion keeps the layout of its start surface and replaces its shape. Noise with a large amplitude in the start
height becomes valleys where the noise put them ("eroded noise"). So:

- **Start height:** C1 resample of the L0 elevation (cubic B-spline in the gnomonic patch; bilinear copies the L0
  cell grid into the drainage), plus a small perturbation at a few pixel widths. The perturbation only breaks the
  symmetry of flat and planar areas.
- **Uplift U(x):** from the difference of two L0 frames, smooth-resampled, then sharpened with structure that L0
  knows: noise stretched along the principal strain direction (parallel fold ridges in a thrust belt), steps at
  rift shoulders.
- **Erodibility K(x) and talus angle:** from the L0 rock and trait fields (craton, basalt, arc, volcanic fraction).
- **Base level:** ocean cells hold the L0 elevation (bathymetry included) fixed.

Relief then grows from uplift against erosion, and is in balance with U and K.

## 4. E0.5: global drainage classification

Runs on the HEALPix cells of one L0 frame. Inputs: elevation (with ocean bathymetry and flexure offset). Outputs:

- **Receiver** per cell (steepest descent over the 8 neighbours), and **drainage area** (later: discharge, area
  weighted by precipitation).
- **Sink basins:** each closed depression on land, with its spill elevation and spill cell. The pass records them; it
  does not fill them. A sink becomes a lake, an endorheic basin or a breached channel later, from the water balance
  (precipitation minus evaporation) when orographic precipitation exists. For routing, flow crosses each sink at its
  spill cell, so that every land cell has a path to the ocean or to a terminal basin.
- **Divides and outlets:** the basin label per cell (which ocean outlet or terminal basin it drains to).
- **Patch inflow:** for a patch, the edge cells where flow enters, with the area that enters there.

Depression routing on a graph this small can be exact on the CPU at first (priority-flood, Barnes et al. 2014,
check); a GPU version later if the frame loop needs it.

PlanetView: a river overlay (area above a threshold, width from log area) and a basin-label view, on today's
captures. This shows whether L0 gives believable continental drainage before any erosion kernel exists.

## 5. Erosion step on a patch (each item is one or a few Loom compute passes)

1. **Uplift.** Add U(x) dt (section 3.1).
2. **Receivers.** D8 steepest descent; later multiple-flow weights to the lower neighbours (the slice uses
   `MultiFlowRouter(1.1)`). Local.
3. **Depressions.**
   - (a) Iterative fill: Planchon and Darboux (2001, Catena 46), local Jacobi-like passes, warm-started from the
     last step. Good enough on fine levels.
   - (b) Exact routing: FastFlow (Jain et al. 2024, Computer Graphics Forum) (check), or priority-flood on the
     coarse level, where the grid is small.
4. **Drainage area.** Edge inflow from E0.5 enters as a source term at the edge cells.
   - (a) Jacobi area: `A_i = a_i + sum over donors j of w_ji A_j`, a few sweeps per step, warm-started. Error moves
     one node per sweep; the coarse level hides this on the fine levels.
   - (b) Exact (D8): pointer jumping on the receiver tree, about log2(N) rounds.
5. **Stream power.** `dh/dt = U - K A^m S^n` (m = 0.5, n = 1).
   - (a) Explicit upwind, with sub-steps under `K A^m dt / dx < 1`.
   - (b) Implicit (Braun and Willett) with the same Jacobi warm start.
6. **Hillslope diffusion.** Explicit sweeps, or a few multigrid V-cycles for the bake.
7. **Talus.** Local relaxation, the angle per rock layer.
8. **Rock.** Strata index from height minus datum; blend weights from the sheet fields; a small lookup buffer for
   erodibility, talus angle and colour.

No step reads back to the host. Each step runs a fixed number of sweeps.

## 6. Data and integration

- **Patch:** a gnomonic raster around the ROI centre, sampled from the sheet's HEALPix buffers with a C1 filter.
- **Buffers:** height, datum, area, receiver, flow weights, U, K, rock weights; float32. Height in metres.
- **Inputs from L0:** elevation (with bathymetry and flexure), two frames for U, strain direction, trait, volcanic
  fraction, damage.
- **Outputs:** height tile, rock tile, drainage area (rivers for rendering). The tile format is a later decision.
- **Where it lives:** a Slang module (`assets/shaders/compute/PlanetErosion/`) and Loom passes in a small app
  (`PlanetErosionPatch`). The E0.5 pass can live in the continuum app or in PlanetView's import; decide at E0.5.
- **Who writes what:** the author writes the erosion shaders (sections 4 and 5 kernels) and any Loom change.
  Opus writes the reference harness, metrics, the app scaffolding around her kernels, the PlanetView side, and
  reviews.

## 7. Checking it

- **Reference:** the CPU slice with fastscapelib on the same patch input. Not pixel equality: hypsometry, drainage
  density, `P(A > a)` (a power law in real networks), slope-area plots, and the look side by side.
- **E0.5 checks:** every land cell reaches an outlet or a terminal basin; the area sum at outlets equals the land
  area; the river overlay against the elevation by eye.
- **Each method choice** (a or b) gets one comparison run with frames.
- **Gate honesty:** exit 0, zero validation messages, both compilers.

## 8. Milestones (frames every round)

- **E0. Reference harness.** Patch inputs saved from a capture (`.npz`: start height, U, K, base level, edge
  inflow); the metrics script. CPU only. First input: s41 at 90 My, flexure on.
- **E0.5. Global drainage classification** (section 4) and the PlanetView river and basin overlay.
- **E1. Core loop on one level.** Uplift, D8, Planchon-Darboux, Jacobi area with edge inflow, explicit stream
  power, explicit diffusion. Compare with E0.
- **E2. Cascade.** Coarse to fine with the C1 resample and structured perturbation. Compare with E0.
- **E3. Multiple flow directions and talus.**
- **E4. Rock.** Strata and blends; the rock render.
- **E5. Sheet sampling on the GPU.** No Python in the loop.
- **E6. Live preview.**
- **E7. Bake path.** Exact methods where the approximations show; 2048^2 patches.
- **Later:** orographic precipitation (discharge in place of area; lakes and endorheic basins from the water
  balance of the E0.5 sinks).

## 8.0 Revision 2026-12-14: Duet's erosion review, and the new order

Source: `docs/planetgen-erosion-options-duet.md` (Duet, 2026-12-14; the author accepted the changes below). Where it
differs from the material and ocean contracts, the contracts win (`docs/planetgen-architecture.md`, LD4 and LD9).

**Adopted from it:**

- **Erosion is a family of nodes that pass one terrain state**, not a height. The state (the E1 buffer layout,
  architecture LD5): bedrock height, sediment thickness, ice thickness, rock datum and strata parameters for `s(p)`,
  U, K multiplier, precipitation, sediment provenance weights, and the drainage graph (receivers, area, sinks). The
  height is bedrock + sediment + ice. A node reads what it needs and writes what it changes.
- **Side outputs:** wear (eroded depth), deposits, flow (area or discharge), rock index, sediment thickness. They are
  the material contract's `exposed_cover`, `sediment_family` and `transport_distance_km` inputs.
- **Sink policy on top of E0.5:** each recorded sink becomes a lake (fill to spill and route through; Barnes 2021
  Fill-Spill-Merge), an endorheic basin (evaporation beats inflow; needs aridity), or a breach (carve through the
  lip; for small pits). Then carve-to-route: each path descends by at least a small gradient. Decided globally first,
  so two patches never disagree about where a lake drains.
- **Talus with an angle per rock layer, depositing into sediment**, not back into bedrock.
- **Sediment:** Yuan et al. 2019 deposition (one parameter G) in the implicit stream power.
- **Cascade fine levels:** Schott et al. 2024 bounded erosion guided by the coarse result. The first E0 cascade test
  (2026-12-14, 594 m from 2.4 km) kept the trunk rivers but added almost no detail in 2 My.
- **Glacial:** glacial stream power (Liebl et al. 2023) first, with an equilibrium-line altitude from lapse rate and
  latitude and a cycle curve; the ice-flow model (Cordonnier et al. 2023) only where the camera stays.
- **Events in time** (as section 8.1 already says): dip-slope landslide and megaflood first; each event reclassifies
  drainage. The Columbia Gorge is the acceptance scene after E2 (layered basalt, a south dip, an uplift arch across an
  older river, repeated floods, slides on the dip-toward side). Candidate site: a trap province of the s41 run
  (eruptions near 52, 112, 168 My) crossed by a classified trunk river.
- **Band ownership:** physics owns what must be consistent over distance (drainage, gorges, strata exposure, glacial
  troughs, lake levels) down to 250 m; the diffusion model adds texture below that, conditioned on the side outputs.

**Changed by the contracts:**

1. **Strata:** the erosion calls the shared 3D stratigraphy function `s(p)` (LD4), not a private 2D datum lookup.
   Duet's "height minus a folded datum" is a special case of it. One function, so cliff bands and the rock under them
   agree, for erosion, shading and the Megascans selector.
2. **Talus amplification at L2 conserves mass.** LD9 needs the mean of four children to equal the parent, or coasts
   and levels jump as the camera descends. A cone takes its volume from the cliff band above it (a cliff retreats by
   what its apron gains), or the cones are baked into a fine erosion tile and enter the pyramid bottom-up.
3. **Lakes report their water level.** A lake from the sink policy is a water surface not at sea level.
   `PlanetSurface` reports water presence and the water surface elevation per pixel (LD9), for the ocean and the
   terrain shading.
4. **The diffusion model runs inside `PlanetSurface` under LD9's rules:** deterministic per pixel, zero mean over
   each set of four children, and no change to land fraction near coasts. Band-limiting its output gives all three;
   a breach-only drainage guard after it is still needed.

**Order from now** (replaces the order of E1 to E4 above; E5 to E7 are unchanged):

1. E0 completion: edge inflow (area from the global pass), then a longer run for the concavity (target 0.4 to 0.6).
2. Strata/Rock: the `s(p)` module, tested in the E0 harness with a dipping, folded datum and layered basalt.
3. E1 core loop with the terrain-state layout, talus per layer into sediment.
4. Sink policy and carve-to-route on top of `geo::ClassifyDrainage`, global first, then per patch.
5. Sediment (Yuan G).
6. E2 cascade with Schott-style bounded fine levels.
7. Glacial stream power.
8. Events (landslide, megaflood) and the Columbia Gorge scene.
9. Orographic precipitation; then L2 talus amplification (mass-conserving); then diffusion conditioning.

Performance numbers marked *(brief)* in Duet's document are not checked against the papers. Read FastFlow (Jain et al.
2024), Janner et al. 2024 and 2026, and Cordonnier et al. 2023 before we plan on them.

## 8.1 Large-scale terrain features: where each one goes (author, 2026-12-12)

Order by geological age: a feature erodes for the time since it formed (Deccan traps, 66 My: deep stepped valleys;
a 10 ky cone: sharp). Three groups:

1. **Before erosion: inputs that erosion carves.** L0 upgrades (Neon), in parallel with E0 to E2.
   - Flood basalts and large igneous provinces (Deccan, Siberian Traps, Columbia River): height, plus layered basalt
     in the rock fields (hard flows over weak interbeds), so erosion makes stepped mesas.
   - Dynamic topography: plume swells, hundreds of metres to 1 to 2 km over 1000+ km (the African superswell). Goes
     into U and the start height; it tilts whole drainage systems.
   - Hotspot tracks: ocean shield chains (Hawaii), continental caldera tracks (Yellowstone, Snake River Plain).
   - Accreted terranes (Neon's Upgrade 5).
   The erosion inputs (section 3.1) read these through K (rock) and U. No new erosion code.
2. **Inside erosion: processes in the loop.** Milestones after E2.
   - Glaciation: ice erosion law where ice exists (fjords, U-valleys, cirques, scoured shield lakes, moraines),
     post-glacial rebound. The largest visual effect for an Earth-like planet.
   - Sediment: deposition (deltas, alluvial fans, coastal plains, sedimentary basins). Also the sink for the L0
     meanT creep from arc volume.
   - Sea level history: a moving base level (rias, drowned fjords, exposed shelves, marine terraces).
   - Megafloods: outburst of an ice-dammed lake (Channeled Scablands), once lakes exist.
3. **After erosion, or as timed events during it.** An "event at time t" hook after E2: a height and rock change,
   then the cascade steps continue, so old events erode and young ones stay sharp.
   - Stratovolcanoes on the L0 arcs, calderas.
   - Impact craters and basins (rare on an active Earth; central on an old or dry world).
   - Rift detail: tilted fault blocks (Basin and Range), rift lakes (East Africa).
   - Smaller: dune seas, karst, carbonate platforms and atolls, loess plateaus.

## 9. Decisions

Taken 2026-12-12: the guide goes into U and K; cascade as E2; E0.5 first.

Open:

1. **Raster patches or HEALPix-native tiles.** Raster for E0 to E6 (recommended); HEALPix tiles when patches
   must tile the planet. E0.5 already gives consistent rivers across patch edges.
2. **Loom needs.** `AddIterated` covers E1. A "run until converged" mode needs GPU-driven dispatch (her design).

## 10. Licence

fastscapelib is GPL-3.0: it stays an offline reference. The GPU code is ours, written from the papers (Braun and
Willett 2013; Planchon and Darboux 2001; Barnes et al. 2014; the routing papers above), not ported from fastscapelib.
