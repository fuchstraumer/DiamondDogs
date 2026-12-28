# PlanetGen Patch Extraction (`planet_patch` & `PlanetPatchExtract`)

`planet_patch` and its CLI `PlanetPatchExtract` are pure-CPU C++23 transforms that bridge global L0 tectonics ([`PlanetContinuumSphere`](../continuum/README.md)) to regional L1+ erosion ([`PlanetErosionPatch`](../erosion/README.md)). The library links only `foundation`, `planet_geo`, and `content_compiler`, with no RHI, Vulkan, or Loom dependencies.

For past migration checks and bug post-mortems, see [`HISTORY.md`](HISTORY.md).

---

## Quick Start, Cuts, and Tests

```powershell
PlanetPatchExtract.exe --run=<continuum_dir> --frame=85 --center=25.8,137.1 --cut=parent --out=<parent_dir>
PlanetPatchExtract.exe --run=<continuum_dir> --frame=85 --center=25.8,137.1 --cut=patch --out=<patch_dir>
```

| `--cut` | Width | Grid | Margin | External River Context | Cell Size |
|---|---|---|---|---|---|
| `patch` (default) | 640 km | 512 px | 128 px per side | 2.5 widths | 1.25 km |
| `parent` | 3840 km | 768 px | none | 1.25 widths | 5.0 km |

- **Dials:** `--fault-heal-my` (default `100` My; `0` disables healing) and `--seam-softness` (default `1`; `0` disables terrane seam softening). Test overrides: `--size-km`, `--px`, `--margin-px`, `--inflow-context`.
- **Runtime:** ~1.4 s per patch (dominated by line integral convolution in `FoldFields`).
- **Tests:** C++ unit tests (`JointsGrowWithTheColdStrain`, `BandsCurveWithTheFolds`, `ParentAndPatchDrawTheSameBands`, `DryBasinsHoldRedBeds`, `AWholeBasinHasOneKindOfFill`, `TheDesertBeltIsTheSameNorthAndSouth`) plus continuum test C6 (`cold_strain`).

---

## Technical Layout

| File(s) | Responsibility |
|---|---|
| `patch_main.cpp`, `PatchIo.*`, `PatchTypes.*` | CLI entry point, `.npy` / `patch_meta.json` / `strata_model.json` / `eruptions.json` writers, shared types. |
| `PatchTransforms.*`, `ContinuumArchive.*` | 8-stage `ExtractPatchPipeline` and `raw_frames.json` / frame reader. |
| `TerraneStrata.*`, `TerraneWeld.*` | Sphere-wide small-terrane welding, per-terrane lithology stacks, 4-part cover, basement bands, faults, and seams. |
| `FoldFields.*` | Bidirectional 60 km LIC along local fold strike (`band_noise`, `fault_m`, `layer_lift_m`, `fold_growth_m_per_yr`). |
| `RockCracks.*` | Maps continuum `cold_strain` to basement joint density (`log_joints_per_m.npy`). |
| `VolcanoSites.*` | Sphere-wide deterministic 25 My volcanic eruption planner (`eruptions.json`). |
| `BasinRim.*` | Restores narrow rims between closed below-sea basins and ocean (`RestoreBasinRims`). |
| `PatchKinds.*` | ContentCompiler integration (`RegisterPatchKinds`). |

---

## Transform Pipeline (`ExtractPatchPipeline`)

Each stage is a stateless function in `PatchTransforms.hpp`:

1. **`LoadContinuumFrame`** — Reads `raw_frames.json` and continuum frames `f - 1` and `f` (single-frame marker read; rejects captures without `desert_my` with `NoWearMarkers`). Computes `ElevationAboveSeaKm`, `UpliftMmYr` (from `rock_uplift` on land, `0` under sea), and `KMult` (from `damage / T` only; rock layers carry intrinsic rock strength).
2. **`FloodConnectedOceanSphere`** — Global nested-HEALPix 8-neighbor BFS (`geo::HealpixNeighbors8`) seeded from thin oceanic crust (`T <= 20 km` and `elev < 0`, or global minimum) across `elev < 0`, keeping enclosed below-sea rift basins as inland basins.
3. **`FloodConnectedOceanPatch` + `GrowOceanToShore` + `RestoreBasinRims`** — Runs border-seeded 4-connected BFS on `start_m <= 0`. `GrowOceanToShore` extends the coarse 25 km ocean mask over below-sea cells by at most one planet cell to remove 45°-skewed coastline slivers without breaching narrow basin necks. `RestoreBasinRims` inserts a quarter-cell-wide ridge (fading over half a cell) at the midpoint between ocean and any below-sea closed basin within two planet cells, using `depression_depth` so resampling cannot breach narrow basin gates.
4. **`SampleGnomonicPatch`** — Resamples nested HEALPix onto a tangent-plane gnomonic grid via bilinear face interpolation (seamless inverse-distance 8-neighbor cross-face fallback), separable half-cell Gaussian smoothing, nematic double-angle $(\cos 2\theta, \sin 2\theta)$ fold-strike averaging, `WeldSmallTerranes`, and `geo::BendStrataEdge` curved terrane boundaries.
5. **`ComputeEdgeInflow`** — Runs Barnes (2014) Priority-Flood, D8 steepest descent, and Kahn topological accumulation on a wider context grid (`context * full_km` at `0.5 * cell_km`), projecting external river catchments onto ring-1 `edge_inflow_m2`.
6. **`DeriveFoldFields`** — Computes `band_strength`, `fold_wavelength_km`, curved fold-aligned fields (`FoldFields.*`), and `fold_growth_m_per_yr.npy`.
7. **`DeriveTerraneRock`** — Builds one deterministic lithology stack per `(terrane, cover_kind)` (`strata_model.json`), cover thickness maps, the stack of the basin fill (`fill_stack_id.npy`), fault freshness, cracks, and soft terrane seams.
8. **`PlacePatchEruptions`** — Generates a sphere-wide deterministic 25 My eruption schedule (`eruptions.json`) so parent and child patches always share identical volcanoes.

