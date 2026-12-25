# 3D hero patches: working brief

Date: 2026-12-24. Source note: `docparse-storage/notes/2026-12-24-planetgen-3d-patches.md`.
Papers: 18 planned. **14 read, 4 not fetched** (Debreu 2012, Seroussi 2012, Slim 2015, Goehring 2009).

**Checked by Opus, 2026-12-24, against the converted papers:** the numbers of parts b.1, c.1, c.4 and c.5, the Lamb field values, the GeoClaw and preCICE rules, the Mirjalili mass loss (80 to 2.6 %).
The arithmetic of a.7, b.2 and c.1 is right, and Lamb Eq. 4 follows from Eqs. 1 to 3. One fault: HyLands Eq. 9 (see b.1).
Not checked: Lamb Eqs. 12 and 13, HyLands `Kr` and `Ks`, GeoClaw's Chile run, and everything marked UNCHECKED.

Marks: `(Id p.N)` = PDF page. `[mine]` = our reasoning or arithmetic, not in a paper.
`[UNCHECKED: reason]` = do not type it into code before you check it.

## Ten lines for a tired reader

1. The coarse level owns mass. After each window, the patch overwrites the covered coarse cells with its column sums.
2. The uncovered neighbour cells get the flux difference (refluxing). No fetched paper prints that equation.
3. Coarse ground must equal the average of the fine ground under it, at the start and after each regrid (GeoClaw).
4. HyLands `Hs/Hc` is a landslide probability on a heightmap. It is not a test for "needs 3D".
5. Bruthans gives a stress threshold, not an erosion law. Its 1 to 8 kPa is a lab value (less than 0.5 m of rock).
6. Lamb gives a closed toppling test (`FS <= 1`). It needs joint spacing, tilt, flow depth and pool depth.
7. Karst `4.74 l_p` is about 1 m in calcite. It cannot select patches.
8. Keep solid fraction as fixed-point integers with a power-of-two scale. Use 64-bit sums. Derive the distance field.
9. No fetched paper gives a law for joint spacing as a regional field.
10. First build: one-way patch, held to the column volumes of the 2D solver. Add two-way only where 3D changes the rate.

---

## a. The seam

### a.1 What the sources establish

- AMReX names three inter-level operations: interpolation (coarse to fine), restriction (average or injection, fine to coarse) and refluxing (Zhang2021 p.6).
- A FluxRegister holds the differences between coarse fluxes and time- and space-averaged fine fluxes (Zhang2021 p.6).
- The correction occurs after both levels reach the same simulation time (Zhang2021 p.6).
- It changes only coarse cells that touch the coarse-fine boundary and that fine cells do not cover (Zhang2021 p.6).
- Cut cells need flux redistribution, and `EBFluxRegister` synchronizes it at coarse-fine boundaries (Zhang2021 p.14).
- **The AMReX paper has no equation and no pseudocode for this.** It is a framework description.
- GeoClaw steps level 1 first, then the fine substeps (Berger2011 §4, p.5).
- GeoClaw fills fine ghost cells by space-time interpolation from the coarse level, which is already advanced (Berger2011 §4, p.5).
- GeoClaw refines time by the same factor as space in general. It can also use a different factor (Berger2011 §4, p.5).
- GeoClaw does not describe refluxing in this paper.

### a.2 Order of operations `[mine]`, built on the items above

```
window n:
  1. coarse step over the whole domain            // also covered cells; their result is discarded later
     record F_coarse[face] for each coarse face on the patch border
  2. for s = 0 .. r_t-1:                          // fine substeps
       fill fine ghost cells: space-time interpolation of coarse state
       inflow on border faces: conservative split of F_coarse
       step the patch (integer fluxes)
       register[face] += sum over fine faces of F_fine[s]
  3. average-down: covered coarse cell = sum of fine column volumes   // rock, sediment, void
  4. reflux: uncovered neighbour += / -= (register[face] - F_coarse[face])
  5. book the solute exit and the border export in the ledger
  6. re-run coarse flow routing on the new heights
  7. if a cliff is within k cells of the patch edge: regrid (see a.4)
```

Flux correction, standard form, for a coarse cell of area `A_c` and a face with outward flux:

```
V_neighbour_new = V_neighbour + (sum_{s} sum_{f in face} V_f,s  -  V_c)
```

`V` is volume that crosses the face, out of the patch and into the neighbour.
`[UNCHECKED: from memory of Berger and Colella 1989. No fetched paper prints it. Check the sign against our update.]`

