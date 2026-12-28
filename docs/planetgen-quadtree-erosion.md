# Erosion as a HEALPix quadtree (the author's idea, 2026-12-22)

Her words: "we should almost maybe be doing a quadtree-like approach to the erosion levels? This is actually somewhat trivial on HEALPix grids too.
We can use the very first grid - the one going between the HEALPix resolution and our first coarse erosion and drainage routing pass - to run
amplification. Or we can find ways to add amplification and breakup slightly between each level *while still having working hydrology!*"
And: "in terms of 'erosion breakup', I mean very broad noise-based bias on erosion strength - which we can also tune further soon, as Neon has been
working herself on a highly refined climate model". (Climate: seasons and monsoons, and a tileable downsample pass for local climate at high resolution.)

This is decision LD8 of `planetgen-architecture.md` ("Raster patches now, HEALPix tiles later"). LD9 there already asks that a parent is the mean of its four children.

## Shape (Opus's proposal, not decided)

- **Root: the whole planet, not a patch.** Order 10 = 6.4 km cells = 12 faces of 1024 x 1024 = 12.6 M cells, 21 times one level of today. Every river then ends in
  a real sea and the root has no border at all. Estimate from today's 32 ms per step: about 6 min for 500 steps, about 2.5 GB of buffers. Not measured.
- **Nodes:** each lower level is a nested tile that takes border heights, water and sediment through time from its parent (this works today), plus its own inputs.
- **Zoom 4 per level:** order 10 / 12 / 14 / 16 = 6.4 km / 1.6 km / 400 m / 100 m. Tiles of 768 x 768 for the whole planet: 21 / 341 / 5,461 / 87,381. So the root is
  always complete, order 12 can be (about 1.5 h, less without ocean), and the rest is made where somebody looks: 3 tiles, about a minute.
- **Each level adds only the wavelengths that it is the first to resolve** (about 4 to 16 of its cells), as noise on rock strength and uplift, a function of the
  position on the sphere. Never on the height after the start: then the solver routes the water itself, and hydrology cannot break. The mean over
  each parent cell stays 1, so the parent stays true. The folds of today's amplification (10 to 35 km) split the same way: over 25 km in the root, the rest one level down.
- **The gap from 25 km (planet, order 8) to 6.4 km is where coast breakup belongs:** the ocean mask has the stair steps of the order 8 cells today.
- **Climate from Neon per level**: mean precipitation, temperature, and how much of the rain comes in floods (that sets erosion strength). It replaces the FFT rain, which needs a flat patch.

## Hard parts

1. **Cells are not square.** Longest over shortest stretch: 1.14 median (1.33 worst) on the 4 equatorial faces, 1.40 median (2.38 near a pole) on the 8 polar faces; corner angles 55 to
   99 degrees. Every pass that uses a distance or a slope needs the distances of its own cell. The area is equal everywhere, so the mass balance is safe.
   Diffusion needs the full metric. Our test site: face 1, stretch 1.05, and the whole 3,840 km parent patch lies on that one face.
2. **Face edges and corners.** Neighbours turn at a face edge, and 8 corners have 7 neighbours. The GPU passes, the lake solver and the flood all need it (padding by copy).
3. **Two sister tiles must agree on their shared edge** (where a river crosses, and its height). Options: (a) color the tiles in 4 groups; a later group takes the finished edge of
   its neighbour as its border. Does not depend on the order of viewing, costs more tiles for one view; (b) overlap and blend: simple, breaks rivers a little. Pick: (a).
4. ~~K per level needs a calibration.~~ One K for every cell size (erosion README). Checked at 5 km cells on 2026-12-22: good to about 12 % of the wear in the test patch, less exact on high plateaus.

## Evidence

- `runs/parent_eroded.png`: a level that sees far enough changes the map (a river of 1.9 M km2 fills the foredeep; today's L0 has a sea arm there).
- `runs/parent_breakup.png` (2026-12-22, first test of the breakup): noise of 60 to 500 km on K only, typical factor 1.4 and 2. 0 stuck cells, 0 ledger breaks. Local relief +18 % and +34 %.
  The land mean fell 8 % and 26 %, although the mean of 1 / K was kept. Two reasons: rivers find the soft rock (K weighted by river power went up 20 % and 105 %), and the land is far from steady state.
  **Her question: is this the missing isostatic rebound? Mostly yes, as the reason why it is so large:** with 82 % rebound added afterwards, the drops are 1.5 % and
  4.7 % (Airy; 1.7 % and 5.7 % with 100 km smoothing). That is the best case, because rebounded rock erodes again. The run without noise loses 1,099 m of land on average in 7.5 My, and rebound
  would return about 900 m. So rebound belongs in the parent or root level, before we tune the noise. Check first that the planet's U does not hold part of it. Tools: `tools/k_noise.py`, `tools/breakup_sheet.py`.

## Order (proposal)

(1) Done 2026-12-22 (`--parent-dir`, `ConnectToParent`): the parent patch drives L0 on today's square grid. (2) Done 2026-12-22: isostatic rebound; each level rises for its own erosion. (3) Breakup and amplification
per level as noise on K and U. (4) HEALPix root for the whole planet (cell metric, face edges). (5) Nested tiles with agreed edges. (6) Neon's climate per level (her brief: seasonal energy
balance with monsoons, ocean gyres, moisture; a coarse solve and a fine downsample; mailbox #92).
