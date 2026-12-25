# PlanetGen Patch Extraction (`planet_patch` & `PlanetPatchExtract`)

Pure-CPU C++23 data transforms that replace the Python `e0_patch.py` + `patch_npz_to_dir.py` roundtrip between `PlanetContinuumSphere` (L0) and `PlanetErosionPatch` (L1). Links `foundation`, `planet_geo`, and `content_compiler` with no RHI, Vulkan, or Loom dependency.

## Transform Pipeline

Each step is a stateless function in `PatchTransforms.hpp` and composes into `ExtractPatchPipeline`:

1. **`LoadContinuumFrame`**: Reads `raw_frames.json` and frames `f - 1`, `f` and `f + 1` from a continuum capture, computes `ElevationAboveSeaKm`, the lasting `UpliftMmYr` (see "Lasting uplift"), and `KMult` (from `damage` only: the rock layers carry the strength of the rock), and loads optional tectonic/lithology layers. It also walks back through the frames for the past of each terrane.
2. **`FloodConnectedOceanSphere`**: Global L0 connected-ocean BFS on nested HEALPix (`geo::HealpixNeighbors8`). Seeds from thin oceanic crust (`T <= 20 km` and `elev < 0`, or the global minimum if none exist) and floods across `elev < 0`. Enclosed below-sea continental rift basins are kept as land / inland basins instead of ocean.
3. **`FloodConnectedOceanPatch`**: 2D border-seeded 4-connected BFS on a gnomonic patch (`start_m <= 0`), converting enclosed below-sea ponds to inland basins.
   - **`GrowOceanToShore`**: the planet's ocean mask has cells of 25 km that stand at 45 degrees to the patch in places. Without this step the coast copied them: slivers of ground below the sea counted as land. The mask grows over ground below the sea by at most one planet cell, so a closed basin behind a narrow neck stays a basin.
4. **`SampleGnomonicPatch`**: Tangent-plane gnomonic resampling from nested HEALPix (`geo::Healpix`) using bilinear face interpolation (with seamless inverse-distance 8-neighbor cross-face seam fallback) + separable half-cell Gaussian smoothing, nematic double-angle `(cos 2θ, sin 2θ)` fold strike averaging, and `terrane_id` with bent edges.
5. **`ComputeEdgeInflow`**: Runs Barnes (2014) Priority-Flood + steepest-descent D8 routing + Kahn's topological area accumulation on a wider context grid (`context * full_km` at `0.5 * cell_km`), mapping external land catchments crossing into the patch onto ring-1 `edge_inflow_m2`.
6. **`DeriveFoldFields`**: Derives `band_strength` and `fold_wavelength_km`.
7. **`DeriveTerraneRock`**: One stack of rock layers for each terrane (`strata_model.json`), the thickness of the cover (`cover_m`), and soft seams (into `KMult`). See "Rock of a terrane".
8. **`PlacePatchEruptions`**: The volcanoes that erupt in or near the patch during the erosion run (`eruptions.json`). See "Volcanoes".

## Rock of a terrane (`TerraneStrata.*`)

A terrane is a piece of crust with one origin. Each one gets its own stack of layers from facts about the whole terrane on the sphere, and a hash
of its id for the rest (thickness, tilt). So a parent and a patch agree with no tuning, and no patch has a model of its own.