If we split inflow exactly (step 2), inflow needs no correction. Only fluxes that the fine level computes itself need one `[mine]`.
A negative correction can take more sediment than the neighbour has. Decide the rule before you code `[mine]`.

### a.3 Maps between grids (Chourdakis2022 p.7)

- A mapping is linear: `M v_S1 = v_S2`, with `M ∈ R^(n2×n1)`.
- Consistent map: each row of `M` sums to one. Use it for state (height, velocity).
- Conservative map: `sum_i v_i^S1 = sum_i v_i^S2`, so each column of `M` sums to one. Use it for fluxes and volumes.
- A conservative map is the transpose of a consistent map.
- preCICE separates explicit coupling (each side runs once per window) from implicit coupling (iterate until both agree) (pp.4-5).

### a.4 GeoClaw rule for ground heights (Berger2011 §4 and §5, pp.5-6)

- The coarse cell topography must be the average of the topography of all fine cells that cover it.
- GeoClaw gets this from exact integrals of one piecewise bilinear surface.
- It interpolates surface elevation `h+B`, not depth `h`. It then computes `h` in fine cells as surface minus fine `B`.
- When it removes a fine grid, the coarse cell gets the volume-weighted average of the fine cells.
- **Shoreline exception:** a coarse cell on a shore is all wet or all dry. Refinement must add water to some fine cells to keep sea level constant. Mass increases.
- The paper states mass conservation to machine precision, except in cells that intersect the coastline (p.2).
- For us `[mine]`: a lake or a sea inside a patch needs a ledger entry at each regrid, or a fill rule that conserves.
- For us `[mine]`: the patch fill comes from the 3D rock function, so its column average is not the coarse height. Make the coarse height from the fine integral when the patch starts, or book the difference.

### a.5 Depth-averaged joined to 3D (Tayachi2026)

- Restriction is the vertical average (p.10): `R(U_h)(0,y,t) = (1/H) ∫_{-H}^{0} U_h(0,y,z,t) dz`.
- Extension is uniform in the vertical (p.10): `E(u)(0,y,z,t) = u(0,y,t)`. This assumes no bottom friction.
- The method iterates a Schwarz algorithm over time windows (Algorithm 1 and 2, pp.9-11).
- Theorem 4.1 (p.14): if the interface is at `L0 < L1`, the modeling error is bounded by a term in `M(λ) ε sqrt(1+δ^2)`, with `δ = L1/(L1−L0)`.
  `L1` is the unknown position where 3D effects start. `ε` is the aspect ratio `[UNCHECKED: see (4.1) on the PDF for the norms]`.
- Meaning `[mine]`: the error grows fast as the border approaches the 3D zone. Keep a margin of plain 2D ground.
- The paper has no mass analysis, and the equations are linear.

### a.6 What broke in Debreu 2012

`[UNCHECKED: paper not fetched]`. The note and the index entry say: refluxing (Eq. 16) can act as anti-diffusion;
instability grows with refinement ratio `q` (Sec. 2.4.4); tracer refluxing became unstable in long runs with complex
topography at the interface (Sec. 4). **We have no ratio number.** Our ratio is 10 to 100 `[mine]`.
The note's "one intermediate level at ratio 4-8" has no checked source. GeoClaw uses factors 4, 4, 4, 4 (total 256) and,
in one Chile run, 2 and 6 (Berger2011 pp.9, 11). These are shallow water runs, not erosion.

### a.7 Integers `[mine]`

- At 2^-20 m^3 per unit, one 150 m x 150 m x 1 m slab is 2.4e10 units. 32 bits overflow. Use 64-bit ledger sums.
- Store a voxel fraction as `k / 2^15`, not `k / 65535`. Then a 1 m voxel step is exactly 32 ledger units.

---

## b. When a place needs 3D

### b.1 HyLands equations (Campforts2020 §2.2, pp.5-6)

```
Eq. 6   θc = (β + φ) / 2
Eq. 7   pLS = Hs / Hc
Eq. 8   Hc = (4C / (ρ g)) * (sinβ cosφ) / (1 − cos(β − φ))
Eq. 9   r * dt/tLS   > pLS : no landsliding
                     < pLS : landsliding, select as critical cell
Eq. 12  L = dx / (1 − (S/Sc)^2)
Eq. 11  Dshill = (QsHill / w) / L
```

