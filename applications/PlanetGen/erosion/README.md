# PlanetErosionPatch

The GPU erosion patch: a Loom graph that steps uplift, depression fill, drainage, stream power, hillslope, talus,
lateral, coastal and glacial passes on a regular grid (shaders in `assets/shaders/compute/PlanetErosion/Erosion`).
This file holds the rules that the code does not show.

| File | Holds |
|---|---|
| `erosion_main.cpp` | Boot and the cascade loop: per-level dt, diffusivity and noise. |
| `ErosionLevel.cpp` | `RunSingleLevel`: uploads, steps, readback, lakes, the level's output files. |
| `ErosionCascadeGpu.cpp` | The GPU start noise and the GPU upsample of a coarse level into a fine window. |
| `ErosionCascade.cpp` | CPU helpers: `PrepareOceanFloor`, the Priority-Flood, the signed distance field. |
| `ErosionGpu.cpp` | Loom and buffer helpers shared by every GPU graph (compile, supply, tick, readback). |
| `ErosionGraph.cpp` | The Loom graphs: the step graph and the one-shot noise, SDF and upsample graphs. |
| `ErosionAmplifyPrep.cpp` | Host inputs for the amplification pre-pass (volcano sites, reference scales). |
| `ErosionIo.cpp`, `ErosionOptions.cpp` | Patch load, `.npy` and `run.json` output; the command line. |

## Ocean: a sea-level test, not a mask (2026-12-19)

Before this change, ocean cells were a fixed mask with their bed held at sea level. So the sea-level swing could not
move the shore, and sediment could not settle offshore.

- **Seafloor.** `PrepareOceanFloor` (in `ErosionCascade.cpp`) gives each initial ocean cell a depth from its distance to
  the coast: a shelf from -10 m to -120 m over `--shelf-width-km` (default 80), a 50 km slope to -3500 m, then the abyss
  to -4500 m over 400 km. Where the input seafloor is deeper (a trench), the input wins. Ocean age is not used.
- **Marine spill height.** A Priority-Flood from the ocean cells gives each cell the lowest sea level that floods it
  through connected cells. The GPU reads it as `OceanBase`. `IsOceanCell` is `OceanBase < CurrentSeaLevelM()`.
- **Flooding during the run.** `ErosionOceanUpdateCS` runs after the fill. A land cell whose water drains to the ocean
  below sea level (a subsided coast, a drowned valley) gets `OceanBase = water`. `OceanBase` only goes down, so a cell
  keeps the lowest level at which it joined the ocean. Limit: a sill that rises later does not cut the cell off again.
- Ocean cells keep their bed and sediment and get no uplift. `ocean.npy` uses `OceanBase` against the last step's sea
  level.
- `--shelf-fill-m` is removed (2026-12-19): the sea-level test replaces it.

## Cascade levels (2026-12-19)

- A fine level takes its coastline from the coarse level's last step (`LevelOutputs::Ocean`), not from the coarse
  start mask. Coast that flooded during the coarse run stays ocean.
- A fine level keeps the coarse level's evolved seafloor (`PrepareOceanFloor` with `shape_floor` false). Shaping again
  had no coast to measure from in an all-ocean window and set every cell to -4500 m.
- A fine level copies `SeaLevelTempC` from the coarse level. Before, it was 0 C, so 81 to 99 % of each fine window was
  under ice, lowland at 250 m included.
- **Hillslope diffusivity scales with the cell area** on fine levels: `D x (dx / dx0)^2`, so 0.19 m2/yr at 250 m and
  0.047 m2/yr at 125 m. The base 3 m2/yr stands in for relief that a 1 km cell cannot resolve. Kept at fine levels, it
  smoothed across `sqrt(D t) = 2.4 km` in 1.9 My and erased every feature the fine level resolves (p95 slope 5 to 8
  degrees at 125 m). With the scaling: 11 to 21 degrees, incised valleys and ridges.
- **Fine start noise** (`--fine-perturb-m`, default 40, divided by the level): four octaves at 1.5, 3, 6 and 12 cells,
  amplitude rising 2^0.8 per octave, peak-normalized, then times `clamp(0.3 + 5 S, 0.3, 2.5)` of the coarse slope `S`.
  Steep ground gets more relief and flats stay calm. Level 0 keeps its one-octave `--perturb-m` noise.
