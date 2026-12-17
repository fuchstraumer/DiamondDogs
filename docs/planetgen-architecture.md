# PlanetGen architecture (Opus, 2026-12-14; for the author and Neon)

The top-level map of PlanetGen. It updates D1 ("scale layers", `planetgen-design-notes.md`, 2026-11-29) with what
was built since and with the material contract (`planetgen-material-contract.md`). The detail stays in the layer
documents:

- L0: `planetgen-continuum-design.md` and `applications/PlanetGen/continuum/README.md` (Neon)
- L1: `planetgen-gpu-erosion-plan.md` (Opus and the author)
- Render: `planetgen-terrain-plan.md`, `applications/PlanetView/README.md` (Opus)
- Shared CPU geometry: `modules/PlanetGeo/README.md`

Section 3 is the reason for this document: the decisions that are expensive to change later. Read it before you
add a field, a buffer layout or an export.

## 1. Layers

| Layer | Resolution | Job | Owner | State (2026-12-14) |
|---|---|---|---|---|
| **L0 tectonics** | HEALPix order 7 to 8, global | Thin viscous sheet. Thickness, elevation, ocean ages, arcs, flexure, LIPs. Records the history fields that the lower layers need. | Neon | Upgrades 1 to 5.1 done. Next: 5.2 dynamic topography, 5.3 hotspots, 5.4 terranes. |
| **L0.5 global passes** | L0 grid, CPU | Drainage classification (`geo::ClassifyDrainage`), later provenance distance and climate. | Opus | Drainage done (PlanetGeo). |
| **L1 erosion cascade** | gnomonic patches, 2 km down to 250 m | Uplift against stream power, talus, sediment, rock. Produces height, cover and rivers. | Shared: author, Neon, Opus as applicable or desired | Planned: E0 next. |
| **L2 amplification** | on view, to metres | Detail under the L1 pixel: noise aligned to L0 structure, and the stratigraphy function (LD4). | Opus, later | Not started. |
| **Render and material selection** | per pixel | PlanetView terrain, Megascans selector. Reads all layers at native scale. | Neon; Megascans agent | PlanetView imports L0; selector contract v2. |
| **Ocean surface** | clipmap, HEALPix orders 7 to about 20 | Reads `PlanetSurface` (LD9), sea level, shore type, river mouths. | Ocean agent | Contract in `ocean-surface-conditions-plan.md`, section 7. |
| **Climate** | L0 grid, then L1 | Temperature, wind, precipitation (orographic), aridity, ice. | open | Not started. Global knobs stand in. |

## 2. Data flow

```
L0 frames (*_frames.f32, raw_frames.json)
  -> L0.5 drainage, provenance distance           (CPU, PlanetGeo)
  -> L1 erosion: start height, U, K, rock volume, edge inflow
       -> height, exposed_cover, sediment_family, rivers, wetness
  -> L2 + render: stratigraphy function s(p), amplification noise, material selection
```

Each L0 field is a separate frame file with a key in `raw_frames.json`. PlanetView and the erosion harness read the
same files. Keep this pattern.

## 3. Lock-in decisions (decide before the code depends on them)

Each item says what is true today, what the later layers need, and what becomes expensive if it waits.

### LD1. Strain history is the integrated deformation gradient, without decay

- **Today:** the code keeps only the instant velocity gradient (`CellGrad`, per step). The design document
  (section 3.1) lists an accumulated strain tensor `S` that decays with `tau_s`. It is not implemented.
- **Need:** fold strike, shortening and crustal thickening for the fold fields and the stratigraphy function.
  Integrate `F <- F + dt (grad v) F` per cell, reset `F = I` where new crust forms.
- **Why decide now:** a decaying `S` erases the fold record, but rock keeps its folds forever. Decay is right for
  weakening (a mechanical memory) and wrong for geology (a recorded history). Keep two fields if the rheology needs
  the decaying one. Advect `log` of the stretch, not `F` itself, to limit smearing (LD2).
- **Owner:** Neon. Cost: 4 floats per cell and one integration step.

### LD2. Trait transport: Eulerian or markers

- **Today:** every trait is Eulerian (MUSCL). Review #25 measured about +21% interior diffusion on the LIP tracer
  with minmod. Mailbox #28 (2026-12-14): a Superbee limiter on `Lip` and `T` brought it to -0.4% over 40 My. So
  option (a) below is proven for a scalar tracer; a tensor (`F`) and weight vectors still need their own budget.