| Symbol | Meaning | Unit | Value used |
| :--- | :--- | :--- | :--- |
| `β` | local topographic slope | degree | computed |
| `φ` | angle of internal friction | degree | 38 (Namche Barwa), 35 (synthetic) |
| `θc` | dip of the failure plane | degree | Eq. 6 |
| `Hs` | height from a cell to its **highest neighbour** | m | computed |
| `Hc` | maximum stable hillslope height | m | Eq. 8 |
| `C` | cohesion | Pa | 15 kPa (Table 1) |
| `ρ` | rock density | kg m^-3 | 2700 |
| `g` | gravity | m s^-2 | 9.81 |
| `r` | random number, 0 to 1 | - | - |
| `tLS` | landslide return time, `tLS >= dt` | yr | 2e4 (Namche), 2e3 (synthetic) |
| `dt` | time step | yr | 5 |
| `dx` | cell spacing | m | 20 |
| `δ` | minimum deposit surface angle | degree | 0.01 |
| `Sc` | critical slope, set equal to `φ` | - | as `φ` |
| `Ffhill` | fraction of fines that leave as suspension | - | 0.25 |

- **Do not type in Eq. 9 as printed.** The PDF prints `r * dt/tLS`, so a longer return time would give more landslides. The text of the paper says fewer (p.6).
  The form that fits the text `[mine]`: a landslide starts when `r < pLS * dt/tLS`. The code of HyLands was not checked.
- Only cells with `β > φ` can fail (p.5). `L = ∞` if `S > Sc`. `L = dx` if `S < 0` (p.7).
- Scar: all cells upslope above the plane at `θc` are added to a stack, then all are cut to the plane (p.6).
- Jeandet et al. (2019), as cited: effective cohesion 10 to 35 kPa. This is weak rock after a storm or an earthquake, not intact cliff rock (p.6).
- The model is a planar Culmann failure. It makes no overhang. It does not simulate shallow soil slides.

### b.2 Limits of `Hs/Hc` as a flag `[mine]`

- `Hs` depends on the cell size. The same slope gives a different `Hs/Hc` at 20 m and at 150 m.
- `Hc` with `C` = 15 kPa, `φ` = 38°: β = 45° gives 169 m, 50° gives 63 m, 60° gives 21 m.
- `Hs/Hc > 1` means certain failure. It says that a slope cannot stand, not that a cliff with ledges exists there.
- Use it as a 2D sub-grid failure law. Do not use it alone to select patches.

### b.3 A patch test that we would try `[mine]`, no published source

Flag a coarse cell when the slope is steep **and** one of these is true: a hard layer lies over a soft layer;
an agent cuts the toe (waves, a waterfall lip, an outer bend); soluble rock has surplus water and relief above base level.
Paris 2019 has such a test (c.6): weak rock times the stress of an agent. An earlier version of this line said "steep, weak samples"; that is their public code, not the paper.

---

## c. 3D erosion laws

### c.1 Stress gate: Bruthans2014

- There is **no rate equation** and no numbered equation. The law is a threshold on the stress state (Fig. 3, p.18).
- Fabric disintegrates when the complete Mohr circle lies inside the "locus of fabric instability".
- Lower bound: saturated tensile strength of at most 0.5 kPa. Upper bound: critical compressive stress of about 1 to 8 kPa (p.5).
- Critical stress: 0.5 to 2.6 kPa, constant until the loaded area fell below 20 % (<0.002 m^2), then up to 8 kPa (pp.3-4).
- Strength envelope of the locked material: peak friction angle 72°, tensile strength 1 to 10 kPa, uniaxial strength 3 MPa.
- Saturated tensile strength: <0.5 kPa unloaded, 4 kPa mean under 250 to 1500 kPa axial load (p.4).
- Salt and frost: unconfined cemented cubes disintegrated up to 4 times faster than loaded cubes (p.6).
- Numerics: PLAXIS finite elements, Mohr-Coulomb, friction angle 72°, gravity load, lab scale (p.10). Not a linear elastic solve.
- A sub-horizontal crack in the middle of a block was enough to make an arch (p.6).
- **Scale limit `[mine]`:** 1 to 8 kPa is the self-weight of 0.05 to 0.4 m of rock at 2000 kg m^-3. With 1 to 20 m voxels,
  almost all buried rock is above the threshold. Use the idea (protect the loaded rock) with a threshold that we tune per rock. That is a fit, so say so.
- The material is weakly locked sand. Do not apply its numbers to granite or limestone.

### c.2 Toppling blocks: Lamb and Dietrich 2009 (pp.3-4, 6, 8-9)