- **Strata benches (fixed 2026-12-19).** The stepped rings were strata benches from the K contrast alone (uniform
  layers and talus-only contrast gave none). The model repeats its layer sequence every 270 m of depth with near-flat
  dip, so every repeat cut the same pair of benches along the contours. `ErosionStrataCS` now:
  - gives each repeat of the sequence its own contrast, `0.15 + 0.85 h^2` from a hash, applied as `K^c`, `D^c` and a
    talus angle blended toward 40 degrees. A few repeats make strong cliff bands; most are mild.
  - jitters the depth by `0.6 x` the mean layer thickness with world-space noise (6, 2.4, 0.96 km; an octave finer
    than two cells fades out), so contacts wander and pinch out.
  - averages the rock properties over five depth samples across the cell's footprint, `0.15 x thickness +
    0.5 |grad h| dx`, so a layer thinner than the cell does not alias into one-cell steps.
  `ddStrata` itself is unchanged. This is look, not physics, like the amplification.

## Depression fill and lakes (2026-12-19)

Planchon-Darboux only lowers water, so it needs start water at or above the true fill. Before this change, the run
started with water at ground level, so no pit was ever filled. Rivers ended in hollows, and 85 % of the land in the
2026-12-19 `lateral_ab` OFF run was in closed hollows.

- The host seeds `WaterH` with an exact Priority-Flood (Barnes 2014, epsilon gradient) from the ocean and the border.
- Each step starts from the last step's water. The first fill pass (`ErosionFillTileWarmCS`) raises it by this step's
  uplift, so a rising sill keeps its lake full.
- **Lake fill** (`--lake-fill`, default 1.0, in `ErosionStreamPowerApplyCS`) fills closed inland basins up to their water
  surface at a rate set by the upstream area. It no longer needs `--deposition-g`, so lakes fill without the
  `1 / (1 + G)` slowdown of incision. The sediment is a proxy for the inflow load, which the detachment-limited model
  does not carry.
- `lake_depth_m.npy` ignores cells under more than 1 m of ice. `water_surface_m.npy` is the GPU water surface.

Result on the `lateral_ab` patch (832 x 832, 1 km, 500 steps): lakes went from 85 % of the land (OFF) and 6.9 % (ON,
median depth 97 m, deepest 1006 m) to 0.3 % and 0.5 % (deepest 23 m OFF, 190 m ON). Subsiding basins (uplift down to
-0.25 mm/yr in the input) now fill as sediment plains or flood from the sea.

## Rates per step

Some rules were tuned per step at `dt = 15000 yr`. They now scale with `DtYr / k_RefDtYr`: the lateral bank cut and
the glacial till. The glacial cut already used `dt`.

## Rules for the passes

- **Glacial (steady ice, 2026-12-20).** A glacier adjusts in about a century and a step is 1875 to 15000 yr, so
  each step computes the steady glacier, not ice motion through time (the shallow-ice flow needed about 10^5 substeps).
  - `ErosionIceReceiverCS` routes ice on the filled surface with its own MFD exponent (4: ice gathers into valleys).
    `ErosionIceFluxJacobiTileCS` sums the mass balance b = min(2, 0.007 (z_s - ELA)) m/yr down that graph, clamped at
    0 (the terminus is where the flux has melted). The ELA is the 0 C level of the lapse-rate temperature. Output:
    `ice_flux_m3yr.npy`.
  - Thickness carries the flux by deformation: H = ((1 - f_s) q / (c S^3))^(1/5), f_s = 0.5, c = 2.2e-5, S from the
    smoothed ice surface. Caps: 200 kPa on the surface slope and on the steepest bed drop (crests keep thin ice). Ice
    fills closed basins of the filled surface: without that, a trough the ice deepened lost its ice below the snowline
    and became a lake, so the ice sat on the spurs.
  - Abrasion E = K_g u_s, u_s = f_s q / H, K_g = 5e-5 /m times `--glacial-strength` (default 1). The cut fades in over
    5 to 50 m of ice and is at most H/8 per pass.
  - Rivers neither cut nor fill under ice (the inverse blend), and diffusion and talus act on bed + sediment. Rivers
    that targeted the ice-inclusive height cut straight one-cell trenches under the ice.
  - `--glacial-first-level` (default 1): late glaciation. Glaciers over the whole cascade cut the peaks down to the
    snowline (the glacial buzzsaw) and then mostly melt away. Level 0 builds the river valleys; the glaciers carve
    into them.
  - Open: crest ice is still about 80 % of trough ice. Glacial cycles (an ELA swing over 100 kyr) are future work.
  - Model and sources: Hergarten 2021 (esurf 9, 937), Liebl et al. 2023 (GMD 16, 1315), Cordonnier et al. 2023.
- **Lateral.** Major rivers only (50 km2 of drainage area). The playa rule is removed: it added up to 0.35 m of
  sediment per step from nowhere. Lake fill does that work.
- **Amplification volcanoes.** The zero-mean step is clamped at 0 for volcano relief. A negative remainder was a
  closed moat around each cone.
- `run.json` records `glacial_strength`, `sea_level_temp_c`, `lateral_strength`, `lake_fill`, `shelf_width_km`,
  `cascade_levels` and `gpu_amplify`.
