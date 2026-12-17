# PlanetGen L0: art-direction knobs (draft, Opus, 2026-12-08)

The candidate knobs of the continuum sphere (`PlanetContinuumSphere`). Most are physical parameters. Two kinds are
not physical: **tuning** (a numerical stand-in for physics we do not resolve) and **art** (no physical meaning; a
look choice). Each tuning and art knob must have a README entry that says so and why it exists (the `--rift-onset`
entry in `continuum/README.md`, "Rift damage", is the template).

"Measured" means a sweep with frames exists. "Expected" means I reasoned it from the law and have not run it yet.

## 1. Knobs that are already switches

| Knob | Switch | Default | Kind | What it does to the look |
|---|---|---|---|---|
| Rift sharpness | `--rift-onset` | 0.15 | tuning | Measured: 0.5 gives wide diffuse margins, 0.15 one linear rift, 0.05 rifts everywhere. Not monotonic. |
| Plate coupling | `--basal-drag` | 1e15 Pa s/m | physical (needs a citation) | Expected: higher drag means continents follow the mantle more closely and stretch more. |
| Land fraction | `--land-fraction` | 0.30 | art | How much crust the scene starts with. |
| World | `--seed` | 1 | art | Continent shapes and the supercontinent cycle layout. |

## 2. Knobs that are constants today (`SphereConstants.hpp`)

| Knob | Constant | Value | Kind | Expected effect |
|---|---|---|---|---|
| Rift weakening strength | `k_DamageMaxSoftFactor` | 30 | physical range (10 to 100 in the cited models) | How much a rift is weaker than its flanks; with onset, sets rift width. Bounded by the multigrid contrast limit (about 260x with the brittle drop). |
| Rift memory | `k_DamageHealTauMy` | 62.8 My | physical (McKenzie 1978) | How long old rifts stay weak: short means rifts reopen in new places, long means they reactivate. |
| Mountain spreading | `k_Argand` | 3 | physical (England and McKenzie 1982: 1 to 10) | Lower: high, narrow ranges; higher: wide, low plateaus. |
| Thick-crust softening | `k_ExWKm` | 10 km | tuning | How fast thick crust gets weak: the plateau height ceiling. |
| Breakup thickness | `k_RuptureStretchFactor` | 4 (9 km) | physical (Perez-Gussinye and Reston 2001) | When stretched crust stops resisting: margin taper and how much thin crust stays behind. |
| Craton contrast | trait span (`TraitLog2Span`) | see scene | physical range | How much old cratons resist deformation: more or fewer intact continental cores. |
| Plateau flattening | `k_ChannelMuPaS`, `k_ChannelHMaxKm` | 1e19 Pa s, 15 km | physical | Lower crust flow: flat plateau tops and gentle plateau edges (Clark and Royden 2000). |
| Strain smoothing | `k_LwKm` | 200 km | tuning | The narrowest zone that can weaken. Must stay above about 4 cells. |
| Coast sharpness | `k_ThincBeta` | 1.5 | numerical | THINC interface steepness: crisp vs soft coasts. Keep fixed unless the look needs it. |
| Supercontinent cycle | `k_Cycle*` (timing, rift arc, plume strengths) | 200 / 150 My | art | When continents assemble and break, how many hotspots, how large the LIPs are. |
| Drive speed | `k_DriveSpeedKmPerMy` | 50 km/My | physical | Overall tempo. Also sets the time step. |

## 3. Proposed grouping for an artist

1. **World:** seed, land fraction, cycle timing (assembly and breakup My), hotspot count.
2. **Mountains:** spreading (Argand), plateau ceiling (thick-crust softening), plateau flattening (channel flow).
3. **Rifts and margins:** sharpness (onset), weakening strength, memory (heal time), breakup thickness.
4. **Continents:** craton contrast, plate coupling.

Each group should have a one-line meaning in artist words and a safe range that is proven to converge at o7 and o8.

## 4. Work to do before they ship

- Move the section 2 constants that become knobs into `RunOptions`, then into a scene file (round 3 editing).
- Sweep each knob over its range at o7 (500 My, seed 6) and save a contact sheet per knob: the sweep is the
  documentation.
- Record the safe range: the range in which every step converges and the multigrid contrast stays in its limit.
- Decide which knobs a downstream layer (P1 amplification, erosion, climate) also reads, so that they do not get two
  meanings.