```
(1A)  Fg = ρr g L H
(1B)  Fb ≈ ρ g L Hp
(1C)  Fs = τo L
(1D)  Fd = (1/2) ρ Cd Uη^2 η
(2A)  Tg = (1/2) Fg L cosθ (1 − (H/L) tanθ)
(2B)  Tb ≈ (1/2) Fb L
(2C)  Ts = Fs H
(2D)  Td = Fd H
(3)   FS = (Tg − Tb) / (Ts + Td)                         fail if FS <= 1
(4)   FS = [ (ρr/ρ) cosθ (1 − (H/L) tanθ) − Hp/H ]  /  [ (τo/(ρ g L)) (2 + (ρ Cd Uη^2 / τo)(η/L)) ]
(5)   FSγ/FS = [ (ρr/ρ) cosθ (1 − (γH/L) tanθ) − (H(γ−1)+Hp)/(γH) ]  /  [ (ρr/ρ) cosθ (1 − (H/L) tanθ) − Hp/H ]
            with H(γ−1) + Hp >= 0
(9)   sinθ = −(ρ/ρr) (Hp/H) (L/H) (1/(1−γ))
(10)  sinθ = −(ρ/ρr) (L/H)
(11)  FS = [ (ρr/ρ) cosθ (1 − HS/L) − Hp/H ]  /  [ (2 α^2 h S / L) (1 + (1/2)(Cd/Cf2)(η/L)) ]
(12A) α = 0.4 Cf1/S + 1          for Fr > 1
(12B) α = 1.4 (Cf1/S)^(1/3)      for Fr < 1
(13)  Hp/h = (1 + 2(1 − cosδ) Fr^2)^(1/2),   cosδ = [ (2 + Fro^2) / (2 + Fro^2 + 2 α^(2/3) H/h) ]^(1/2)
      Fro^2 = α^3 Fr^2 = α^3 S / Cf1
```

- `H` column height, `L` block width along flow, `θ` tilt (positive = downstream), `η` protrusion into the flow,
  `Hp` plunge pool depth, `h` upstream flow depth, `S` bed slope, `τo` shear stress at the lip, `γ` block height fraction `Hγ = γH`.
- `Eq. 13` is the check on the whole set: `h` is in (11) and (13), so iterate for `h`.
- Toppling beats sliding for `H/L > 0.5` (friction angle 45°). Below that, the model does not apply.
- No water is needed when `tanθ > L/H`: the column is unstable under gravity.
- `sinθ < −(ρ/ρr)(L/H)` gives a stair-step face. `tanθ > 0` keeps a vertical face.
- Field values: `ρr/ρ` = 2.8, `Cf1 = Cf2` = 5e-3, `Cd` = 1, `η/L` = 0.1 (pp.8-9).
- Box Canyon: `H` = 35 m, `tanθ` = 0.009, `L` = 0.5 to 1 m, joint spacing about 0.5 m, computed `Hp` 3 to 9 m, `h` 1.6 to 5.6 m.
- Limits: free-standing blocks with no interlock. Pore pressure is left out (Eqs. 14-15 estimate it). Flume-tested only.
- For us `[mine]`: this is a cheap per-column test. It moves whole blocks, so the ledger moves `H x L` volumes to sediment.

### c.3 Notch and collapse: CoastalME (Payo2017 §3.2.4-3.2.5, pp.15-16)

```
(7)  dz/dt = min( Σ_i ε_i α_i , Σ_i z_i )     ε_i potential erosion, α_i availability (0..1), z_i layer thickness
(8)  h(y) = A(D50) × y^(2/3)                  Dean beach profile
```

- Notch base at depth `d1` below the current water level. The notch length `L1` grows inland with accumulated wave energy.
- Collapse when the length reaches `Lmax`. The volume of depth `d2` (notch base to top of sediment) goes to talus and beach.
- `d1`, `Lmax`, talus width and talus height fraction are **user settings**. The paper gives no values for them.
- A cliff cell stays a cell. It only changes elevation. The overhang is stored as a notch property, not as geometry.
- Fines leave as suspended sediment.
- The paper states that its structure supports sediment conservation. We found no reported residual.

### c.4 Karst: Szymczak and Ladd 2011