---

## Core Algorithms and Math

### Terrane Welding and Lithology Stacks (`TerraneWeld.*`, `TerraneStrata.*`)

- **Small-terrane welding (`WeldSmallTerranes`):** Runs sphere-wide so all patches agree. Non-island fragments under `10,000 km²` (`MinTerraneCells`) merge into the neighbor sharing the longest border. Connectivity includes corner neighbors and 1-cell gaps so diagonal 1-cell-wide strips do not disintegrate. Modifies `terrane_id` only (`volc_km` and `rock_family` stay intact).
- **Stack IDs (`StackId = 8 * terrane + kind`):** Every terrane derives global properties from sphere-wide statistics plus a hash of its ID (for layer thickness and dip), guaranteeing parent/patch agreement. Per-cell cover type (`CoverKinds`) picks limestone platform (warm carbonate > cool clastic), shale/sandstone (cool clastic dominant), or red beds (desert sand > shelf rock); basalt-trap and volcanic-pile terranes keep one type everywhere; cells with `< 1 m` cover use the terrane-wide type. Stacks within one terrane share basement, folds, bands, and faults (`WithKind`) with no seam between them.
- **Basement and rock strengths (`RockOf`):** Basement pairs the terrane's primary deep rock with a secondary banded rock along folds (belts are 50–80% gneiss, 20–50% slate). Base erodibility multipliers: shale `1.4`, sandstone `1.0`, limestone & gneiss `0.55`, felsic lava `0.4`, basalt `0.3`, granite `0.25`. Exports `bottom_grade.npy` and `exhumation_km.npy` for depth-based metamorphism in [`erosion/README.md`](../erosion/README.md#lithology-tectonics-volcanoes-rebound-glaciers-and-rain).
- **4-part cover accounting:** Total cover thickness is:

  $$\text{cover\_m} = \min(\text{shelf\_rock}, 3.5\text{ km}) + \text{basin\_fill} + \text{lava} + \max(3\text{ m/My} \cdot \text{desert\_my} - \text{worn\_km},\; 0)$$

  Also writes `cover_fill_m.npy` and `cover_lava_m.npy` so erosion applies distinct rock strength to each cover layer.
- **Red beds in dry basins (`DryBasins`, `fill_stack_id.npy`):** Basin fill in a dry basin takes its layers from the red-bed stack of its terrane; `0` = plain fill. The shelf rock and lava below keep their own kind.
  - A basin is land with $\ge 1$ m of fill, joined over the 8 neighbors. A whole basin has one kind, because it shares its sediment: dry when most of its fill volume lies in the desert belt (15–35° latitude, `DesertBelt`).
  - The ID is also set on cells around a basin, because finer erosion levels have some fill past the basin edge.
- **Old faults and seams:** Fault lines trace fold strike, spaced `14 km` (shattered by `fold_shortening` or `peak_damage` saturating at $\ln\beta = 0.45$) to `70 km` (quiet), up to `2.5×` softer. Faults heal with `last_orogeny_my` age via $0.35 + 0.65 / (1 + \text{age} / \tau_\text{heal})$ (floor `0.35` preserves Appalachian-style old lineaments; actively breaking `damage` stays fresh → `fault_fresh.npy`). Terrane seams are `5 km` wide and `2×` softer at their center (`--seam-softness`).

### Fold-Aligned Fields and Growing Folds (`FoldFields.*`)

- **Curved LIC (`FollowFolds`):** Traces a 60 km path in both directions along the local double-angle fold strike (falling back to terrane axis where unfolded) and averages noise along it (Cabral & Leedom 1993), producing strike-parallel bands and faults that curve with arcuate ranges.
  - `band_noise.npy` (unit spread): secondary basement rock appears below a terrane threshold calibrated on 2,048 straight test paths (matching parent and patch).
  - `fault_m.npy`: distance to the nearest zero crossing of a second LIC field.
  - `layer_lift_m.npy`: vertical fold + fault displacement, dipping with local shortening and capped at `700 m` spread for wide folds.