- **Need:** sharp provenance, sharp fold belts, sharp sutures, and resets (LD6) over runs of 240 My and more.
- **Why decide now:** each new trait (`rock_family` weights, `F`, ages) adds to whichever transport exists. Moving
  ten traits to markers later is a large rewrite. Moving three now is smaller.
- **Options:** (a) Eulerian with a compressive limiter (MC or superbee) and log-stretch for `F`: cheap, fits today.
  (b) Marker-in-cell, about 4 markers per land cell (Gerya): no diffusion, but particle seeding, reseeding and a
  GPU sort. Recommendation: (a) now for the tier 1 fields, with a measured diffusion budget per trait; (b) when runs
  pass about 300 My or a trait fails its budget. Neon decides the method.
- **Markers cost less than they look (author, 2026-12-14):** the marker bookkeeping (bin each marker by cell,
  compact, reseed) has the shape of the old pixel-plate domain work. The author's sort kernel for that path (K values
  per thread, then wave ops, LDS, and wave ops again for the tail) was deleted in the plate cleanup but is in git
  history. Start there, with the lessons of that path, if LD2 moves to markers.

### LD3. Provenance is a first-class L0 output

- **Today:** scalar `Trait` (stiffness), `Volc`, `Damage`, `Lip`, `Arc`. The design's lithology fractions `q_k`
  (`craton`, `volcanic`, `arc`, `metamorphic`, `sediment`) are not implemented.
- **Need:** `rock_family` weights (contract section 2) and `resurface_age_my`.
- **Why decide now:** the weights can be derived from the scalars plus event tags while there are few events. Each
  new event type (hotspots, terranes) should write its provenance when it is added, not later.
- **Recommendation:** implement `q_k` with the contract's families, written by each event at the time it deposits
  crust. Derive stiffness from `q_k` later, so that one field does not carry two meanings.

### LD4. Stratigraphy is one 3D function, shared by erosion, amplification and shading

- **Today:** the erosion plan has "strata index from height minus datum" (E4), a 2D idea.
- **Need:** outcrop folds on cliffs, canyon walls and sea cliffs, and differential erosion through folded layers
  (hogbacks, ledges, stepped canyons; Cordonnier et al. 2018).
- **Design:** a Slang module evaluates `s(p)` at any 3D point: depth below the datum, plus fold terms along
  `fold_strike` with the amplitude set by `fold_shortening` and the wavelength by `fold_wavelength_m`, plus a
  noise warp and fault offsets. `s` gives the layer index; a table gives the layer's family, hardness, talus angle
  and colour. E4 uses `hardness(s(p))` for K. The terrain shader uses the same `s(p)` for the material.
  Deterministic, no state, evaluable anywhere.
- **Erosion calls it too** (Duet review, 2026-12-14): the strata node of the erosion is `s(p)`, not a private datum
  lookup. A datum that is folded and tilted is a special case of `s(p)`.
- **Why decide now:** if E4 is built on a 2D rock map, the shading and the erosion disagree, and the change is a
  rewrite of E4. The function is small. Build it before E4.
- **Status (2026-12-14):** built. `geo::EvaluateStrata` (double), `ddStrata.slang`, `strata.py`; StrataGpuTest
  and `strata_check.py` hold the three equal (PlanetGeo README, "Stratigraphy"). Returns the bedding normal too
  (Megascans request). Inputs today are a design model file; the L0 fold fields (LD1) and `rock_family` (LD3) feed
  it when they exist. Open: the frame on the sphere. `u` is local, so PlanetView needs one frame per region with
  blends between frames, or per-region phases.

### LD5. The erosion data layout carries sediment provenance and a layer stack from E1

- **Today:** the plan's buffers are height, datum, area, receiver, flow weights, U, K and rock weights.
- **Need:** `sediment_family` weights carried with the flux, mixed at junctions; a bedrock surface plus a
  sediment thickness (a two-layer stack at least); travel distance.
- **Why decide now:** going from one sediment channel to 6 to 8 changes memory and bandwidth several times, and
  every kernel signature. E1 can fill only one family, but its layout must have the channels.
