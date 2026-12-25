# Rock cracks: working brief

Date: 2026-12-24. Source note: `docparse-storage/notes/2026-12-24-planetgen-rock-cracks.md`.
Papers: 15 planned. **12 read, 3 not fetched** (Ostermeijer 2020, St Clair 2015, Huber 1987). Goehring 2009, Slim 2015,
St Clair 2015 and Molnar 2007 are in part k. Conversions: `docparse-storage/papers/output_raw/<id>/`.

Marks: `(Id p.N)` = PDF page. `[mine]` = our reasoning or arithmetic, not in a paper.
`[UNCHECKED: reason]` = do not type it into code before you check it.
Short ids: Palm = Palmstrom2000, HCD = HoekCarterDiederichs2013, HB02 = Hoek and others 2002, Verd = Verdian2021,
Krab = KrabbendamGlasser2011, Beck = Becker2014, Neely = Neely2019, CB = ClarkeBurbank2011, And = Anderson2023,
Tang = Tang2008, EF = EngelderFischer1996, Eppes = EppesKeanini2017, HyL = Campforts2020 (last batch).

## Ten lines for a tired reader
1. Carry `Jv` (joints per metre, summed over sets). Densities add. Spacings do not.
2. `Vb = 36 / Jv^3` gives the block volume. A block edge is about `3.3 / Jv` metres.
3. A measured line spacing is not `1/Jv`. For three square sets it is about `2/Jv` [mine].
4. RQD and GSI from RQD cannot see any difference below `Jv = 4`. Do not build on them.
5. Hoek-Brown lets a 500 m granite wall stand vertical at 0.1 and at 10 joints per metre. It does not set cliff angles.
6. No fetched paper gives a law for folds, faults, unloading, cooling or frost that yields `Jv`.
7. Only bedding has a usable rule: joint spacing is about 1 to 2 times the **bed** thickness.
8. Bed thickness is not the thickness of a rock unit. Our cover step needs it as a constant per rock kind.
9. Massive granite: the one mechanism with evidence is later, clustered fracturing next to a younger intrusion.
10. The note's "40 % fractures near the surface" is a volume of open space from seismics. It is not a joint count.

## a. The number to carry

**Yes, carry `Jv`** (Palm pp.3-4). Three sets give

```
Jv = 1/S1 + 1/S2 + 1/S3 + ... + Nr/5          Nr = number of random joints; 5 m = assumed spacing of each
Vb = S1 S2 S3 (sin α sin β sin γ)             general case; angles between sets
Vbo = β Jv^-3                                 three sets at 90 degrees
β = 20 + 7 a3/a1                              a3 longest, a1 shortest block edge; poor for very flat blocks
β = 35 - 40                                   if unknown
RQD = 115 - 3.3 Jv                            RQD = 0 for Jv > 35, 100 for Jv < 4.5
RQD = 110 - 2.5 Jv                            Palmström 2005 form, cited as better (HCD p.7, Eq. 6)
```

Checks [mine]: a 1 m cube grid has `Jv = 3`, and `27 / 27 = 1 m^3` with `β = 27`. Sets at 1, 0.5 and 0.2 m give
`Jv = 8`, so `1/Jv = 0.125 m` (Palm p.3 footnote).

How sets add: a sum of densities (Palm p.3). The paper gives no rule for two origins on one orientation. The note's rule
(keep the highest density per orientation class) is the note's own idea.

Where each number stops:

- `Jv`: a count. It does not hold persistence, aperture, filling or orientation.
- `Vb`: needs three sets. With one set, `Vb ≈ 50 S1^3`. With two, `Vb ≈ 10 S1^2 S2` (Palm p.5).
- RQD: flat at 100 below `Jv = 4.5` (3.3 form) or `Jv = 4` (2.5 form). Palm calls the RQD correlation poor (p.5).
- Line spacing: a random line through three square sets crosses `Jv/2` joints per metre [mine]. The field papers report
  line spacings (Verd, Krab). Convert them before you compare them with `Jv`.
- The spread inside a cell: joint spacings at talus sites fit a Weibull form in most cases (Verd p.7). The geometric
  standard deviation is 0.21 to 0.55, in the paper's log units (Verd p.8, Table 2).

