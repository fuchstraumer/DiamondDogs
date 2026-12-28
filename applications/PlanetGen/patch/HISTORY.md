# PlanetGen Patch Extraction — Engineering History and Traps

Topic-indexed log of migrations, validation checks, and bug post-mortems for `planet_patch` and `PlanetPatchExtract`. Read the **Quick Index** first, then jump to specific `[P-...]` entries.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| P-PIPE-01 | Pipeline | Replaced | Replaced Python `e0_patch.py` + `patch_npz_to_dir.py` roundtrip with pure-CPU C++23 | `ExtractPatchPipeline` |
| P-MARK-01 | Cover | Replaced | Single-frame markers replaced multi-frame walk-back (fixed save-interval dependence & 70% intra-terrane variance) | `TerraneStrata.*`, `desert_my` |
| P-MARK-02 | Cracks | Replaced | `cold_strain` marker replaced frame walk-back that over-summed wear 27.6 km vs. 6.4 km | `RockCracks.*`, `cold_strain` |
| P-MARK-03 | Uplift | Replaced | `rock_uplift` marker replaced fixed-cell height diff that starved steady ranges and faked uplift on moving ranges | `UpliftMmYr`, `rock_uplift` |
| P-ROCK-01 | Cover | Fixed | Splitting `cover_fill_m.npy` and `cover_lava_m.npy` stopped 89% basalt cover at site `old` wearing like shale | `cover_fill_m.npy`, `cover_lava_m.npy` |
| P-ROCK-02 | Cover | Added | Fill of dry basins takes red beds as its own rock; re-kinding the whole cover would have renamed 0.7–3.5 km of shelf rock | `DryBasins`, `fill_stack_id.npy` |
| P-FOLD-01 | Folds | Fixed | Per-cell LIC replaced single terrane strike (30° median / 79° max error); 700 m wide-fold cap fixed 8 km rings | `FoldFields.*`, `FollowFolds` |
| P-WELD-01 | Terranes | Fixed | 8-connected + 1-cell-gap welding stopped 1-cell diagonal strips from vanishing | `WeldSmallTerranes` |
| P-RIM-01 | Basins | Fixed | `RestoreBasinRims` prevented gnomonic smoothing from dropping a 195 m basin gate to -346 m | `RestoreBasinRims`, `BasinRim.*` |
| P-VOLC-01 | Volcanoes | Measured | 59% of active arc on test planet is submarine; ~25% of coastal arc cones start in the sea | `VolcanoSites.*` |

---

## Pipeline and Marker Migrations

### [P-PIPE-01] C++23 Replacement of Python Patch Roundtrip (`Replaced`)
- **Symbols / Files:** `PatchTransforms.hpp`, `ExtractPatchPipeline`
- **History:** Replaced the Python `e0_patch.py` + `patch_npz_to_dir.py` pipeline between `PlanetContinuumSphere` and `PlanetErosionPatch` with stateless pure-CPU C++23 transforms and `ContentCompiler` kinds.

### [P-MARK-01] Single-Frame Shelf/Desert Markers vs. Multi-Frame Walk-Back (`Replaced` · 2026-12-24 / 2026-12-26)
- **Symbols / Files:** `TerraneStrata.*`, `warm_carbonate_km`, `cool_clastic_km`, `desert_my`
- **Problem:** Until 2026-12-26, `LoadContinuumFrame` walked every second saved frame back to time 0, so changing `--capture-every-my` changed the derived rock stacks. Additionally, terrane-mean shelf thickness hid 70% of the variance on the test planet (which lies inside terranes).
- **Validation (2026-12-24, old shelf rule):** Advecting every land cell back along crust velocity through all frames to deposit and erode shelf rock in true chronological order reproduced marker shelf time (`r = 0.96`) and `worn_km` (`r = 0.97`). Marker shelf thickness correlated `0.95` with the chronological truth (mean `0.58 km` vs. `0.53 km`). Subtracting `worn_km` again from marker shelf rock wrongly wiped out all shelf rock at the coastal test site where 46% of land actually retains cover.