- **The past picks the kind of rock** (Neon's idea). The ids stay the same through a run, so the tool reads every second frame back to the start and adds up, for
  each terrane, the time under a shallow sea (warm: under 35 degrees of latitude) and as dry lowland in the desert belt. Mostly basalt with lava on it: traps. Mostly
  volcanic: a volcanic pile. More desert than sea: red beds (sandstone, shale). A warm sea: a limestone platform. A cold one: shale and sandstone.
- **The cover** is 40 m of sediment for each My under a shallow sea and 3 m for each My of desert, at most 3.5 km (our numbers), plus the basin fill and the flood
  basalt of the cell, minus the rock that the planet wore off. So some plains are bare shield, and others carry kilometres of layers.
  This is the rule of a run without `worn_km`. For newer runs see "The cover of each cell".
- **The basement has two rocks.** The planet's most common deep rock, and the next one in bands along the folds, with the planet's own shares.
  Belts are 50 to 80 % gneiss and 20 to 50 % slate that way.
- **Strength** comes from one table (`RockOf`): shale 1.4, sandstone 1, limestone and gneiss 0.55, felsic lava 0.4, basalt 0.3, granite 0.25.
- **Old faults:** lines along the folds, 14 km apart in a shattered terrane and 70 km in a quiet one, up to 2.5 times softer. Two things shatter a terrane: folding
  (`fold_shortening`) and stretching (`peak_damage`, full at ln beta = 0.45, where the planet also weakens the crust fully).
- **The grade of the basement** (`bottom_grade.npy`, `exhumation_km.npy`): the erosion makes slate, gneiss and granulite from them (erosion README, "Basement rock by depth").
- **Old faults heal** (`--fault-heal-my`, the half time, 100 My by default, 0 = off). A fault or seam keeps `0.35 + 0.65 / (1 + age / half time)` of its softness. The age is the time since the last mountain building at the place (`last_orogeny_my`).
  Without mountain building on record it keeps 0.35: an old fault still leads a river, as in the Appalachians. Crust that breaks today (`damage`) is fresh at any age, so rifts stay soft. The law and its numbers are our choice. A run without `last_orogeny_my` (before 2026-12-23) heals nothing.
  The cells of the planet compute it, and `fault_fresh.npy` has it for the patch.
- **Seams** between terranes are crushed rock: twice as soft in the middle, 5 km wide (`--seam-softness`, 1 = default, 0 = off).
- **Bent edges.** The planet's cells are 25 km wide. `geo::BendStrataEdge` moves the place where the id is read by noise, with the wavelengths that the grid can show.
  Each finer level of the erosion adds only its own.
- **Known limits.** The time under the sea does not know when the planet wore the cover off. Two patches with different centres have different frames, so their
  noise differs: the HEALPix root (stage 5) needs noise on the sphere.

## What the markers record, and what this tool makes of it

| Channel | Means | Used for |
|---|---|---|
| `worn_km` | Rock that denudation took off the top of the crust | `exhumation_km.npy`: how much cover is gone, and which basement rock shows |
| `peak_burial` | The greatest thickness of the crust | Only in a run without `worn_km`: greatest thickness minus thickness now. That also counts stretching, so it is too large |
| `meta_grade` | The grade at the bottom of the crust at its thickest, not at the surface | The highest grade that the basement can show |
| `damage` | **Thickness x damage**, in km. Damage is ln beta, how far the crust stretched. Squeezing takes it away | Divided by the thickness: `K_mult`, and the faults of crust that breaks now |
| `peak_damage` | The greatest damage, 0 to 1.5 | How shattered a terrane is, together with its folds |
| `last_orogeny_my` | The last mountain building | Old faults heal |
| `terrane_id`, `rock_family`, `fold_strike`, `fold_shortening` | Origin, rock and folds | The stack of each terrane, bands, folds |
| `volc_source`, `last_eruption_my` | The last eruption | Volcanoes |
| `orogeny_count`, `peak_extension`, `volc_intensity`, `paleo_lat`, `resurface_age` | See `raw_frames.json` | Nothing yet |
| `warm_carbonate_my`, `cool_clastic_my` | Time as a warm or a cool shelf, **less what wore away since** | The thickness of the shelf rock of each cell. The kind of rock still comes from the frames, per terrane |

A run without `worn_km` (before 2026-12-24, 21:00) has `peak_damage` in another unit: thickness x damage was read as damage, so half of the land was at the limit.
The tool keeps the old rules for such a run, and its patches do not change.

## The cover of each cell (`--cover`)

One mean per terrane hides most of the variation: on the test planet 70 % of the variance of the shelf time is inside terranes. So a run with `worn_km` takes the shelf rock from the markers.

| `--cover` | Cover |
|---|---|
| `terrane` | mean shelf + desert + fill + lava - worn. The old rule, and the only one for a run without `worn_km` |
| `net` (default) | shelf of the cell + fill + lava + (desert - worn, not below 0) |

- **The planet already takes its wear off.** `DenudeSinkCS` strips the basin fill first, then the lava, and makes both fields smaller. The markers make the shelf time smaller where the ground is
  higher than 0.5 km. So the old `- worn` counts the wear of these three twice.
- **Check.** Each land cell was carried back along the crust velocity through all frames, and shelf rock was laid down and worn off in the true order. That gives the marker's own shelf time and `worn_km`
  again (correlation 0.96 and 0.97). Against it the shelf rock of the markers has a correlation of 0.95 and a mean of 0.58 km (0.53 with the true order). Shelf rock minus `worn_km` leaves none at the coast place, where 46 % of the land has some.
- **Known limit.** The markers strip at most 10 m per My, much slower than high ranges wear. So thin shelf rock covers 25 % of the land in place of 19 %.
- The desert has no marker. It stays a mean of the terrane.
- **With `net` the cover knows its rock.** The tool also writes `cover_fill_m.npy` and `cover_lava_m.npy`, and the erosion takes the rock of each part (erosion README, "The cover knows its rock").
  At the test place `old` 89 % of the cover is flood basalt. As shale and sandstone, the rock of the terrane there, it turned the range into a smooth plateau.

## Cracks (`RockCracks.*`, `log_joints_per_m.npy`)

How cracked the basement at the surface is, as log10 of the joints per metre, summed over all sets. The erosion reads it with `--cracks` (erosion README, "Cracks").
The idea is Molnar et al. 2007: rock is massive where it missed the strain of mountain building while it was cold.

- **How.** `SurfaceRockStrain` carries each continental cell under the patch back along the crust velocity through all frames (8 steps per frame) and adds up the strain rate (`edot`). Three things do not count:
  - strain slower than 1e-3 per My. Plates that do not break still flow a little in the model;
  - strain before the last granite came in (magma of 2 km and more in all, in steps over 0.3 km), once 2 km of its roof are gone. This covers 12 % of the land;
  - strain while the rock lay deeper than 20 km, half at 15 km, all counts above 10 km.
- **From strain to joints: our own law.** 0.1 per metre at a strain of 0.02 and less, 25 at 2 and more, a power law between. No paper gives one. The two ends are massive granite and crushed rock.
- **What it adds.** Folds and damage explain 67 % of it (gradient boosting, places not seen). The new part is quiet shields and late granite.
- **The depth rule does almost nothing on our planet.** Only 1 % of the land loses more than half of its strain to it. The planet wears its high ranges by 0.13 mm per year at most, so rock from 15 km hardly comes up. With 10 times that wear it would be 34 %.
- Only a run with `worn_km` has it, and only the cells near the patch are traced (1.2 s more for a parent of 3840 km, 0.1 s for a patch). Tests: `CracksCountTheColdStrainOfTheRockAtTheSurface`, `CracksTravelWithTheCrust`.

## Fields along the folds (`FoldFields.*`)

Bands, faults and the folds of the cover follow the planet's fold direction at each place. The first version used one direction for a whole terrane. In a
curved range that is wrong by 30 degrees in the middle case and by up to 79, and the ridges ran straight into the sea.

- **How.** From each cell a path of 60 km goes both ways along the local direction (`FollowFolds`), and noise is averaged along it (line integral
  convolution, Cabral and Leedom 1993). The noise stays the same along the path and changes across it, so the stripes curve with the range. The direction is a doubled
  angle weighted with the strength of the folds, because an axis has no sign. Where the planet has no folds, the terrane's own axis takes over.
- `band_noise.npy`: spread 1. The second rock is where it is under the terrane's threshold, which comes from 2,048 straight test paths, so parent and patch get the same one.
- `fault_m.npy`: metres to the nearest place where a second noise changes its sign. `layer_lift_m.npy`: how far folds and faults lift the layers.
  The dip follows the planet's shortening at the place. Wide folds stay flat (a spread of 700 m at most): without that limit, quiet terranes got rings of layers 8 km high beside a range.
- The patch takes about 1.4 s, most of it here. Tests: `BandsCurveWithTheFolds`, `ParentAndPatchDrawTheSameBands`.

## Growing folds (`fold_growth_m_per_yr.npy`)

A layer that is bent into waves of spread s and wavelength w is shorter by 2 pi^2 s^2 / w^2. So if the crust is squeezed at a rate e, and all of it goes into folds, the spread grows by
e w^2 / (4 pi^2 s). For tight folds (w = 22 km, s = 700 m) that is 25 times the squeeze: 1 % of squeeze lifts an arch by a quarter of its height. `BuildFoldFields` writes this rate for every
cell, as 25 x squeeze x the lift of the folds (without the faults).

- The squeeze is the negative part of `vel_div`. A capture without that channel gets no growing folds.
- The erosion takes a share of it (`--fold-growth`).

## Volcanoes (`VolcanoSites.*`, `eruptions.json`)

The planet says where volcanoes erupt (`volc_source`: arc, hot spot, rift, flood basalt; `last_eruption_my`). `PlanEruptions` turns that into a list of single eruptions
for the next 25 My, on the whole sphere, so a parent and its patch get the same volcanoes. The erosion lets them grow (erosion README, "Volcanoes").

- **Sites:** cells that erupted in the last 2.5 My, taken in a random but fixed order, each at a least distance from those before it.
- **Rounds:** a site erupts, rests, and erupts again up to 14 km away (35 km at hot spots). The sites are out of step, so at any time some cones are fresh and others are old.
- **All numbers are our choice** (`SiteRule`), after volcanoes on Earth:

| Source | Kind | Spacing | Active | Rest | Volume |
|---|---|---|---|---|---|
| Arc | stratovolcano | 65 km | 0.4 to 1.1 My | 0.2 to 1.6 My | 70 to 380 km3 |
| Hot spot, crust over 30 km | ash flow with a caldera, then a dome | 130 km | 0.06 My | 2 to 6 My | 400 to 1,800 km3 |
| Hot spot, thin crust | shield | 120 km | 0.8 to 1.8 My | 0.5 to 2 My | 4,000 to 25,000 km3 |
| Rift | small basalt cones | 45 km | 0.2 to 0.6 My | 0.4 to 1.6 My | 8 to 60 km3 |

- Old flood basalt has no eruption here: it is in the rock layers (`lip_km`). Lava is no longer in the basement either, because it lies on top.
- On the test planet 59 % of the active arc is under water (island arcs). At the coast the arc runs along the shore, so a quarter of its cones start in the sea.

## Lasting uplift (`KeepLastingUplift`)

The height change of a fixed cell is not the uplift of the crust in it. A mountain range that moves into a cell raises it by kilometres
in one frame and then stops. In the test area (frame 85) the cells with more than 0.8 mm/yr rose by 5.8 km in the last 5 My and rise by
0.5 km in the next 5 My. The erosion keeps one rate for 7.5 My, so it added 8.5 km that the planet never makes.

- The patch takes the smaller of the rates of the last and the next frame where both have one sign, and 0 elsewhere. It works on the
  cells of the planet, before the sampling.
- It is a stopgap. The clean answer is an uplift that follows the moving crust, and it needs the crust's velocity from the planet.
- The last frame of a run, and an old capture with no `elevation_file`, keep the rate of the last frame alone.

## Small terranes (`WeldSmallTerranes`, `--min-terrane-km2`)

A cell of the planet is about 25 km wide, and its terrane id is the vote of a few markers. So old collision belts are full of
pieces of one to three cells. Hot spots and arcs also give new crust its own id. Before the sampling, a piece with less than
6,500 km2 (10 cells at order 8) takes the id of the neighbour that it shares the longest border with. Islands keep theirs.

- The filter runs on the whole sphere, so every patch of one planet gets the same terranes.
- Two cells also belong to one piece when they touch at a corner, or when one cell lies between them. A strip one cell wide
  that runs along a cell diagonal has no shared edges at all: with edges only, it fell into single cells and was removed.
- Only `terrane_id` changes. A small volcano stays in `volc_km` and `rock_family`.

## Rims of closed basins (`RestoreBasinRims`)

The rim between a closed basin and the ocean can be one planet cell wide. The resampling smooths it: the trough of the test area
has a rim of 195 m on the planet, and in the patch its gate lay 346 m below the sea, so the sea ran in. Where an ocean cell and
a closed basin below the sea lie within two planet cells of each other, a ridge as high as the planet's rim goes along the middle
line between them. It is a quarter of a cell wide at the top and fades out over half a cell to each side. The height comes from
`depression_depth` (the lowest way out of the basin). Rivers may still cut through it during the erosion run.

## ContentCompiler Integration (`PatchKinds.hpp`)

`RegisterPatchKinds(cc::KindRegistry&)` registers content-addressed `cc::Kind` nodes (`planet.ConnectedOceanPatch`, `planet.ExtractContinuumPatch`) whose outputs are standard `cc::field::FieldSamples` (`CpuBytes`) artifacts, ready to compose in `cc::Executor` graphs.

## CLI (`PlanetPatchExtract`)

```powershell
PlanetPatchExtract.exe --run=<continuum_dir> --frame=85 --center=25.8,137.1 --size-km=640 --px=512 --margin=0.25 --inflow-context=2.5 --out=<patch_dir>
```

Writes uncompressed `.npy` files, `patch_meta.json`, and `strata_model.json` directly consumable by `PlanetErosionPatch`.