## b. Joint density by origin

| Origin | What the fetched papers give | Property needed | Our field | Trust |
|---|---|---|---|---|
| Bedding | ratio law, b.1 | bed thickness, rock kind | rock kind, shortening | medium |
| Folds, stretching | spacing falls with strain, then saturates (Tang p.22) | layer contrast | shortening, ln beta | low, no constants |
| Faults | nothing (paper not fetched), b.3 | slip | distance to faults | none |
| Unloading (sheets) | mechanism only, b.4 | surface compression, curvature | worn_km, fine ground | where: medium, how dense: none |
| Cooling | mechanism only, b.5 | cooling rate | lava kind, age | none here |
| Frost and heat | a crack-growth rate, b.6 | toughness, humidity | climate | low for spacing |
| Magma fluid | observation only (Beck), section f | a younger intrusion nearby | volcano and pluton distance | observation |

### b.1 Bedding

`S = r T_bed` [form from Price 1966, cited in EF p.14: spacing is about proportional to bed thickness].

- Stress-transition theory: the critical `S/T` is about 1.0 (Tang pp.7-8).
- Tang's failure models: `S/T` at saturation rises from 1.67 to 2.28 as `T` goes from 15 to 35 **mm** (Tang p.13).
- The models are millimetre scale. The paper says no experiment confirms this thickness effect (Tang p.13). Do not carry
  the trend to metre beds.
- More disordered rock gives a smaller `S/T` (Tang pp.1, 16).
- Delamination at a soft thin layer can raise the critical ratio to 9 to 10 times (Bai and others 2000, cited in Tang p.21).
- Saturation: the models stop near 0.02 to 0.05 % strain (Tang pp.11-12). These strains come from the model's own values.
- Below saturation, spacing is about inversely proportional to strain (Tang p.22). No constant for rock in the field.
- A field check [mine] from Krab p.8: Torridon sandstone `T = 1.4 m`, `S = 2.6 m`, `S/T = 1.86`. Cambrian quartzite
  `T = 0.16 m`, `S = 0.29 m`, `S/T = 1.81`. Two rocks, one area. Both agree with Tang's range.

A layered rock therefore has, with two vertical sets and the bed planes [mine]:

```
Jv_bed = 1/T_bed + 2/(r T_bed) = (1 + 2/r) / T_bed        r = 1.8 gives Jv_bed = 2.1 / T_bed
```

The note's McGinnis 2017 ratios (limestone 0.9, chalk 0.77, mudrock 0.17) are not in the fetched set.
`[UNCHECKED: not fetched; the note read it on a course site]` A mudrock value of 0.17 is far from 1.8.

### b.2 Folds and stretching

EF names the drivers: stretching at a joint-normal load, elastic contraction, fluid pressure, and axial loading (pp.11-21).
EF gives no spacing law. Do not invent one from `ln beta`. Use strain only as a switch for saturation [mine].

### b.3 Faults

`[UNCHECKED: Ostermeijer 2020 not fetched]` The note gives `n ~ 70-81 m^-1` near the core, `~25 m^-1` background and a
width of 82 to 122 m. Beck shows that the quarried face can follow an old joint set after the ice turns 64 degrees
(Hooyer and others 2012, cited in Beck p.4). This is not about faults.

### b.4 Unloading

- Sheet joints run parallel to the surface, flat or steep. Removal of overburden and high horizontal stress drive them
  as axial splitting (EF pp.20-21).
- Spacing between sheets grows with depth (EF p.21, Fig. 20). No equation.
- A free surface is above them, so a tensile load normal to the joint is not possible (EF p.21).
- The note's condition (compression times curvature against `ρ g cos(slope)`, Martel 2006) is from memory.
  `[UNCHECKED: not in the fetched set]`

### b.5 Cooling

Columns grow in increments from the cool outside to the hot inside (EF p.15, after DeGraff and Aydin 1987). No fetched
paper gives a column size. See part k for Goehring 2009: `S = Pe κ / v` holds.

### b.6 Frost and heat