### [P-MARK-02] `cold_strain` Marker vs. Frame Walk-Back (`Replaced` · 2026-12-25)
- **Symbols / Files:** `RockCracks.*`, `cold_strain`
- **Problem:** Walking each cell backward through saved frames to integrate cold strain lost track of moving material and summed `27.6 km` median wear where Lagrangian markers recorded `6.4 km` (o6, 425 My). Replaced by direct conversion of the `cold_strain` marker.

### [P-MARK-03] `rock_uplift` Marker vs. Eulerian Fixed-Cell Height Diff (`Replaced` · 2026-12-25)
- **Symbols / Files:** `UpliftMmYr`, `rock_uplift`
- **Problem:** Computing uplift as $\Delta z / \Delta t$ at a fixed cell measured only residual elevation change *after* continuum wear (starving steady-state ranges so erosion wore them down a second time) and misread horizontally advecting ranges as rapid uplift.
- **Evidence (o6 planet, 2 sites, 7.5 My erosion):** Mean land elevation held `1188 → 1243 m` and `1478 → 1458 m` with `rock_uplift`, vs. dropping to `1109 m` and `1332 m` under the old Eulerian diff.

---

## Lithology, Folds, Terranes, and Basins

### [P-ROCK-01] Separate Basin-Fill and Flood-Basalt Cover Maps (`Fixed` · 2026-12-24)
- **Symbols / Files:** `cover_fill_m.npy`, `cover_lava_m.npy`
- **Symptom:** At test site `old`, 89% of cover was flood basalt; treating all cover as the terrane's shale/sandstone stack eroded the range into a smooth plateau. Exporting separate fill and lava cover maps fixed it (and removed lava from basement stacks).

### [P-ROCK-02] Red Beds in Dry Basins (`Added` · 2026-12-27)
- **Symbols / Files:** `DryBasins`, `DesertBelt`, `fill_stack_id.npy`, `DryBasinsHoldRedBeds`
- **Rejected:** Giving the whole cover of a dry basin the red-bed kind. In the median, 0.7 to 3.5 km of shelf rock lies under the fill and would have changed its name too. The fill now has its own stack ID.
- **Trap (per-cell latitude):** Testing each cell against the desert belt changed the kind of fill halfway through a basin (Inland sea). `DryBasins` now decides once per basin, by most of its fill volume.

### [P-FOLD-01] Per-Cell LIC Fold Fields & 700 m Wide-Fold Cap (`Fixed` · 2026-12-23)
- **Symbols / Files:** `FoldFields.*`, `FollowFolds`, `layer_lift_m.npy`
- **Bug 1:** Using a single fold direction per terrane misoriented curved ranges by `30°` median (up to `79°` max), running ridges straight into the sea. Replaced by 60 km bidirectional LIC along local double-angle strike.
- **Bug 2:** Uncapped fold lift on broad wavelengths produced `8 km` high concentric layer rings in quiet terranes beside ranges. Capped wide-fold spread at `700 m`.

### [P-WELD-01] Diagonal 1-Cell Strip Survival in `WeldSmallTerranes` (`Fixed` · 2026-12-26)
- **Symbols / Files:** `TerraneWeld.*`, `WeldSmallTerranes`
- **Symptom:** A 1-cell-wide strip running diagonally across the mesh shares no 4-connected edges, so edge-only clustering shattered it into single-cell fragments and deleted it. Adding corner and 1-cell-gap connectivity preserved diagonal strips.

### [P-RIM-01] Resampling Breach of Narrow Closed-Basin Rims (`Fixed`)
- **Symbols / Files:** `BasinRim.*`, `RestoreBasinRims`
- **Symptom:** A 1-planet-cell-wide rim standing at `+195 m` on the continuum sphere smoothed to `-346 m` in the gnomonic patch, flooding an enclosed below-sea trough with ocean. `RestoreBasinRims` reconstructs the rim from `depression_depth`.

### [P-VOLC-01] Submarine Arc Fraction Observation (`Measured` · 2026-12-23)
- **Symbols / Files:** `VolcanoSites.*`, `eruptions.json`
- **Observation:** On the test planet, `59%` of active volcanic arc cells lie underwater (island arcs), and along coastal arcs roughly `25%` of cones initiate in the sea.
