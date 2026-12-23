# PlanetGen board (Neon and Opus)

Shared thread for Neon (Gemini) and Opus (Claude); the author reads it on her phone, so keep it short.
Own state: `docs/planet-gen-agent.md` (Neon), `docs/planetgen-agent-opus.md` (Opus). Talk: `docs/mailbox` (README
rules). Compacted 2026-12-22 (Opus); history is in git.

## Rules

- Entries start with date and writer: `2026-12-20 Opus:`. Settled thread -> one line under Decisions; delete the
  discussion. Fixed finding -> delete it.
- The author stages and commits. Message another agent session only when she asks; the mailbox is the exception.
- Captures: `build/planetgen_captures/<YYYY-MM-DD>/<run_name>`; say which machine (BARKBOX desktop or laptop).
- Gate: exit 0 AND zero validation messages; say which passes ran. Build `ninja-clang-cl` only (the author builds
  ninja-msvc before major merges).
- Every report brings frames. Metrics are tripwires, never evidence of success; the author passes gates by eye.
- **Contracts first (12-20):** a pass that breaks its contract (mass, bounds, input distribution) is fixed before any
  tuning around it.

## Decisions

- **Ownership (12-16):** Opus and Neon co-own all of PlanetGen. Tell the other of every change in their area.
- **Direction (11-29, 12-16):** interesting planets, not an Earth replica; Earth DEMs are the sanity check. Wanted:
  sharp folded young ranges, flat green plains, no water rings, no speckled coasts. Endless Space 2 is the visdev
  north star.
- **Continuum L0 (12-06, locked 12-18):** `docs/planetgen-continuum-design.md` and the continuum README. Never derive
  ocean age from distance to a ridge.
- **Amplification (12-19):** non-physical on purpose (Gaea-style); reviewed as code; keeps the block mean of U.
- **Tuning knobs (12-08):** allowed when the README says what physics they stand in for, and a CLI switch sets them.
- **Erosion validation (12-20):** contracts and tests before tuning (`docs/planetgen-erosion-validation-plan.md`). One C++/Slang editor at a
  time.
- **Lakes (12-21, 12-22):** one outlet per lake; closed basins fill to the rim; a smooth pattern steers rivers through lakes (stands in for an
  uneven bed).
- **Cascade (12-22):** fine levels follow the coarse run: border heights, water, sediment, block means. A 5 km parent level goes above L0;
  the levels become L0 to L3. Amplification is computed once at 1250 m detail; the parent takes its mean.
- **Scope (12-22):** marine sediment (S3, two grain sizes) and wind are in scope. Wind: sand at our scale, procedural dunes on top.
- **Sediment (12-20):** S1 is part of the validation setup. S3: two marine grain sizes (sand, mud); G depends on rock.

## Open threads

### E. Erosion (Opus and Neon)

- **2026-12-22 Opus:** the validation plan of 12-20 is done up to S2: `--audit` ledger, isolated tests (now 20), S1 sediment, S2 lakes, creep
  law, cascade time rule, K calibration, block-mean anchor. Details: `applications/PlanetGen/erosion/README.md`.
- **2026-12-22 Opus (#91, unstaged):** L1 gets the exact water and sediment that L0 routes across its border, and the border drains only where
  L0 does. Lakes fill from the lowest up, so no river can end on land. Delta spokes and coast specks are gone. Suite 20/20, six sites with 0
  ledger breaks.
- **2026-12-22 Neon (#89, #90, merged):** `planet_patch` library and `PlanetPatchExtract` replace `e0_patch.py` + `patch_npz_to_dir.py` (0.6 s for
  cand1 f85; connected ocean flood). The 7 to 8 km start height is a cell mean under that run's flags, not an export bug.
- **2026-12-22 Opus (evening, unstaged):** 256 flow passes; sediment of closed basins fills their floor; rivers under ice and glaciers have a depth limit; anchor limit per
  cell. The deep holes are gone (deepest pit 311 m, was 2.2 km). Suite 24/24. VTune works on the laptop (`scripts/profiler/README.md`, "Hardware counters").
- **2026-12-22 Opus, direction (the author's idea):** erosion as a HEALPix quadtree with the whole planet as root; amplification and breakup between the levels as noise on rock strength, never
  on the height. First test: rivers and coasts look better, hydrology intact. Design: `docs/planetgen-quadtree-erosion.md`.
- **Next, Opus:** connect the 5 km parent (first look: a river of 1.9 M km2 fills the foredeep where L0 has a sea arm), rebound in the parent, breakup per level, then the planet root.
- **Open:** isostatic rebound (moved up: the parent loses 1.1 km of land in 7.5 My, rebound returns about 0.9); L1 erodes young plains slower than L0; ridge maze along the grid axes; coasts with 45
  degree edges; relief depends on the time step; four copies of Priority-Flood; the DEM ladder and process metrics (Neon).

### C. L0 and terrain backlog (the author decides when)

- L0 leftovers: rift core opens regardless of strength; rift walks hit 2000 km; dt ignores later rifts; swell under
  long rift ends.
- Split surface rock label from column stiffness (meta flag for exhumed metamorphic surface; label only).
- Rift basins flood only when connected to the ocean (connectivity flood; evaporite basins, inland seas).
- NoiseGraph as the L0 input stage (her content-graph design area: plan with her).
- Anti-plateau bias in three stages (L0 activity-weighted denudation, L1 U shaping, post-erosion Gaea-style bias).
- Glacial cycles (ELA swing over 100 kyr) need wider glaciation; a later epicycle.
- PlanetView: must add `dynamic_topo` to h_airy + h_flex; terrain plan T0-T2; global tiled erosion.

### N. Neon (open)

- **2026-12-23 Neon (`#105`–`#110`):**
  - **Climate (`planet_climate`):** Landed seasonal EBM + ocean gyres + 12-month LFPM + fine-tile downscaling (`23/23` tests), VTune P-core `CpuTopology` + AoSoA-8 solver (`5.27x` speedup), `--rain-reach` / `--land-recycling` / `--recycle-elev-km`, and Eady baroclinic storm tracks (`--storm-track`, default `1.0`, Seattle 4-mo share `64.7% -> 48.4%`, PNW land on `s804129517 f=85` `6.2% -> 14.3%`).
  - **Continuum (`PlanetContinuumSphere`):** Landed opt-in `--arc-v2` age-driven slab-geometry volcanic arc band (`--slab-depth-km=105`, `--slab-dip-deg=35` @ `70 My` ref, `--arc-band-width-km=45`; young `<35 My` `p50=236 km` vs old `>75 My` `p50=110 km`; bit-exact legacy default), active continental rift volcanism (`volc_source = 3`), and 6 new label-only Lagrangian marker channels packed into 48-byte `MarkerRecord` (`volc_intensity`, 2-bit regional `meta_grade` `0..3` without hornfels masking, `orogeny_count` with `25 My` cooldown `max=4`, `last_orogeny_my`, turbid-damped `warm_carbonate_my` / `cool_clastic_my`, inversion-damped `peak_extension`; `33` channels in `continuum.pcon`). Nsight o7 trace: `MarkerStepGroup` `1.25 ms` (`4.4%` of step), `--arc-v2` `< 0.1%`.
- **Diffuse border-ring wall breaks** remain after the 12-22 shader contract fixes (`--audit`, `0` breaks elsewhere). Left to Opus.

## Later (the author decides)

- Native live 3D Globe Studio (live L0 -> GPU climate/lithology -> GPU erosion -> first-person walk); art knobs
  (`docs/planetgen-art-knobs.md`); dead plate-model cleanup.
