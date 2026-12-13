# PlanetGen design notes (D1, D2)

Moved from `planetgen-board.md` on 2026-12-01, unchanged. D1 is the adopted direction; D2 is the author's landform
backlog, in her words where possible. Read with the board's roadmap. Edit here; the board only points here.

### D1. Direction: scale layers, history fields, legible knobs (owner: author; status: adopted; slice v1/v2 done)

2026-11-29 Opus (author agreed):
- **Why.** The local papers get their look from layers that we do not have yet, not from accuracy:
  - Cortial 2019 runs tectonics at 35-102 km (we run 51 / 25 / 13 km at order 7 / 8 / 9). Its detail comes from
    recorded history (orogeny type and age, fold direction, ocean age, ridge direction) that steers an amplification
    stage from 35 km to 90 m (oriented Gabor noise, SRTM exemplars aligned to the folds).
  - Cordonnier 2018 is 100 km on 1024^2 (~100 m). Its look comes from a strata stack with alternating erodibility and
    talus angle, folds orthogonal to compression, and stream power erosion through them.
- **Two kinds of correctness.**
  - Invariants: mass conservation, no runaway, determinism, no race divergence. Keep these strict and gated.
  - Earth fidelity: reference parity, Earth constants, recipe statistics. It proved the PlanetLab port. It is not the
    design target now.
  - New test for a change: does it make a feature that a viewer can see and name, and can a user push it away from
    Earth (soft-sediment worlds, no-water worlds, slow plates)?
- **Scale layers.** Each layer is uniform inside itself. Do not mix cell sizes inside one solver: the seams break
  conservation and make artifacts (the diamond sawtooth).
  - **L0 tectonics** (order 7-8, global). New job: record history fields for the layers below (compression direction,
    orogeny age and type, a strata or lithology stack, crust age, hotspot tracks, later `T`).
  - **L1 regional geomorphology** (order 10-11+, sparse tiles on land and shelf only, active only where uplift is).
    Uplift from L0, stream power with strata erodibility (Cordonnier 2016/2018, Perne 2017, Yuan 2019), talus.
    HEALPix NESTED: one order-k cell is a contiguous range of 4^m cells at order k+m, so a child tile takes its
    boundary conditions from the parent field. **The T12 tile allocator is the L1 substrate.**
  - **L2 amplification on view** (Schott 2024, Cortial 2020 hyper-amplification).
- **Consequences to check, not decided:** global order 9 erosion may be the wrong place to pay (the sub-step cost
  says so). Island-chain aliasing may be better solved by recorded features (a hotspot track as an attribute,
  islands placed by L1/L2) than by order 9 everywhere. Hypothesis only; not measured.
- **Next: the visual slice** (offline prototype, `applications/PlanetGen/scripts/`): one `.pghp` region with an
  active orogen, resampled to a 1024^2 patch, a synthetic strata stack, stream power + talus, hillshade PNG beside
  the plain bicubic patch. It tells us whether the gap is L1/L2 before we plan L0's history fields.
- T12, T11, T4 and `T` stay in the roadmap. Nothing so far is wasted: L0 is the base that every layer stands on.

2026-11-29 Opus: **Slice v1** (`scripts/planet_slice.py`, Python 3.13 + `fastscapelib` 0.3.0, GPL-3.0, offline only).
Input `order9_400my_frames/state_0137.pghp`, 1000 km at 1024^2 (~1 km/px), 3 My, ~2.5 min CPU per patch. Output in
`build/planetgen_captures/slices/run3_*`.
- **Island (14.5N 1.65E, hotspot):** a clear gain. Radial valleys and divides on a 5 km volcano; the coarse field is
  a smooth dome. Flaw: D8 routing combs the flanks into straight parallel lines (try `MultiFlowRouter`).