```
(1)  q(t) = Δp / r(t),   r(t) = 12µ ∫_0^L dx / h(x,t)^3
(3)  csol dh/dt = 2R(c)
(4)  R(c) = k (csat − c)
(5)  lp = q / 2k
(6)  R(c) = k (csat − c)           c < cth
          = kn (csat − c)^n        c > cth
(7)  τ = h0 csol / (2 k csat)
(8)  ∇·q = 0,  q = −(h^3/12) ∇p/µ
     q·∇c − ∇·(h D·∇c) = 2R(c)
     csol ∂t h = 2R(c)
(10) q(t) ≈ q0 = −h0^3 p0' / (12µ),   c0(x) = csat (1 − e^(−x/lp))
(11) h(x,t) = h0 (1 + t e^(−x/lp) / τ)
```

- Values (p.5): `n` = 4, `k` = 2.5e-5 cm s^-1, `csat` = 2e-6 M cm^-3, `csol` = 0.027 M cm^-3, `cth` = 0.9 csat,
  `h0` = 0.2 mm, `D` ≈ 1e-5 cm^2 s^-1, `lp` ≈ 20 cm in that run, `τ` = 5.4e6 s (about 0.17 yr).
- Instability: maximum growth `ωmax = 0.79 τ^-1` at `λmax = 4.74 lp` (p.10). `λmax` ~ 1 m in calcite, ~ 10 m in dolomite.
- Breakthrough, 20 m fracture: 1D linear 2800 yr, 1D non-linear 270 yr, 2D linear about 28 yr, 2D non-linear about 26 yr (p.8).
- Ledger `[mine]`: dissolved rock volume = moles removed / `csol`. This is the solute exit.
- Limits: one fracture, depth-averaged, no 3D network. Gypsum needs the diffusion term.
- Spacing between long conduits also depends on the non-linear interaction of channels (p.17, §5).

### c.5 Layered columns: Nilles 2024

```
(22) ΔD(k,k') = κh Aσ · sin*(β(k,k')) · ‖v_k'‖ · κn(k,k')
(23) β = π/2 if Fk > Sk' ; else atan2(min(Bk,Ck') − Sk', lc)
(25) D_k^(t+Δt) = D_k^t + (Δt / lc^2) ΔDmax
(26) mk = lc^2 (ρb bk + ρs sk + ρw wk)
(29) p_k^(t+Δt) = max(p_k^t, p̄_k − mk)
```

- `Aσ = lc (σ.y − σ.x)` is the wetted overlap area. `sin*` maps [0.9,1] to [0,1], so only steep faces erode.
- A column splits when damage passes `Dsplit`. At most `Nz` intervals per cell (8 used). Recovery `κr` is typically 0.005.
- Support check: `ρb` = 2600, `ρs` = 1600, `ρw` = 1000 kg m^-3, `κp` = 60000 kg m^-2. Columns with `pk <= 0` collapse to sand.
- Cost: 6.0 ms per step at 2048^2 on an RTX 3070. 84 bytes per column, 673 bytes per cell at `Nz` = 8 (p.6-7).
- **Not conservative as written:** water and sand are clamped, the border is a sink, floats are 32-bit.
  Sand turns into bedrock (petrification and merge). The paper claims no mass balance.
- **Read in full by Opus, 2026-12-25.** Title: "3D Real-Time Hydraulic Erosion Simulation using Multi-Layered Heightmaps". Used in no code. The brief had the equations and not the point:
  - **Undercutting:** water beside a rock column damages it at the water's height. When the damage passes a limit, the column splits there, and the gap is open. This makes overhangs from plain blocks.
  - **Support check:** support spreads from the ground through touching rock. Rock with none left falls and becomes sand. Paris 2019 has nothing like it.
  - **Its time is not ours:** steps of 50 ms, water that really flows, scenes of 256 m. Take the split and the support check, and drive the damage with our own wave and river wear per year.
  - Caves need a guide shaft. Walls are blocks: they need a smooth surface for drawing. The code is public, says the paper (reference NG24); its licence is not checked.
  - **Proposal, not decided:** layered columns as the first storage, before voxel bricks. One layer is our 2D cell, so the border is simple, and whole-number lengths keep the volume exact.

### c.6 Shape generators (no physics, no volume)