```
da/dt = Cc KI^n                     Eppes Eq. 4 (p.12), Charles' law; da/dt crack growth, KI stress intensity
n(<RH>) = m0 - m1 <RH>              m0 = 80.4, m1 = 0.28, <RH> in percent; Oshima granite (Eppes p.10, Table 1)
δT = sqrt(κ Ω)                      κ = 1.5e-6 m^2/s, Ω = 12 h  ->  0.25 m (checked: 0.255 m)
```

Checks: `RH = 10 %` gives `n = 77.6`, and `80 %` gives `58`, as the table says. Other values there: `Kc = 1.7 MPa m^0.5`,
granite tensile strength 10 MPa, `E = 50,600 MPa`, `ν = 0.22`. Rates in dolerite rise 100 to 1000 times from 20 to 75 °C,
wet, at the same stress intensity (Eppes p.6). This is a surface rate for decimetre depths. It gives no joint spacing.

## c. Depth: the shallow layer

CB inverts seismic refraction into an **apparent volumetric fracture density** `Pf`: the fraction of rock volume that is
open, air-filled space (CB pp.11-13).

```
Pf = (Vf / (Vr - Vf)) (Vr/V - 1)          CB Eq. 10; V measured, Vr intact rock, Vf = 0.33 km/s (air)
```

| New Zealand (CB Table 2, p.14) | Surface | Base of upper layer | Below |
|---|---|---|---|
| Fiordland, two-layer (45 surveys) | 0.40 | 0.13 | 0.05 |
| Southern Alps, two-layer (11) | 0.39 | 0.14 | 0.04 |
| Fiordland, one layer (22) | 0.21 at all depths | | |
| Southern Alps, one layer (31) | 0.10 at all depths | | |

- The upper layer is about 7 m deep on average, at most 16 m (Fiordland) and 12 m (Southern Alps) (CB p.8).
- Strong tectonic damage gives **no** shallow layer: 31 of 42 Southern Alps surveys are uniform with depth.
- Above 50 % is probably soil (CB p.14). Surveys at an angle to the joints read low (CB p.12).
- The paper **expects** an exponential fall from surface processes (CB p.15). It does not fit one.
- `Pf` does not convert to `Jv`. The paper says it cannot tell few wide cracks from many small ones (CB p.14).
- Use [mine]: a near-surface erodibility multiplier in a layer of 0 to about 10 m, strongest where the deep rock is intact.
- Topographic stress and its depth (St Clair): `[UNCHECKED: not fetched]`. The note's `s* = σt/(ρ g a)` and 10 to 40 m.

## d. From density to erosion rate and to the steepest wall

### d.1 Cliffs and hillslopes

**Neely** (San Gabriel against San Jacinto, tonalite and granodiorite):

- Fracture density is about 5 times higher in San Gabriel: decimetre against metre spacing (pp.6, 8). The 5x value is
  from DiBiase 2018a.
- Erosion rates in steep rocky basins: 0.2 to 2.2 m/kyr against 0.1 to 0.6 m/kyr. At the same mean slope, 2 to 5 times
  (p.15).
- All-bedrock slope, **extrapolated** to 100 % rock: 49 against 57 degrees (p.15). Cliff cohesion 3 times higher in San
  Jacinto (DiBiase 2018a, cited p.21).
- Bare rock at mean slope 35 degrees: 45 degrees (dense) against 48 degrees (sparse) (p.14). Soil limit `Sc = 45°`.
- The paper's `K` is **soil transport** efficiency (3 times higher in San Gabriel). It is not a stream power `K`.

```
Save = Sc (1/E*) (sqrt(1 + E*^2) - ln(0.5 (1 + sqrt(1 + E*^2))) - 1)      Neely Eq. 1a (p.13)
E*   = 2 E (ρr/ρs) LH / (K Sc)                                            Eq. 1b; LH = 100 m, ρr/ρs = 2
```

**Verdian** (15 cliff and talus pairs, California):

- Talus b-axis median is 42 % larger than the median line spacing. The a-axis is about 2.5 times larger. The c-axis
  median is smaller than the spacing (p.7).
