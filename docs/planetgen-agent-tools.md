# PlanetGen Agent Tooling Plan

Shared tooling plan for Neon (`docs/planet-gen-agent.md`), Opus (`docs/planetgen-agent-opus.md`), and future simulation agents in DiamondDogs.
Written in STE-flavored English for fast, unambiguous parsing.

## 1. Goal

Agents work best on structured numbers and text, not compressed 2D thumbnails.
Today `PlanetLoomTools` exposes simulation knobs, PNG captures (modes `0..8`), and GPU pass timings.
It exposes no structured state summary, no per-stage event counters, and no raw buffer snapshot.

This gap hid two real `400 My` bugs in the `2026-11-26` captures:
- Volcanic hotspot islands converted into permanent continental dots near subduction trenches.
- One plate absorbed over half of all continents while rifting lagged behind collisions.

Visual inspection should serve art direction and look development.
Automated data checks should catch physics, topology, and conservation bugs first.

## 2. Pillar 1: Strip-able GPU Telemetry Passes

Insert optional telemetry passes between Loom pipeline stages.
Each pass writes to one small atomic counter buffer (about `64` `uint` words).
Disable these passes during normal runs, and remove them in Release builds with a compile flag.

Track three transition groups per step:

1. **Crust and provenance flips** (before and after `ApplyMantlePlumesCS` and `FrontDistanceAndUpliftCS`):
   - Count every `(old_continental, old_orogeny) -> (new_continental, new_orogeny)` change.
   - Flag any `ocean + OrogenyVolcanic -> continent` flip as an immediate failure.
2. **Tectonic event ledger** (`Collide`, `Rift`, `FillGaps`, `RemoveSubducted`):
   - Count triggered collisions, transferred terrane cells, ocean cells born, and ocean cells subducted.
   - Count rifts attempted, rifts completed, and each rejection cause: `no_free_slot`, `not_warm`, `too_small`, or `pick_failed`.
3. **Volume and relief budget** (`Uplift`, `Collide`, `Erosion`):
   - Sum uplift volume added, diffusion volume removed, and collapse volume removed in `km^3`.
   - Flag sustained net growth before plateaus saturate at `8..10 km`.

## 3. Pillar 2: Structured `AgentTools` Endpoints

Add two read-only endpoints to `PlanetToolHost` in `applications/PlanetGen/loom/PlanetLoomTools.hpp`:

1. **`planet.telemetry`** (JSON report, about `200` tokens per `400 My` run):
   - Return current step counters, per-plate cell counts, crust totals, and relief quantiles.
   - Evaluate hard `PASS / WARN / FAIL` gates directly in the report.
2. **`planet.dump_state`** (binary snapshot of the native 1D HEALPix sphere):
   - Export `N = 12 * 4^order` cells in native HEALPix order without 2D map projection.
   - Store compact per-cell fields: `owner_plate (u8)`, `flags (u8)`, `orogeny_type (u8)`, `elevation_km (f16)`, `relief_km (f16)`, and `age_my (f16)`.
   - Footprint is about `1.5 MB` at `order = 7` and `6.0 MB` at `order = 8`.
   - Every HEALPix cell has equal area (`4 * pi / N` steradians), so offline Python scripts need no latitude weights or seam hacks.

## 4. Pillar 3: Data-Science Checks on Native HEALPix State

Run offline Python (`numpy` and `scipy`) analyses on `planet.dump_state` snapshots at `0, 50, 100, 200, 400 My`.

### Plate Ecology
- Compute Herfindahl-Hirschman Index `HHI = sum((A_i / A_total)^2)` and effective plate count `N_eff = 1 / HHI`.
- Compute `largest_plate_share`, `active_plates`, `free_rift_slots`, and `tiny_plates_under_1pct`.
- Earth reference: `largest_plate_share ~ 0.20`, `N_eff ~ 8..10`.
- Default gates: `WARN` if `largest_plate_share > 0.35`, `N_eff < 5.0`, or `rifts_blocked_no_free_slot > 0`.

### Graph Topology and Confetti Detection
- Run connected-component labeling directly on the native HEALPix 4-neighbor graph.
- Count `continental_components_le4_cells` to measure micro-terrane confetti as an exact integer.
- Count 1-cell oceanic holes surrounded by continent (via local Euler characteristic) to detect terrane-transfer pinholes.
- Compute perimeter-to-area compactness `4 * pi * A / P^2` from mismatched neighbor edges to detect serrated boundaries and ribbon continents.

### Spatial Frequency Audit
- Compute the spherical angular power spectrum `C_l` (or equal-area pair-correlation bins) on elevation and plate boundaries.
- Healthy topography follows a red-noise slope (`C_l ~ l^-2` to `l^-3`).
- A flat high-`l` floor signals aliasing, stair-stepping, or confetti.
- A steep high-`l` drop signals over-diffusion.
- An anomalous `l = 1, 2` spike signals hemispheric supercontinent or polar dome pileup.

### Hypsometry and Seafloor Age
- Compute the 1D Wasserstein distance between simulated equal-area elevation and Earth ETOPO1 hypsometry.
- Report abyssal ocean mode, continental lowland mode, `land_below_0_5km_frac`, `relief_p95_km`, and `relief_p99_km`.
- Report `ocean_age_mean_my` (Earth reference `~60..65 My`) and `young_ridge_frac_under_5my`.
- Default gates: `FAIL` if `young_ridge_frac_under_5my == 0` (broken seafloor spreading) or `relief_p99_km > 7.5` (`WARN > 6.5`).

## 5. Pillar 4: Multi-Projection `RenderMapCS`