- **The layout** (Duet review, 2026-12-14; erosion plan, section 8.0): one terrain state that every erosion node
  reads and writes: bedrock height, sediment thickness, ice thickness, strata parameters for `s(p)`, U, K multiplier,
  precipitation, sediment provenance weights, and the drainage graph (receivers, area, sinks). The height is
  bedrock + sediment + ice.
- **Owner:** the author (kernels), Opus (budget numbers in E0).

### LD6. One event clock per cell

- **Today:** separate ages (ocean age, LIP timing, rift damage healing). No "time since resurfacing".
- **Need:** `resurface_age_my` for the contract, for the event hook (erosion plan, section 8.1, group 3), and for
  the reset rules of LD1.
- **Rule:** every event that makes new surface rock sets the clock. Burial by sediment sets it in L1.

### LD7. Fields name their scale; categories are weights

- The selector and L2 read each field at its native scale. No layer upsamples a category as a hard label.
- Every contract field exists from the first version, as a constant or a global knob if no layer computes it yet
  (`fe_oxide`, `aridity`). Climate then replaces constants without a change to the readers.

### LD9. One surface function for every consumer (added 2026-12-14, for the ocean contract)

- **Need:** the ocean (`docs/ocean-surface-conditions-plan.md`, section 7) asks for land fraction, depth and coast
  data per nested pixel up to order 16 to 20. PlanetView's terrain needs the height at the same pixels.
- **Rule:** one Slang module, `PlanetSurface`, returns the signed elevation (and the fields derived from it) for any
  nested HEALPix pixel at any order. Terrain draws it; the ocean takes land fraction and depth from it at the same
  order. Two separate functions give a seam at every coast.
- **Sources:** an L1 erosion tile where one exists (to about order 15, 250 m); else L2 amplification of the coarse
  data, seeded by the pixel index (deterministic).
- **Consistency (parent = mean of the four children):** L2 detail must have a zero mean over each set of four
  children. Where an erosion tile exists, the parent levels are built bottom-up from the tile (a mip pyramid,
  GpuPyramid), not top-down from L0, because erosion lowers the mean.
- **Shared values:** the frame's sea level comes from L0 for every consumer.
- **Water that is not sea** (added after the Duet review): a lake from the erosion's sink policy has its own surface
  level. `PlanetSurface` reports, per pixel, whether water covers it and the water surface elevation (sea level or
  the lake level), so the ocean and terrain shading agree on lakes too.
- **Detail that adds mass must take it from nearby.** L2 talus cones take their volume from the cliff band above
  them (the cliff retreats by what the apron gains), so the mean of four children stays the parent. The same rule
  holds for any L2 node.
- **The diffusion model** runs inside `PlanetSurface` under these rules: deterministic per pixel, zero mean over each
  set of four children, no change to land fraction near coasts (band-limited output), then a breach-only drainage
  guard. Physics owns structure that must be consistent over distance down to 250 m; diffusion adds texture below.
- **Why decide now:** terrain and ocean would otherwise each start their own refinement, and the bottom-up rule
  must exist before the first erosion tile does.

### LD8. Raster patches now, HEALPix tiles later (unchanged)

Erosion plan decision 1. The stratigraphy function (LD4) works in 3D world space, so it does not care which.

## 4. Order of work

| Step | Who | Depends on |
|---|---|---|
| Decide LD1, LD2, LD3 (one mailbox decision-request) | author, Neon | this document |
| E0 reference harness, with LD5 budget numbers | Opus | none |
| L0: `F` integration, `q_k` provenance, event clock | Neon | LD1 to LD3 decisions |
| L0 5.2 to 5.4 (each writes provenance and the clock) | Neon | the item above |
| Stratigraphy function module (LD4) and a PlanetView preview on L0 cliffs | Opus | `F` fields (a synthetic belt first) |
| E1 core loop with provenance channels | author | E0, LD5 |
| `transport_distance_km` on the drainage field | Opus | none |
| E2 cascade, E3 talus and MFD, E4 rock through `s(p)` | author, Opus | E1, LD4 |
| Contract tier 1 export for the Megascans selector | Opus | E1 |
| Climate (precipitation, aridity, ice) | open | E2 |

## 5. Open questions for the author

1. LD2: Eulerian with a measured budget now, or markers now?
2. LD3: should stiffness come from `q_k` (one source of truth), or stay a separate advected trait?
3. Who owns climate?