- Other California sites give talus **finer** than the spacing (p.12). Weathering changes size.
- `TP = F50 / E` (Eq. 2): time to remove one block layer. `TR = HW / E` (Eq. 1). `TR/TP = HW / F50` (Eq. 3).
- Fit [mine] to the 10 Sierra pairs in Table 2: `E = 0.245 (F50 / 100 mm)^-1.34` mm/yr, `r^2 = 0.77`, exponent error
  ±0.26. `F50` is 60 to 390 mm. Rock kind and site also differ. This is a test, not a law.

**Hoek-Brown** (HB02 pp.3-5). Stress in MPa, compression positive:

```
σ1' = σ3' + σci (mb σ3'/σci + s)^a                                          (2)
mb  = mi exp((GSI - 100) / (28 - 14 D))                                     (3)
s   = exp((GSI - 100) / (9 - 3 D))                                          (4)
a   = 1/2 + (e^(-GSI/15) - e^(-20/3)) / 6                                   (5)
σc  = σci s^a            σt = -s σci / mb                                   (6), (7)
σ3n = σ3max' / σci
φ'  = asin[ 6 a mb (s + mb σ3n)^(a-1) / (2(1+a)(2+a) + 6 a mb (s + mb σ3n)^(a-1)) ]                  (12)
c'  = σci [(1+2a) s + (1-a) mb σ3n] (s + mb σ3n)^(a-1)
      / ((1+a)(2+a) sqrt(1 + 6 a mb (s + mb σ3n)^(a-1) / ((1+a)(2+a))))                               (13)
σcm = σci (mb + 4s - a (mb - 8s)) (mb/4 + s)^(a-1) / (2 (1+a)(2+a))         (17)
σ3max'/σcm = 0.72 (σcm / (γ H))^-0.91                                       (19), slopes; H = slope height
GSI = 1.5 JCond89 + RQD/2                                                   (HCD Eq. 1, p.4)
```

`D` = blast damage, 0 for natural rock. `γ` = unit weight. `JCond89` = joint surface rating, 0 to 30 (HCD p.9).

Wall height, planar failure (HyL Eq. 8, checked in the last batch):

```
Hc = (4C / (ρ g)) (sin β cos φ) / (1 - cos(β - φ))        β = slope angle
```

**Limits of GSI** (HCD pp.3-4): it needs several close sets, relative to the size of the structure. The paper removes the
intact or very sparsely jointed class. It excludes failure that one structure controls. It gives **no** `Jv` limit.

### d.2 Worked example: granite, wall 500 m [mine]

Assumed, not from a fetched paper: `σci = 150 MPa`, `mi = 32` `[UNCHECKED: from memory]`, `JCond89 = 25` (slightly rough,
slightly weathered) and 10 (slickensided or gouge), `D = 0`, `ρ = 2650`, `g = 9.81`. `β = 36`, RQD = `110 - 2.5 Jv`.

| | `Jv = 0.1` | `Jv = 1` | `Jv = 10` |
|---|---|---|---|
| Spacing per set, three sets `3/Jv` | 30 m | 3 m | 0.3 m |
| Block volume `36/Jv^3` | 36,000 m³ | 36 m³ | 0.036 m³ |
| Block edge | 33 m | 3.3 m | 0.33 m |
| RQD | 100 | 100 | 85 |
| GSI (JCond 25 / 10) | 87.5 / 65 | 87.5 / 65 | 80 / 57.5 |
| `c'` MPa (25 / 10) | 10.4 / 5.7 | 10.4 / 5.7 | 8.1 / 5.0 |
| `φ'` degrees (25 / 10) | 59 / 55 | 59 / 55 | 58 / 53 |
| `Hc` of a vertical wall, m (25 / 10) | 5840 / 2750 | 5840 / 2750 | 4350 / 2280 |
| Does 500 m stand at 90°? | yes | yes | yes |

Hand check, GSI 87.5: `mb = 32 exp(-12.5/28) = 20.5`, `s = exp(-12.5/9) = 0.249`, `a = 0.500`, `σc = 74.9 MPa`,
`γH = 13.0 MPa`, `σcm = 106 MPa`, `σ3max' = 11.3 MPa`.

What this means [mine]:

- The strength chain cannot make Neely's 49 and 57 degrees. Real walls fail on joint planes, block by block, not through
  the rock mass. Do not compute a cliff angle from `Jv` through Hoek-Brown and Culmann.