- **Paris2019, read in full by Opus on 2026-12-25** (before that only the abstract and the authors' recoded program). The converted text drops symbols: use the PDF for equations.
  - Two trees: `G` gives the rock's resistance (0 to 1) at every 3D point, `T` gives the ground as a field. The heightfield is one primitive in `T`; everything 3D is added or carved.
  - **Erosion** `E = s (1 - g)(1 - a) + a s`: `g` = resistance, `s` = stress of the agent, `a` = what is left for the hardest rock. No stress, no erosion. Poisson samples, one negative sphere each, energy by `E`.
  - **Agents:** sea = distance from the sea level x how open the place is (accessibility, Miller 1994); river = root of the area x slope, spread to the banks. So the undercutting agent IS in the paper.
  - **Erosion node:** `field - mask (1 - g)`. Ledges and overhangs of layers over a whole cliff with no primitives at all.
  - **Karst:** invasion percolation from the sinks of the drainage, always into the softest rock, only downward.
  - **Hoodoos:** the grammar makes only their shape. Their places come from drainage area, slope and a mask.
  - 3D covers 1 % (sea) and 2 % (karst) of large scenes, 20 % (canyon); 3 to 10 MB; 5 to 7 s to make, 13 to 33 s to mesh, on a CPU.
  - Not in it: volume, time, what falls, whether a rock can stand.
- Paris2021: cave skeleton by anisotropic shortest path (A*) with costs for faults, inception horizons, fractures and permeability.
  Conduits are a signed distance construction tree. It does not model dissolution.

---

## d. Storage and lost volume

| Representation | What the source measured or says | Volume |
| :--- | :--- | :--- |
| Level set / distance field | "mass of each phase is not conserved", even with fixes (Mirjalili2017 §5) | lost |
| Level set + particles | 3D drop in shear flow: mass loss fell from 80 % to 2.6 % (Mirjalili2017 §5.2, after Enright 2002) | lost, less |
| Conservative level set | conserves `∫φ`, not the zero-surface volume exactly (§5.3) `[UNCHECKED: read §5.3 before use]` | partial |
| Geometric VOF | discrete conservation only if `∇·u = 0` holds in every cell (§4.1) | exact with that condition |
| VOF, split, Weymouth and Yue 2010 | bounded `0 ≤ C ≤ 1` and conservative, with one more CFL limit (§4.1) | exact |
| Material stacks (Peytavie2009) | 1000 x 750 x 8000 effective voxels in under 21 MB (Table 1) | no claim |
| Layered columns (Nilles2024) | no volume measurement | no claim |
| Implicit trees (Paris2019, 2021) | no volume budget | unknown |

- Peytavie smooths the stacks with a convolution surface. It reads new stack heights back from that surface after an edit. The drawn volume is not the stored volume.
- Erosion is not advection `[mine]`. If erosion only subtracts an integer from a fraction and adds it to sediment or solute, the total is exact with any scheme.

---

## e. Cracks and joint spacing

**This section is weak. Two of the three papers did not download.**

### e.1 Cooling joints: Goehring 2009 `[UNCHECKED: paper not fetched; values from the index entry]`

- `Pe = v × spacing / diffusivity` is of order 1.
- `Pe` = 0.3 ± 0.2 for lava (Columbia River, Staffa, BC), 0.15 for starch.
- So `spacing ≈ Pe × diffusivity / v`, with `v` the cooling-front speed.

### e.2 Topographic stress: Slim et al. 2015 `[UNCHECKED: paper not fetched]`

- Index entry: plane-strain boundary element model, gravity plus regional horizontal stress under any profile.
- Shear failure proxy `Cmin` (minimum cohesion that prevents failure). Opening fractures normal to the least compressive stress.
- `Cmin` and borehole fracture counts both fall in the top ~15 m under a valley. It gives stress fields, not fracture counts.
- No equation or constant is available to us.

### e.3 Lamb and Dietrich

- No law for joint spacing. It is an input: about 0.5 m in Snake River basalt (p.7). Median boulder 0.3 m.

### e.4 Other

- Bed thickness sets spacing in layered rock (Bai and Pollard 2000; Narr and Suppe 1991) `[UNCHECKED: from memory in the note]`.
- The note's field (max of bed, cooling and damage terms, then a stress term) is our own design, not a published model `[mine]`.

---

## f. Numbers that we would type into code

| Symbol | Value | Unit | Paper | Place |
| :--- | :--- | :--- | :--- | :--- |
| `ρ` (rock, landslide) | 2700 | kg m^-3 | Campforts2020 | Eq. 8 |
| `g` | 9.81 | m s^-2 | Campforts2020 | Eq. 8 |
| `C` | 15 (range 10-35) | kPa | Campforts2020 | Table 1, p.6 |
| `φ` | 38 / 35 | degree | Campforts2020 | Table 1 |
| `tLS` | 2e4 / 2e3 | yr | Campforts2020 | Table 1 |
| `δ` | 0.01 | degree | Campforts2020 | Table 1 |
| `Ffhill` | 0.25 | - | Campforts2020 | Table 1 |
| `Kr` (landslide runs) | 5e-4 / 5e-5 | m^-1 | Campforts2020 | Table 1 |
| `Ks` (landslide runs) | 1e-3 / 7.5e-5 | m^-1 | Campforts2020 | Table 1 |
| `H*` | 2 / 0.5 | m | Campforts2020 | Table 1 |
| critical stress | 1-8 | kPa | Bruthans2014 | p.5 (lab, locked sand) |
| tensile bound | 0.5 | kPa | Bruthans2014 | p.5 |
| `φp` | 72 | degree | Bruthans2014 | p.4, Fig. 3 |
| `ρr/ρ` | 2.8 | - | LambDietrich2009 | p.8 |
| `Cf1 = Cf2` | 5e-3 | - | LambDietrich2009 | p.9 |
| `Cd` | 1 | - | LambDietrich2009 | p.9 |
| `η/L` | 0.1 | - | LambDietrich2009 | p.9 |
| topple limit | `H/L > 0.5` | - | LambDietrich2009 | p.3 |
| `k` | 2.5e-5 | cm s^-1 | SzymczakLadd2011 | p.5 |
| `n` | 4 | - | SzymczakLadd2011 | p.5 |
| `csat` | 2e-6 | M cm^-3 | SzymczakLadd2011 | p.5 |
| `csol` | 0.027 | M cm^-3 | SzymczakLadd2011 | p.5 |
| `cth` | 0.9 csat | - | SzymczakLadd2011 | p.5 |
| `λmax` | 4.74 lp | m | SzymczakLadd2011 | p.10 |
| `ρb, ρs, ρw` | 2600, 1600, 1000 | kg m^-3 | Nilles2024 | Eq. 26 |
| `κp` | 60000 | kg m^-2 | Nilles2024 | p.5 |
| `κr` | 0.005 (typical) | - | Nilles2024 | p.5 |
| `Pe` (lava joints) | 0.3 ± 0.2 | - | Goehring2009 | `[UNCHECKED]` |

Note: Campforts p.6 gives 2700 and HyLands uses it for failure. Nilles uses 2600. Pick one density for the ledger `[mine]`.
The Campforts text on p.3872 writes the Himalaya cohesion range as "12-20 Pa". Table 1 says kPa. Use kPa.

---

## g. Where the sources and the note disagree

1. **"AMReX: the exact recipe."** It gives the structure in prose only. It has no equation and no pseudocode (Zhang2021 p.6).
2. **"One law for arches, pillars and alcoves" (Bruthans).** It is a threshold idea, shown at lab scale in locked sand. There is no rate law (p.5).
3. **"A linear elastic stress solve once per event."** The paper used Mohr-Coulomb finite elements, and its material model did not include the instability locus (p.10).
4. **Needs-3D test (a), `Hs/Hc > ~1`.** `Hs/Hc` is a failure probability for planar slides (Eq. 7). It depends on cell size. No source links it to 3D.
5. **Needs-3D test (d), "channel spacing 4.74 l_p".** This is the front wavelength in one fracture, ~1 m in calcite (p.10).
   It is below every coarse cell, so the test passes always. It is not a spacing of cave channels (§5).
6. **"1D karst models are wrong by 100x."** True for linear kinetics (2800 vs 28 yr). With non-linear kinetics the factor is about 10 (270 vs 26 yr) (p.8).
7. **"Material stacks: overhangs with exact volume" (Arches).** The paper makes no volume claim. Its surface is a smoothed convolution.
8. **"Layered columns keep volume exactly."** Possible for integer interval lengths `[mine]`. Nilles as published does not do it (c.5).
9. **"A solid-below-height fill restricts exactly to the coarse value" (note Q1 step 6).** Only for a flat fill. GeoClaw needs the coarse value to be the fine average (§4).
10. **"2D-to-3D must rebuild a vertical profile" (Tayachi).** Their extension is uniform without bottom friction (p.10). The warning holds for flows with friction.
11. **"CoastalME: no mass check."** The authors claim conservation in the design. We found no reported residual.
12. **GeoClaw vs refluxing.** GeoClaw breaks conservation on purpose at shorelines (§4). The ledger must show that case.
13. **Note Q4 storage (2^-20 m^3, 16-bit fraction).** The idea holds. Fix the scale and the integer width (a.7).

---

## h. Missing or uncheckable

| Item | Reason | URL or action |
| :--- | :--- | :--- |
| Debreu 2012 | `[UNCHECKED: certificate does not match the host name]` | https://www.brest.ird.fr/personnel/ppenven/publications/debreu_omod2012.pdf |
| Seroussi 2012 | `[UNCHECKED: connection refused]` | https://issm.ess.uci.edu/files/morlighem/Seroussi2012.pdf |
| Slim 2015 | `[UNCHECKED: HTTP 405]` | https://dspace.mit.edu/bitstream/handle/1721.1/97898/Perron_Topographic%20stress.pdf?sequence=1 |
| Goehring 2009 | `[UNCHECKED: server sent a web page, not a PDF]` | https://pmc.ncbi.nlm.nih.gov/articles/PMC2615021/pdf/zpq387.pdf |
| Berger and Colella 1989 (refluxing equation) | `[UNCHECKED: not in the list, not open]` | doi 10.1016/0021-9991(89)90035-1 |
| Berger et al. 2011 (GeoClaw ref [33], conservative refinement) | `[UNCHECKED: not fetched]` | next fetch candidate for the seam |
| Bruthans supplementary information | `[UNCHECKED: not in this PDF]` | Nature Geoscience site |
| Refinement ratio at which refluxing fails | `[UNCHECKED: Debreu missing]` | - |
| 2D erosion grid joined to a 3D patch with exact mass | no source found (note) | our design |
| Published "needs 3D" test | no source found (note) | our design (b.3) |
| Joint spacing as a regional field | no source found (note) | our design |

Paris 2019: c.6 is from the paper. The code facts in the note describe a recode, which leaves out the agents.

## i. Later work on Paris 2019 and 2021 (search by a Sonnet agent, 2026-12-25; abstracts only unless it says more)

- **Caves (Paris 2021, read in full by Opus). For later.** Sinks and springs are the ends. The cheapest path between them follows bedding planes, cracks and leaky rock; above the water table it goes down, below it runs level. Tunnels are distance fields, 0.5 to 4 m in radius.
  It needs from us: sinks, springs, a water table per level of the sea or river, crack directions, limestone layers. We have the sinks and the layers. Its tunnel sizes are random, because field data show no rule. Code: github.com/aparis69/Karst-Synthesis.
- **Hartley 2024, read in full by Opus, 2026-12-25.** One erosion for every kind of ground. Independent particles hit the ground, take rock, carry it and drop it. Only the last step knows how the ground is stored.
  - What moves the particles (waves, wind, water) is a velocity field from outside, kept apart from the rock. Their sea particles give undercut cliffs, like Paris 2019 but with a direction and strength of the waves, and the debris lands somewhere.
  - **Volume:** kept, if a particle is followed until it settles. In the voxels each hit is scaled to its exact amount. On heightfields the formula is exact only in theory, not per cell `[mine]`. Karst runs lose rock on purpose.
  - Missing: real time and size (all dimensionless), several rocks, falling overhangs (its particles can also drop rock at a ceiling). The water does not follow the new ground. CPU only, 100 x 100 to 500 x 500 x 50 cells, up to 20 s.
  - **For us `[mine]`:** give each particle whole-number units of rock. Then the volume is exact, and sums on the GPU do not depend on the order. Send particles until each column has lost what the 2D solver says. Do not use it for rivers: ours know their drainage area.
- **Paris 2020 (rock blocks), read in full by Opus, 2026-12-25.** A cube of 20 m is cut by flat cracks into convex blocks, once, and repeats over steep ground, by slope and rock. Tabular, cube-like, slanted and irregular blocks; basalt columns are not done.
  - Look only: it adds blocks to a wall and removes nothing. Under 1 MB per scene, 7 to 25 s per cube, visible repeats on flat walls.
  - **For us `[mine]`:** crack spacing from `log_joints_per_m`, bedding from `ddStrata`, so the user picks nothing. Massive rock gets no blocks. It belongs to drawing, after the shape is done.
- **In our library already:** Yang 2025, Arenite (loaded rock resists: arches and hoodoos that stand for a reason; under 5 minutes per rock, so for hero rocks only); Nilles 2024 (layered columns).
- **For karst later:** KarstNSim 2024 (doi 10.1016/j.jhydrol.2024.130878), its version 2.0 of 2026, pyKasso 2025.
- No abstract holds the 3D shape to the volume of a 2D solver. That part stays ours.