- **Orogen (1.5S 90.5E, the largest Andean + Himalayan land in the dump):** no gain, and this is an L0 finding. The
  coarse field there is a ~1000 km wide plateau at 1.2-1.8 km with no belt shape. The highest Andean or Himalayan cell
  in the whole dump is ~1.8 km (Cortial's `z_c` is 10 km). L1 cannot invent a range that L0 does not place. It ties to
  the deferred C1/C2 orogen shaping and to `T`. Slice v0 (uplift proportional to the target) made a 4 km plateau of
  regular stripes; uplift that relaxes toward the target (`--relax-my`) fixed the runaway.
- Strata on flat land show as contour bands, not folds: the strata datum is flat where there is no compression.
- `fastscapelib` has a `HealpixGrid`. L1 could run on HEALPix tiles directly, with no projection. Its GPL-3.0 license
  is fine for offline study, not for code we ship.
- **Slice v2** (`run4_island`, `run4_island_500`): `MultiFlowRouter(1.1)` after the sink resolver, multi-scale start
  noise, `--kd=1.5` m^2/yr, `K=4e-6`. The combing and the "diced" look are gone; the 500 km view reads as a real
  volcanic island. MFD needs a sloped sea (a flat sea gave NaN flow weights).

### D2. Landform backlog from the 2026-11-29 design talk (owner: author + Opus; status: ideas, nothing built)

2026-11-29 Opus, written at the author's request so that her ideas survive. Neon: read this with D1 and M1.

**The author's framing, in her words where possible.**
- PlanetGen is "a toolbox that generates interesting planets that beg for more exploration", not an Earth replica.
  Conservation matters "so that the sim doesn't enter some kind of total runaway condition", but "we keep maybe
  overfitting to earth", and "all of us ... [got] in the weeds of data science and accuracy without asking ... what
  purpose does that accuracy actually *serve*?" Earth stays a sanity check, not a target (she agreed after M1's Earth
  baseline: a hyper-active 64-plate atoll world should still score as ordered).
- **Her reference landscapes:** the Marlborough Sounds ("this insanely stark divide of fractal mountainscapes ... one of
  my ideal terrain forms"), New Zealand's Southern Alps, the Cascades, and Washington state as a whole (Siletzia, the
  channeled scablands, flood basalts, the Olympic Peninsula, volcanoes). Atolls and tropical islands are "cool" but
  secondary.
- **Her strait world** (an earlier run, not reproducible): two plates colliding at their lower edge, a `( )`-shaped
  inland sea about half the planet's height long with an entrance at the top, a `> <` strait near its middle, and a
  hotspot making one big and one small island almost exactly across the strait. "Such an interesting setting ... once
  you add climate to that, and erosion ... wow." This is the kind of place D1 is for.
- **Long term (hers):** move the pipeline into the content compiler as a graph, borrowing from Gaea: the plates model as
  a source node, presets as editable subgraphs. Freeze the sim into a fixed graph once it is "done". Agents already
  write graphs as JSON; she needs a node-graph editor (EditorUi). Until then the sim stays in the PlanetGen app.
- **Her "aha" on metrics:** "Fingers is useless. Weird buzzy nasty ocean floor is what I see" -> M1. Then: coherence
  is "onto something ... [Earth's] stripes are consistently directional on earth, whereas many of ours fold back on
  themselves" -> defect alignment (M1), which separates Earth (0.76) from the sim (0.62, random) at every age.
- Her calibration method: she labels frames; a metric is trusted when it orders them as her eye does.