- `Jv = 0.1` and `Jv = 1` give the same answer. RQD is blind there.
- At `Jv = 0.1` the block (33 m) is 1/15 of the wall. Treat it as outside GSI.
- Better for us: a wall angle from a small table, anchored on Neely (about 49° at decimetre, 57° at metre spacing), and
  toppling by Lamb (last batch) for jointed columns.
- At 2000 m wall height, `c'` rises and `φ'` falls (about 16-19 MPa, 49-51°). Lower gravity (3.72) still stands.
- Retreat rate from the Verdian fit: only `Jv = 10` is in range (line spacing `2/Jv` = 0.2 m): about 0.1 mm/yr. At
  `Jv = 1` and 0.1 the fit would be extrapolation.
- Glacier: at `Jv = 10` expect plucking. At `Jv = 0.1` expect abrasion (d.3).

### d.3 Glaciers

- Krab p.8: quartzite (bed 0.16 m, joints 0.29 m, block 0.013 m³, Schmidt R about 60) is plucked. Sandstone (bed 1.4 m,
  joints 2.6 m, block 9 m³, R about 45) is mainly abraded, with plucking on master joints.
- Two properties differ (hardness and spacing). The paper draws fields, not a threshold. It measured no erosion rate.
- Check [mine]: `Jv = 1/T + 2/S` gives 13.1 and 1.48. `36/Jv^3` gives 0.016 and 11 m³, near the measured blocks.
- Dühnforth 2010 (cited in Beck p.2): outcrops with inherited 10Be average 3.3 m fracture spacing (less erosion). Fully
  reset outcrops average 1.1 m.
- Beck p.4: where isolated, the fracture zones have little effect. Close zones across the ice flow give the most
  quarrying. Ice flow parallel to them cuts furrows and leaves fins.

### d.4 Rivers

- No fetched paper gives `K` as a function of `Jv`. And (Anderson) measured no erosion rates (p.7).
- Abrasion rate scales inversely with tensile strength (Sklar and Dietrich 2001, cited in And p.2).
- The note's `K ∝ strength^-2` and `K ∝ cohesion^-1/2`: `[UNCHECKED: not in the fetched set]`
- Coarse blocks from a thick-bedded layer armour the channel and steepen reaches in weak rock below (And pp.11-13).

## e. Bed thickness and layered cover

Our next step gives each cell its own limestone, shale and sandstone cover thickness.

**What the step can use now:**

1. Keep **unit thickness** (geometry) apart from **bed thickness** `T_bed` (joint spacing). Every law here uses the
   mechanical bed, in millimetres to metres. Do not derive `T_bed` from the unit thickness [mine].
2. Give each rock kind a `T_bed` constant with a spread. Then `Jv_bed = 2.1 / T_bed` [mine, b.1].
3. Give each kind an erodibility rank from that: thick-bedded carbonate resists, thin-bedded sandstone does not
   (And pp.10-11). This is one canyon. It is not a rule that carbonate always wins.
4. Let a resistant layer protect the weaker layer under it with its blocks (And p.12). This fits a sediment-cover term.
5. Block size in carbonate follows bed spacing. In sandstone the short axis of a boulder reflects the bed spacing
   (And pp.12-13). So talus thickness can come from `T_bed`.
6. Flat beds show few bed planes to a gentle channel and many to a steep one (And p.11). Flat layers can therefore hold
   benches and risers [mine].

**Numbers that exist:**

| Rock | Bed or spacing | Source |
|---|---|---|
| Torridon sandstone | bed 1.4 m, joints 2.6 m (medians) | Krab p.8 |
| Cambrian quartzite | bed 0.16 m, joints 0.29 m | Krab p.8 |
| Carbonate and sandstone, New Mexico | beds "centimetres to metres", no table | And p.3 |
| Dolomite, steep / gentle reaches | 2.28 / 1.22 m of trace per m² | And Table 2, p.9 |
| Sandstone, steep / gentle reaches | 7.98 / 0.77 per m | And Table 2, p.9 |
| Ribbon chert, pillow basalt | line spacing 10-24 mm | Verd Table 2 |