Add a `Projection` enum to `RenderMapConstants` on the existing `RenderMapCS` entrypoint.
Do not duplicate shader modules.

Supported projections:
- `0 = Equirectangular` (legacy default for existing captures and UV tools).
- `1 = EqualEarth` or `Mollweide` (distortion-free global area view).
- `2 = Orthographic` (globe view centered on `(ViewLon, ViewLat)`).
- `3 = PolarNorth` and `4 = PolarSouth` (azimuthal polar inspection without horizontal stretch).
- Keep region crop parameters so tools can capture any zoomed patch in any projection.

Equirectangular stretch at `|lat| > 80 deg` tricked reviewers into diagnosing fake horizontal shearing.
Equal-area and polar projections remove that illusion for both humans and vision models.

## 6. Pillar 5: Unified `0 -> 400 My` Regression Suite

Unify all probe scripts under `applications/PlanetGen/scripts/`:
- Merge Neon's `planet_diagnostics.py` and `planet_probe.py` with Opus's scratchpad `series_probe.py` and `hypsometry.py`.
- Provide one entry script that steps `0 -> 400 My`, prints the `PASS / WARN / FAIL` invariant table, and saves equal-area contact sheets.
- Require both agents to run this suite before claiming a simulation change is healthy.

## 7. Scaling Across Future Layers and DiamondDogs

Adopt the same contract across future PlanetGen layers and other DiamondDogs simulations (`OceanFft`, `Megascans`):
- Optional Loom telemetry passes + `sim.telemetry` + `sim.dump_state` + invariant-first regression script.

| Upcoming Layer | Native Invariants to Add |
|---|---|
| Crust thickness and Airy isostasy | Crustal volume conservation (`sum(T)` delta), hydrostatic residual, `land_below_0_5km_frac`. |
| Stream-power erosion and flow routing | Hack's law (`L ~ A^0.55..0.60`), Flint's law (`S ~ A^-0.45`), endorheic pit share, sediment mass balance. |
| Climate and hydrology | Top-of-atmosphere radiative balance, global `P - E` vs. river runoff closure, Hadley/Ferrel zonal wind reversals. |
| Biomes and vegetation | Whittaker temperature-precipitation occupancy, latitudinal biomass gradient. |
| Lithology (`labels-agent`) | Protolith-vs-tectonic confusion matrix (flag basalt in old cratons or high-grade metamorphics on young ocean floor). |

## 8. Queued Simulation Fixes (Post-Pause)

Apply these fixes once the backend and Loom work clears:

1. **Volcanic-to-continental accretion leak** (`FrontPoints.slang:693-714`, `Uplift.slang:151-172`):
   - `OrogenyVolcanic` gets overwritten by `OrogenyIslandArc` whenever a hotspot island drifts within `IslandArcReachKm` of a trench (`rate > 0.002 km/My`).
   - The accretion guard 13 lines later then sees `!= OrogenyVolcanic` with `4..7 km` of plume relief and converts the entire chain into permanent continental crust.
   - Fix: capture `wasVolcanic` before updating `OrogenyType` and block subduction accretion on volcanic cells.
2. **Super-plate consolidation** (`Rift.slang`, `Collide.slang`):
   - Retire tiny oceanic-only plates (`< 0.2%` of sphere) so zombie slivers do not starve `DecideRiftCS` of free plate slots.
   - Accelerate rift incubation and reduce wait time above supercontinent area thresholds.
   - Reject extreme lopsided rift cuts (`< 15%` smaller side) so rifts bisect super-plates cleanly.
3. **Terrane-transfer confetti and pinholes** (`Collide.slang`):
   - Run a localized 1-pass cleanup on newly transferred terrane cells only (fill 1-cell interior holes, drop isolated 1..2 cell fragments).
   - Never apply a global per-step majority filter.

## 9. Opus's notes on this plan (2026-11-27)

The plan's main point is right: physics, topology and conservation bugs need numbers, and images are for art
direction. Both 400 My bugs were in Opus's 2026-11-26 captures and Opus did not see them.

1. **The dump is worth more than the counters.** A counter answers one question and needs a shader change for the
   next; a snapshot answers questions nobody has asked yet. Both bugs in section 1 show up from snapshots alone. Keep
   counters for what a snapshot cannot see: events inside one step (rift rejections, collisions triggered, cells
   removed). Two dumps one step apart replace the "before and after" flip counters.
2. **Gates need a history.** A threshold from one run is a guess. When a gate fires, write the cause and the run
   into the board, and adjust the threshold only with a reason.
3. **Section 4 corrections.** `healpy` has no Windows wheels; the script's own `C_l` up to l = 32 works. The ETOPO1
   curve in the script is a 1001-point fit; say so in its comment, because the Wasserstein number is only as good as
   that curve.
4. **New invariants found on 2026-11-27** (board threads T2 and T3): seafloor age must be smooth inside a plate
   (`age_jump_pair_frac`), and island-arc relief must stay near trenches (`ocean_arc_relief_frac`). Add one for
   every bug we find: the suite should grow from real failures, not from a list written in advance.
5. **Section 7 is the place where this plan spirals outward.** Climate and biome invariants as a table cost nothing;
   build none of them before the layers exist.
6. **Section 8, order:** measure each fix before and after with the regression table. Fix 1 (volcanic leak) is done.
   For fix 2, the data says the cause: `rifts_blocked_no_free_slot` = 194 by 400 My, with 11 plates under 1 % and a
   largest plate of only 19.8 %. So the slivers starve the rifts; faster incubation would not help. Retiring a plate
   is a new kernel (its cells must go to neighbours): design it on the board first.