**The backlog, in the order Opus recommends** (L0/L1/L2 as in D1):
1. **Accretion instead of deletion at subduction fronts** (her observation: subduction "deletes too heavily ... much
   less folding or squishing than I'd expect"; the 14.5N hotspot island vanishes within a few frames). Today a
   downgoing cell at the front is killed and its relief is lost; the overriding uplift comes from a distance profile,
   not from the lost crust. Earth: seamounts partly subduct and get sheared off; plateaus and island chains jam the
   trench and accrete as terranes (Siletzia, ~50 Ma, now western Oregon and Washington; the Olympics are its
   accretionary wedge); the overriding plate shortens and thickens. Proposal: with crust thickness `T`, crust above a
   buoyancy threshold transfers to the overriding plate (like `CopyCrust` in collisions), or at least its volume adds
   to `T` there; the trench may jump outboard. This also makes subduction volume-conserving. Time step note: 2.5 My
   per frame at 50 km/My is ~10 order-9 cells, so an island can cross the front in one step; accretion fixes the "pop".
2. **Strain history field** (with 1): accumulated convergence and its direction per cell near fronts. L0 turns it into
   thickening; L1 turns it into folds, strata dip and fault grain. "Give and squish" without plastic plates.
3. **Orogen shape in L0** (slice v1): the largest Andean + Himalayan land in `order9_400my_frames` frame 137 is a
   ~1000 km plateau at 1.2-1.8 km with no belt; the highest such cell in the dump is ~1.8 km. L1 cannot invent a range.
   Needs `T`, C1/C2 orogen shaping, and the compression direction from 2.
4. **Strata and folds in L1** (the Southland Syncline, south end of the South Island): a folded Triassic-Jurassic
   stack eroded flat; hard layers stand as parallel strike ridges (hogbacks), soft layers become valleys (Gore -
   Mataura - Catlins, and the Hokonui Hills). Same recipe as Cordonnier 2018 and the Appalachian Valley and Ridge.
   The slice's strata showed contour bands on flat land because nothing tilted them: needs fold shape and dip from 2.
5. **Rias by drowning** (the Marlborough Sounds): a dendritic river network carved by erosion, then flooded by
   subsidence and sea-level rise (~120 m since the last ice age). Not fjords: fjords are glacial, U-shaped, straight,
   deep, few branches (Norway, Fiordland, much of BC and Alaska); rias are V-shaped and branch like a tree. Demo:
   `build/planetgen_captures/slices/ria_sea_level_0_150_300_500.png` (slice v2 island, sea level +0/150/300/500 m;
   rias appear from +300 m). Needs a sea-level knob after L1 erosion, or local subsidence from `T` (cooling,
   thinning). The Sounds' long reaches follow the rock grain and faults: a structure field from 2 would give that
   grain. Fjords need glacial erosion (Cordonnier 2023).
6. **Shear boundaries / continental transforms** (Alpine Fault, San Andreas, Dead Sea, North Anatolian): split each
   boundary's relative velocity into normal and tangential parts; record a shear field. Restraining bends uplift
   (Transverse Ranges; the Southern Alps: Alpine Fault ~30-40 mm/yr slip plus ~10 mm/yr convergence gives ~1 cm/yr
   uplift, values from memory); releasing bends make pull-apart basins (Dead Sea, Salton Trough); the fault is a weak
   line in L1, so straight valleys form; transform margins make straight steep coasts with narrow shelves (Gulf of
   Guinea, Brazil). The Alpine Fault links two subductions of opposite polarity (Hikurangi in the north: Pacific under
   Australian, the North Island volcanoes, a Cascades analogue; Puysegur in the south: the reverse). Visual
   signature: a ~600 km ruler-straight range front, asymmetry (steep wet west, gravel plains east), and the
   Marlborough fault splay at the north end. More terrain payoff than seafloor transforms.
7. **Orographic rain in L1** (Braun 2015, Hergarten 2022 LFPM): the wet west face of the Southern Alps erodes almost as
   fast as it rises, which keeps the range young and sharp.
8. **Oceanic transforms** (the author: cheap ones are fine, "not the most important feature"). Cortial never simulated
   them (35-102 km mesh; a midline gap split cannot make a staircase); they add them as Gabor noise in amplification.
   Sketch: change only the ownership of new gap cells: per plate pair, an along-ridge coordinate across the relative
   motion, cut into 60-200 km segments with hashed jitter; inside a segment, split the gap at one straight line
   orthogonal to spreading. Each trailing edge becomes a staircase, the next gap repeats it, fracture zones emerge.
   Mass is untouched. Needs order >= 9 (5-15 cells per segment) and a segment pattern stable across steps (anchor in
   one plate's frame). Success = defect alignment rising from 0.62 toward 0.76. After C3 and R1/R4 (same gap code).
9. **Island chains as recorded features** (D1 hypothesis): a hotspot track as an attribute, islands placed by L1/L2,
   instead of order 9 everywhere. Not measured.
10. **Material / mineral history & mantle-cycle window $M_c$** (author, 2026-12-02):
    - **Author's idea:** "We're gonna need material history eventually... we can use another kind of temporal tiling here
      potentially... we can likely approximate the mantle cycling time in My for most minerals, and maybe at most leave
      a density field to approximate the rough regional concentrations of minerals in a planet's crust (almost makes me
      think of spherical harmonic geopotential models, something I once implemented). If we have the time it takes to
      cycle minerals, let's call that $M_c$ (mantle-cycle time in My). At $M_c$ ticks of time away from the end of a sim,
      we stop coarse stepping and begin a fine mineral-history-conserving stepping or storage scheme, so we don't need
      to do this for the whole sim. Could even gate it as a sliding window we show users while they edit and set up this
      first initial 'shaping' tectonics sim of a planet, telling them how many My they'll have to run the fine
      history-conserving sim for. ... That's probably when we'd want to switch most of the data that passes through
      this here to `half`."
    - **Hardware / precision notes (Neon, 2026-12-02):**
      - *Spherical harmonic regional mineral/density field:* degree $L \le 16$–$32$ is $(L+1)^2 = 289$–$1089$ floats
        (`~1–4 KiB` per mineral species/field for the whole planet!), continuous across HEALPix face seams, and cheap to
        evaluate on GPU. Captures ancient craton / mantle-domain heterogeneity before the $M_c$ window at near-zero cost.
      - *Sparse-pool footprint for fine history during the final $M_c$ window:* `half4` (`8 B/cell`) in the `1.6 N` pool
        is `10 MiB` at order 8 / `40 MiB` at order 9. Restricting temporal keyframes or strata stacks to continental +
        shelf tiles (`~0.35 N`) drops that to `~2.2 MiB` (order 8) / `~8.8 MiB` (order 9) per 8 B/cell layer.
      - *`fp16` (`half`) precision guardrails:* great for stored history fields (`strain`, `foldDip`, `sediment`,
        `metamorphicGrade`, `thickness` snapshots). Watch two traps: (a) small per-step erosion deltas (`dT ~ 0.005 km`
        at `T = 60 km`, where `fp16` ULP is `0.031 km`) stall without `fp32` live accumulation or stochastic rounding /
        `unorm16`; (b) absolute timestamps past `~1024 My` have `fp16` ULP `>= 1 My` (store ages relative to the $M_c$
        window start, `0..200 My`, where ULP is `0.125 My`, or keep timestamps `fp32`).
      - *Protoplanet SH + gravity-derived `unorm16` `[0, T_max]` (author, 2026-12-02):*
        - Pre-$M_c$ low-degree spherical harmonics ($\ell = 1\text{–}6$) double as a primordial mantle-convection /
          heat-domain model before continents form: $\ell = 1$ gives a Martian hemispheric dichotomy, $\ell = 2$ gives
          Earth's antipodal superplume/supercontinent cycle (LLSVPs), higher $\ell$ gives stagnant-lid/young worlds.
        - Instead of `fp16` (10 mantissa bits -> `31 m` ULP at `60 km`), normalizing thickness into `unorm16` over
          `[0, T_max]` where $T_{\max}$ comes from the planet's gravity & rock yield strength ($h_{\max} \sim \sigma_y /
          (\rho g)$: ~90 km Earth, ~180 km Mars, ~50 km 3g super-Earth) gives uniform **`1.37 m`** resolution on Earth
          (**23× finer than `fp16`**) across both oceans (`7 km`) and Himalayan peaks (`75 km`) with zero wasted exponent
          bits.
    - **Review notes (Opus, 2026-12-02):**
      - *Split history by crust type.* Only oceanic crust cycles through the mantle (sea floor <= ~180-200 My on
        Earth); continental crust lasts billions of years (cratons 3-4 Gy). So the $M_c$ window fits ocean history
        (subduction deletes it by itself; before the window, age + thickness suffice). Continents need a small
        **cumulative** column for the whole run (protolith class + age, max burial, fold intensity; a few bits each),
        and the window adds fine strata on top of that labelled basement. Choose the window length from the oldest
        crust that needs full detail, not from mantle cycling alone.
      - *Two frames.* The SH field is the mantle source (world frame: LLSVPs, plume sources). Crust takes its
        composition where it forms (ridge, plume, arc) and carries it as a per-cell value in the plate frame. Reading
        the SH field at a crust cell's current position would recolour continents as they drift. The same field can
        feed roadmap 6 (mantle heat) and give T11 a slow basal-traction term.
      - *Units of $T_{\max}$.* $\sigma_y / (\rho g)$ is the maximum topographic **height** (Earth: ~200 MPa / (2800 x
        9.8) ~ 7 km). Thickness: $T_{\max} \approx T_{\text{sea level}} + h_{\max} / \text{AiryLandFactor}$ ~ 30 + 7 /
        0.15 ~ 77 km. Write the Airy step into the formula; it also gives a gravity-scaled `MaxCrustThicknessKm` per
        preset.
      - *`unorm16` live updates.* Per-step erosion deltas of a few metres are 2-4 ulps at 1.37 m: keep fp32
        accumulation (or stochastic rounding) for live fields; `unorm16` for stored history.