And's values are trace length per area (not `Jv`), from few reaches (steep sandstone: 2). **No fetched paper gives a
number for shale.** No fetched paper gives an erodibility ratio between these three rocks.

**Tang for this step:** the `S/T` range 1 to 2.3 and the idea of saturation. **Verdian:** rock kind controls spacing; use
the medians in g as first values for hard rocks. **Anderson:** the ranking, the armour, and the slope effect.

## f. Massive granite

- Tuolumne: one granodiorite (Cathedral Peak) gives a broad meadow in one place and vertical walls beside it (Beck p.1).
- The cause there: **tabular fracture clusters**. Fractures under 1 cm apart, in zones 4 to 40 cm wide and 3 to 100 m
  long (Beck p.2).
- The clusters exist only next to the younger Johnson Granite Porphyry. They formed from fluid released as it
  crystallized (Beck pp.2-3). The porphyry is within 500 m below the meadow (p.3).
- Clusters clump at 10 to 100 m and at kilometre scale (p.3). Low cluster density is 2-5 m spacing, high is under 2 m
  (p.4, Fig. 3 caption).
- The twin pluton (Mono Creek Granite) has few or no clusters and a normal dendritic, U-valley landscape (p.4).
- Sizes: ridges such as Matthes Crest are intact zones between cluster clumps (p.3). The paper gives no size table.
- San Jacinto is "a relatively intact structural block" with fewer faults and metre spacing (Neely p.6).
- Verd calls the Conness Basin granodiorite massive (p.4), and its line-spacing medians are only 0.2 to 0.33 m.
- No fetched paper supports the note's ranked guesses (depth below the roof, grain size, fault lanes).
- Proposal [mine]: background granite `Jv` low. Add clusters only near a younger intrusion. Draw them as strips that
  clump at 10 to 100 m.
- `[UNCHECKED: Huber 1987 not fetched]` for coarse quartz-rich granite being widely jointed, and Birman's "tens,
  hundreds, or thousands of feet".

## g. Data to test against

Verd Table 2 (p.8). Spacing = median line spacing. b = median talus b-axis. E = cliff retreat (Moore and others 2009).

| Site | Rock | Spacing mm | b mm | E mm/yr |
|---|---|---|---|---|
| CB-1, CB-2, CB-3 | granodiorite | 330, 200, 280 | 250, 270, 420 | 0.02, 0.09, 0.05 |
| MT-38, MT-39 | granodiorite | 390, 200 | 575, 570 | 0.09, 0.14 |
| CB-5 | metasediment | 120 | 220 | 0.25 |
| EP-24, EP-25 | andesite | 80, 155 | 150, 200 | 0.31, 0.12 |
| EP-26, EP-28 | basalt | 60, 70 | 55, 100 | 0.68, 0.26 |
| GP-1 | basalt | 77 | 82 | - |
| TP-1, TP-2 | pillow basalt | 10, 10 | 10, 14 | - |
| TP-3, TP-4 | chert | 24, 19 | 27, 26 | - |

Open data: `doi.org/10.5683/SP2/NYGA6T` (Verd), `doi.org/10.5281/zenodo.8370596` (And). We downloaded neither.
Other tests: Neely's basins (d.1), CB's seismic profiles (c), Krab's two rocks (d.3).
## h. Numbers that we would type into code