- **Growing-fold kinematics (`fold_growth_m_per_yr.npy`):** Bending a layer into amplitude $s$ and wavelength $w$ shortens it by $2\pi^2 s^2 / w^2$; converting shortening rate $e = \max(-\nabla\cdot\mathbf{v}, 0)$ into fold amplitude gives $ds/dt = e w^2 / (4\pi^2 s)$. For tight folds ($w = 22$ km, $s = 700$ m), this evaluates to `25 × squeeze × fold_lift` (fault offsets excluded).

### Basement Cracks (`RockCracks.*`) and Volcanoes (`VolcanoSites.*`)

- **Cracks (`log_joints_per_m.npy`):** Maps continuum `cold_strain` to $\log_{10}(\text{joints/m})$ via an empirical power law from `0.1/m` at strain $\le 0.02$ (massive granite) to `25/m` at strain $\ge 2.0$ (crushed rock). New volcanic crust has no cracks; seafloor (`T <= 20 km`) receives young-belt values.
- **Volcanoes (`PlanEruptions`, `eruptions.json`):** Selects cells with `last_eruption_my <= 2.5 My` in fixed random order subject to minimum spacing, then schedules out-of-phase active/rest cycles over 25 My migrating up to `14 km` (`35 km` at hotspots). Old flood basalts are excluded (already in `lip_km`). All `SiteRule` values are empirical Earth analogs:

  | Source | Kind | Spacing | Active | Rest | Volume |
  |---|---|---|---|---|---|
  | Arc | Stratovolcano | 65 km | 0.4–1.1 My | 0.2–1.6 My | 70–380 km³ |
  | Hotspot (`T > 30 km`) | Ash flow + caldera, then dome | 130 km | 0.06 My | 2–6 My | 400–1,800 km³ |
  | Hotspot (thin crust) | Shield | 120 km | 0.8–1.8 My | 0.5–2.0 My | 4,000–25,000 km³ |
  | Rift | Small basalt cones | 45 km | 0.2–0.6 My | 0.4–1.6 My | 8–60 km³ |

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **Do not subtract `worn_km` from shelf, fill, or lava:** `PlanetContinuumSphere` (`DenudeSinkCS` and marker updates) already deducts denudation from `BasinFill`, `Volc`/lava, and shelf-rock markers. `worn_km` is subtracted *only* from `desert_my` sand to avoid double-counting wear.
- **Desert sand is a terrane-wide mean:** Markers have no free bits left for desert exposure, so `desert_my` is tracked per terrane on the host rather than per cell.
- **Dry basins use today's latitude:** On four test planets the belt also held when 80–92% of the top 100 m of dry fill was laid down, but only for 44–76% of all of it. Aridity from the climate will replace the belt.
- **Patch-center frame dependence:** Patches with different center coordinates use different tangent frames, so 2D procedural noise differs across shifted centers (sphere-space noise is deferred to the HEALPix root stage).
- **Empirical laws:** The `3 m/My` desert sand rate, `cold_strain → joints` power law, fault healing formula (`0.35 + 0.65 / (1 + age / tau)`), and volcano `SiteRule` table are empirical choices without single-paper closed forms.
- **Legacy capture cutoff:** Captures predating `desert_my` (before 2026-12-26) fail with `NoWearMarkers` (climate can still read them).

---

## Data Contracts and ContentCompiler Integration

### Continuum Marker Channels Consumed

| Channel | Meaning | Consumed For |
|---|---|---|
| `worn_km` | Denudation removed from top of crust | `exhumation_km.npy`, desert-sand deduction, basement grade |
| `meta_grade` | Peak crustal-base grade (not surface) | `bottom_grade.npy` (maximum exposable basement grade) |
| `damage` | **$T \cdot D$** (km; $D = \ln\beta$) | Divided by $T$ → `KMult` and active rift faults |
| `peak_damage` | Lifetime max damage (0–1.5) | Terrane shattering / fault spacing |
| `last_orogeny_my` | Time since last mountain building | Fault and seam healing (`fault_fresh.npy`) |
| `terrane_id`, `rock_family`, `fold_strike`, `fold_shortening` | Origin, lithology, deformation | Terrane stacks, bands, LIC fold fields |
| `volc_source`, `last_eruption_my` | Eruption type and recency | `eruptions.json` |
| `cold_strain` | Brittle surface strain since exhumation | `log_joints_per_m.npy` |
| `warm_carbonate_km`, `cool_clastic_km` | Remaining shelf rock (km) | Per-cell cover thickness (≤ 3.5 km) and cover type |
| `desert_my` | Terrane-mean dry-lowland My (15–35° lat) | Desert sand cover and red beds |
| `rock_uplift` | Pre-wear Lagrangian crustal uplift (km/My) | `UpliftMmYr` |
| `peak_extension`, `volc_intensity`, `land_my`, `hot_my` | Stored in `raw_frames.json` | Reserved (unused here) |

### ContentCompiler (`PatchKinds.hpp`)

`RegisterPatchKinds(cc::KindRegistry&)` registers content-addressed `cc::Kind` nodes (`planet.ConnectedOceanPatch`, `planet.ExtractContinuumPatch`) outputting standard `cc::field::FieldSamples` (`CpuBytes`) artifacts for `cc::Executor` graphs.
