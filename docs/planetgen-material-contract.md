# PlanetGen to Megascans: sim-to-material contract (v2, Opus, 2026-12-14)

This is the reply to the Megascans agent's contract draft ("Ideal Sim-to-Material Contract (Proto-Earth)"). It keeps
the draft's main rule: the sim gives geology and history, and the selector maps them to appearance. It changes
where each field comes from, at which scale, and when it is available. The architecture behind it is in
`docs/planetgen-architecture.md`.

## 1. Rules for every field

1. **Each field names its layer and its scale.** The layers are:
   - L0 province fields, order 7 to 8 (about 50 or 25 km per cell), global.
   - L1 landform fields, erosion patches (about 2 km per pixel, down to 250 m).
   - R render fields, which the selector computes from the final height at render scale.
   The selector reads each field at its native scale. It does not expect a 50 km field to be sharp at 1 m.
2. **Categories are weights, not enums.** One L0 cell holds more than one rock. `rock_family` and `exposed_cover`
   are weight vectors that sum to 1. The selector may take the top 2.
3. **Every field has a value from the first version.** A field that a later layer will compute starts as a
   documented constant or global knob (for example `aridity`). The selector code does not change when the real
   field arrives.
4. **Export:** one `*_frames.f32` file per field and one key in `raw_frames.json`, as the L0 exports do now. L1
   tiles use the tile format that erosion decides (erosion plan, section 6).

## 2. Province fields (L0, Neon)

| Field | Form | Source | Tier |
|---|---|---|---|
| `rock_family` | weights over `mafic_volcanic`, `felsic_volcanic`, `granitic`, `sandstone`, `shale_slate`, `limestone`, `metamorphic` | Provenance per cell: the event that made the crust (ridge, arc, LIP, hotspot, craton, collision). Sedimentary families come from L1 sediment, and limestone also needs a shallow-sea history. | 1 (igneous and metamorphic); 2 (sedimentary) |
| `resurface_age_my` | My | Time since the last event that made new surface rock (ridge, LIP, arc, burial by sediment). Gives "fresh" against "old". | 1 |
| `fold_strike` | unit tangent vector | Direction of maximum stretch of the accumulated deformation gradient F (architecture, LD1). | 2 |
| `fold_shortening` | ratio 0 to 1 (`lambda_min` of F) | Shortening of the belt. The mean dip of buckle folds is about `acos(lambda_min)`: 50% shortening gives about 60 degrees, 10% gives about 25 degrees. | 2 |
| `fold_wavelength_m` | m | Scaled from the layer thickness of the rock sequence. A design knob at first. | 2 |
| `strata_sequence` | index into a small table of layer stacks | Which rock families alternate in the layers, and their thicknesses and hardness. | 2 |
| `fe_oxide` | 0 to 1, global knob | Atmospheric chemistry. One value for a proto-Earth. | 1 (constant) |

## 3. Landform fields (L1, Opus and the author)

| Field | Form | Source | Tier |
|---|---|---|---|
| `exposed_cover` | weights over `bedrock`, `talus_scree`, `alluvium_gravel`, `mud_silt`, `evaporite_salt`; later `sand_dune`, `ash_tephra`, `ice_snow` | Erosion E3 (talus), sediment thickness (E1 onward), endorheic basins from `geo::ClassifyDrainage` plus aridity (salt). Dunes, ash and ice need climate or eruption events. | 1 (first five); 3 (rest) |
| `sediment_family` | weights, same set as `rock_family` | Provenance carried with the sediment through the flow routing. Scree and gravel take the colour of the upstream rock. | 2 |
| `transport_distance_km` | km along the flow path | From the source rock to the sample. Drives angularity (`jagged` to `rounded`) and grain size. A CPU pass on the drainage field first; then inside erosion. | 1 |
| `erosion_agent` | weights over `fresh_tectonic`, `fluvial`, `talus_gravity`, `coastal_wave`; later `aeolian`, `frost`, `glacial`, `karst` | Fluvial from stream power, talus from E3, coastal from the coastline and the drainage outlets. The rest needs climate. | 1 (first four); 3 (rest) |
| `wetness` | 0 to 1 | Drainage area, distance to the coast, pond depth. | 1 |
| `max_clast_m` | m | Heuristic from slope, stream power and distance to the nearest scarp. | 2 |

## 4. Render fields (R, the selector computes them)

- `slope_deg`, `curvature`, facing: from the final height. Free.
- **Stratum at the sample:** the selector evaluates the shared stratigraphy function `s(p)` at the 3D world
  position (architecture, LD4). It returns the layer index, so the material is the layer's `rock_family`. This gives
  outcrop-scale folds and bands on cliffs and canyon walls. They wrap around corners correctly, with no triplanar
  stretch. The function reads the L0 fold fields of section 2, so the folds follow the regional belt.
- **What s(p) returns** (built 2026-12-14; `modules/PlanetGeo/README.md`, "Stratigraphy"): the layer index, the
  depth below the datum, the depth distance to the nearest contact (for blends), the distance to the nearest fault
  plane, and the **bedding normal** `normalize(grad s)` (Megascans request, 2026-12-14): banded assets align to it,
  so bands follow folds and do not cut flat across anticlines.
- **The layer table** (`strata_sequence`): per layer, `thickness_m`, `rock_family`, erodibility, diffusivity,
  `talus_deg`, `scree_deg` and a colour. `talus_deg` is the stable slope of the rock in place (hard basalt near 58
  degrees, weak clastics near 28 degrees), capped at the bedding dip where beds dip toward the open face.
  `scree_deg` (default 35 degrees, range 30 to 38 degrees) is the angle of repose of loose debris from that rock.
  Key `scree_deg` to the source rock (`sediment_family`), not to the layer underneath where the debris lands; E0
  cannot apply it until E1 deposits talus into a separate sediment layer, while the selector and L2 talus use it
  now. The colour is the per-bed palette swap for `tint_ok` rocks. The
  selector picks `bedded_thin` against `bedded_thick` from `thickness_m`. The global oxidation stays `fe_oxide`. A band on a face is wider than the bed:
  `thickness_m / sqrt(1 - dot(bedding_normal, face_normal)^2)` (a face parallel to the beds shows one bed). Use
  the true thickness for the asset choice, the apparent width for texture scale.

## 5. Changes from the Megascans draft

1. `strata_dip_and_fold` (one per-sample record) becomes the regional fold fields of section 2 plus the shared
   stratigraphy function. Outcrop folds then come from the function, not from the sim grid.
2. Enums become weights (rule 2).
3. `erosion_age` becomes `resurface_age_my` (L0) plus the erosion state (L1). L0 has no single clock today.
4. `oxidation_tint` becomes the global `fe_oxide` plus `wetness`.
5. `scatter_scale_budget` keeps its meaning as `max_clast_m`. It is a heuristic in tier 2.

## 6. Tiers

- **Tier 1 (soon after erosion E1):** `rock_family` (igneous and metamorphic), `resurface_age_my`, `fe_oxide`,
  `exposed_cover` (first five), `transport_distance_km`, `erosion_agent` (first four), `wetness`, render fields.
- **Tier 2 (with erosion E3 and E4):** fold fields, `strata_sequence`, the stratigraphy function,
  `sediment_family`, sedimentary rock families, `max_clast_m`.
- **Tier 3 (after climate):** dunes, ash, ice, and the aeolian, frost, glacial and karst agents.

The draft's "sparse supply" families (tuff, felsic volcanics, gneiss and schist, quartzite, marble, evaporite) are
mostly tier 2 and 3 rocks. The selector's appearance fallback for them is right, and it also covers our gaps.