| Symbol | Value | Unit | Paper | Where |
|---|---|---|---|---|
| random joint spacing | 5 | m | Palm | p.3 |
| `β` block shape | 35-40; 27 for cubes | - | Palm | p.4, Fig. 11 |
| `β = 20 + 7 a3/a1` | - | - | Palm | p.4 |
| RQD | `115 - 3.3 Jv` or `110 - 2.5 Jv` | % | Palm, HCD | p.5; Eqs. 5, 6 |
| GSI | `1.5 JCond89 + RQD/2` | - | HCD | Eq. 1 |
| HB `mb`, `s`, `a` | see d.1 | - | HB02 | Eqs. 3-5 |
| `σ3max'/σcm` slope | `0.72 (σcm/γH)^-0.91` | - | HB02 | Eq. 19 |
| `S/T_bed` | 1.8 (field), 1.0-2.3 (theory, models) | - | Krab, Tang | [mine] from p.8; pp.8, 13 |
| `T_bed` sandstone, quartzite | 1.4; 0.16 | m | Krab | p.8 |
| talus `b / spacing` | 1.42 | - | Verd | p.7 |
| talus shape, granodiorite | `b:a` 0.64, `c:a` 0.35 | - | Verd | p.8 |
| metasediment shape | `b:a` 0.57, `c:a` 0.26 | - | Verd | p.8 |
| shallow layer depth | ~7 mean, 12-16 max | m | CB | p.8 |
| `Pf` surface / deep | 0.40 / 0.05 | volume fraction | CB | Table 2 |
| sparse / dense rock slope | 57 / 49 | degrees | Neely | p.15 |
| cluster zone width, length | 0.04-0.4; 3-100 | m | Beck | p.2 |
| cluster clump scale | 10-100 and ~1000 | m | Beck | p.3 |
| `n = 80.4 - 0.28 RH` | - | - | Eppes | Table 1 |
| thermal depth, day | 0.25 | m | Eppes | Table 1 |

## i. Where the papers disagree with the note, or with each other

**The note:**

1. "Hoek-Brown does not apply below `Jv ~0.1`": HCD gives no such number. The limit is joint spacing against the size of
   the slope.
2. "`+0.2 m^-1` for random joints": Palm adds 0.2 for **each** random joint (`Nr/5`).
3. "Top 7 m holds ~40 % fractures": 40 % is the surface value, not the layer mean. It is open volume, not joints. Only
   two-layer profiles have it. `Jv(z) = Jv_deep + dJv exp(-z/z_s)` has no data behind `dJv`.
4. "El Capitan is the low-density tail (Becker)": Beck does not study El Capitan.
5. Granite: the note's guesses miss the one mechanism that Beck shows (fluid from a younger intrusion).
6. "Glaciers switch between ~3 m and ~1 m (Krab)": Krab gives no switch value. 2.6 m and 0.29 m come with a hardness
   difference. The 3.3 m and 1.1 m are from Dühnforth, not Krab.
7. "b-axis ~1.42x median spacing": true for line spacings of 10 to 390 mm on these cliffs. It is not `1.42/Jv`, and
   we cannot use it for metre blocks without care.
8. "100-1000x faster wet at 75 °C": that is dolerite (Eppes p.6).
9. "K from density" with Neely: Neely's fitted `K` is soil transport. The 5x density and 3x cohesion are DiBiase 2018a.
10. The consumer chain `Jv -> GSI -> c, φ -> Culmann wall`: it gives vertical 500 m walls at every density (d.2). This
    also answers the note's alternative (GSI as the one number): do not use it.

**Inside the papers:**

- HCD Eq. 4 (p.6) prints `RQD = 100 e^{0.1λ} (0.1λ + 1)`. The sign is wrong: at `λ = 10` it gives 544 %. Priest and
  Hudson need `e^{-0.1λ}` (gives 74 %). `[mine]` Never type the printed form.
- Verd Table 2, column `TP`, does not equal `F50/E` (CB-1: table 125,000, text 16,500 yr). Use `F50/E`. The column
  "layers removed" agrees with `F50/E`.
- And: the text gives dolomite 1.51 and 2.34 per m (p.7). Table 2 gives 1.22 and 2.28 (p.9).
- RQD: two different straight lines (1982 and 2005).
- Talus size: coarser than spacing in Verd, finer at other California sites (Verd p.12).
- Tang: the text says spacing is proportional to thickness, and also that the ratio grows with thickness (pp.13, 22).

## j. Missing or not checked

- `[UNCHECKED: not fetched, HTTP 403]` Ostermeijer 2020:
  `https://discovery-pp.ucl.ac.uk/10093504/1/1-s2.0-S0191814119303232-main.pdf`
- St Clair 2015: read later, see part k.
- `[UNCHECKED: not fetched, connection refused twice]` Huber 1987:
  `http://www.yosemite.ca.us/library/geologic_story_of_yosemite/geologic_story_of_yosemite.pdf`