11. **Voronoi craton seed node** (author + Opus, 2026-12-03). A separate seed node that writes the initial state of
    the sim, in place of the noise-threshold continents in `PlanetPresets.cpp`. Goal: a start that is stable at
    t = 0, with convex plates and no wrapper oceans. Not physical craton formation: a later node ("cratons form in a
    sim") can replace it through the same interface.
    - **Plates.** A spherical Voronoi of `P` seed points (blue-noise or Lloyd-relaxed, seeded). Spherical Voronoi
      cells are convex, so every plate is convex from the start. A HEALPix cell belongs to the plate of the nearest
      seed (one GPU pass, or the host at init).
    - **Cratons.** `K < P` seeds carry a craton: a noise-shaped blob (domain-warped radial falloff) inside its cell,
      at least a margin `m` (e.g. 400-800 km) from every cell edge. So each plate edge starts in ocean, and each
      continent edge starts as a passive margin. Do not make plate = craton: then each boundary starts as continent
      against ocean, and subduction initiation and collision fire along every coast at t = 0.
    - **Thickness (T-1).** Craton interior: `CratonThicknessKm` plus low-frequency noise (e.g. +0-8 km), thinning to
      `ContinentalSeaLevelThicknessKm` over a shelf width at the blob edge. Ocean: `OceanicRefThicknessKm`.
    - **Boundary roles.** Each Voronoi edge gets one role from the relative motion of the two seeds' initial poles:
      ridge (diverging), trench (converging, ocean-ocean or ocean-continent), transform (sliding). Write the role into
      the boundary class at t = 0.
    - **Ocean age.** Age = distance to the nearest ridge edge of the plate / half-spreading rate, so the depth already
      follows the age-depth curve at t = 0 (no first-step adjustment). Cells far from any ridge get a capped age.
    - **Initial motion.** Seed poles so that ridges diverge and trenches converge. Seed a few trenches on purpose:
      T11 drives plates by slab pull, and a start with no trench has no pull until subduction starts by itself.
    - **Interface.** The node writes what the sim reads today (Owners, `CrustFlags`, `CrustState` with thickness and
      birth, `PoleRates`, rotations, boundary class) plus a seed manifest (seeds, craton flags, edge roles). Knobs:
      `P`, `K`, margin, craton size range, shelf width, trench fraction, seed. All preset values, no Earth literals.
    - **Gates.** First 10 steps: no collision or subduction-initiation events at coasts; Frg% and plate count steady;
      ocean depth vs age within the curve at t = 0; two seeds.