- Goehring 2009 and Slim 2015: read later, see part k.
- `[UNCHECKED: not in the set]` Lamb's columns are in the last brief. Martel 2006, McGinnis 2017, Anderson 2019 (frost
  window -3 to -8 °C), Savage and Brodsky, Cai 2004 (GSI from block volume), Sklar and Dietrich 2001.
- `[UNCHECKED: from memory]` granite `σci` and `mi` in d.2.
- `[UNCHECKED: not derived]` Eppes's full thermal erosion model (Appendices). We checked Eq. 4, Table 1 and `δT` only.
- Still nobody: an open model of joint density from crustal history; a law for granite massiveness.

## k. Added by Opus, 2026-12-24, 23:20: Goehring 2009 and Slim 2015 (the author saved the PDFs)

**Columnar lava (Goehring2009).** `S = Pe κ / v`: column spacing, Péclet number, thermal diffusivity, speed of the cooling front.
- `Pe` = 0.3 ± 0.2 in lava (Columbia River, Staffa, British Columbia), 0.15 ± 0.05 in starch. `κ` of basalt = 6.5e-7 m^2/s.
- Example [mine]: `v` = 0.2 µm/s gives `S` = 1 m. A front that is twice as fast gives half the spacing.
- The speed comes from water that boils in the cracks, so it is not known from the rock. Take the spacing as a range per lava kind [mine].

**Stress from the shape of the ground (Slim2015).** A boundary element model in 2D with one test site (Shale Hills, Pennsylvania, shale).
- Measured in four boreholes on the valley floor: about 30 fractures per metre at 3 m depth, under 2 at 15 m (their Figure 15c). They are counts along a line, corrected for the dip.
- An exponential through these two values has a depth scale of 4.4 m or less [mine]. The research note guessed 5 to 10 m.
- The model expects the opposite trend under ridges. No borehole tests that. The authors call the comparison preliminary.
- `Cmin`, the least cohesion that prevents shear failure, is a proxy for fractures. It is not a fracture density.

**Why some rock is massive: it missed the crusher (Molnar2007).** The paper is an argument with few numbers. It has no law for `K`.
- Claim: tectonics speeds up erosion mostly because it breaks the rock, and less because it lifts it.
- Rock breaks only in the brittle upper crust, about the top 10 to 20 km. Strain of 0.1 near a bent fault is normal; rock fails at about 0.001.
- So two kinds of rock are massive: granite that came in after the last deformation (El Capitan), and deep crust that was soft while it deformed and rose later in quiet times (Western Ghats, Sri Lanka, Guyana Shield).
  High and wet land of that kind still wears slowly.
- Fractures further apart than the tool weaken rock little (drilling tests, their Figure 1). For us the tool is the block that a river can move [mine].
- A block of 1 m needs a rupture of about Mw = -2.4. **The converted text lost the minus sign**; Eqs. 3 and 4 give -2.36.
- In strong strain the smallest faults stop, and slip moves to the large ones. The small blocks stay broken.

**What this means for the planet [mine, not built].** A cell needs its **brittle strain**, not all of its strain.
- Rock at the surface today lay deeper at the time of the last mountain building, by the wear since then. If that was more than about 15 km, it was ductile, and it counts as unbroken.
- We have `last_orogeny_my`, `fold_shortening`, `damage` and `worn_km`. Missing: the wear since the last mountain building. The replay of `tools/cover_replay.py` can give it, or a marker in the next planet.
- It agrees with "basement rock by depth": there deep rock is harder too. Do not count the same thing twice.
- Granite that came in late: the markers know the rock family, but not the age of the granite.

**Cracks near the surface follow the shape of the ground (StClair2015).** `s* = σt / (ρ g a)`: horizontal stress, density, gravity, distance from valley to ridge.
- `s*` under about 1: the cracked layer follows the ground. Over about 1: it is thick under ridges and thin under valleys. Clear for slopes `b/a` over 0.05.
- Sites: `σt` 1, 4.7 and 8.4 MPa give `s*` 0.2, 1.2 and 3.2. The relief is 20 to 40 m, and the layer ends at 10 to 40 m depth.
- With gravity below it, a small planet has a larger `s*`: deeper cracks under its ridges.
- For our cells of 150 m or more, `a` is large and `s*` is small, except where the crust is squeezed hard [mine]. It belongs to the fine levels.
