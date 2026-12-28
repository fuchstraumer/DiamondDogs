# Small 3D patches inside a 2D planet: how do other fields join them?

**Your task: find papers and sketch methods. Do not download PDFs, do not convert them, do not write briefs or model code.** We do that on our machine.

## Why

Our planet wears down on a heightmap: one height per cell, on nested levels from 6 km down to about 150 m. That works for most ground. It cannot make a cliff with ledges and overhangs, a sea arch, a karst tower or a cave.
So we think about a few "hero" patches with real 3D erosion, where the rock and the rivers call for it. The rest of the planet keeps the 2D solver.

We are game developers. More than once the right method had been standard for decades in a field that we never looked at: connected component labelling solved our plate collisions.
**So the most useful answer is the name of the problem in another field, and what that field learned the hard way.**

## The problem, without our words for it

- Outside: a 2D field on a grid. Each column has a height, loose sediment, and a flow of water and sediment to its neighbours.
- Inside: a 3D body of rock (a signed distance field, voxels, or something better), a few km wide, cells of 1 to 20 m.
- The rock is a known function of place in 3D: layers, faults and strength. Both sides read the same function.
- The two sides run at different steps in space (10 to 100 times) and time. We expect one way in per window of time (water, sediment, uplift), and one way back (the ground at the border, sediment that leaves).
- **At the border both must agree on the volume of rock that is gone, to rounding.** We keep a ledger, and it closes today.
- The border itself moves: a cliff can wear back until it reaches the edge of its patch.

## Questions, in order of importance

1. **The seam.** How do others keep mass exact between a coarse and a fine grid, or between a model of depth-averaged columns and a full 3D one? Places to start, from memory and not checked: flux correction between levels in adaptive mesh refinement ("refluxing", Berger and Colella 1989),
   mortar and overset grids, shallow water joined to 3D flow, ice sheets joined to full Stokes models at the grounding line, surface water joined to groundwater, fluid and structure solvers that run apart. Which one looks most like ours, and what goes wrong in it?
2. **When does a place need 3D?** Is there a test from rock, relief and water that says so, in geomorphology or in adaptive methods?
3. **3D erosion that is cheap enough:** cliffs that fall by undercutting, cracks and joints that set the shape of a wall, caves and karst from water that dissolves rock, wind on sandstone. Simple laws, not full mechanics. What do others leave out without harm?
4. **How to store the 3D rock** when only its surface changes: signed distance fields, sparse voxels, layered heightmaps, vector shapes. Which ones keep volume exact, and which lose it quietly (a distance field usually does)?
5. **How cracked the rock is, over a whole region.** El Capitan stands because it has few joints. What sets joint spacing (depth, rock, cooling, folding), as a field that we could compute from the history of the crust?

## Limits

One GPU. A patch may take minutes, once, not per frame. Same input gives the same bytes. No fit by hand for one place.

## Deliver in one pull request

1. **Entries in `papers/index.yaml`**, in the form of the existing ones: `sha256: null`, `status: {marker: todo, brief: todo}`, and in `provenance.url` a **direct link to an open-access PDF** (for arXiv `https://arxiv.org/pdf/<id>`). 12 to 18 papers. Quality before number. A paper with no open PDF goes into the note, with its DOI and why it matters.
2. **A note of 1 to 2 pages**, `notes/<date>-planetgen-3d-patches.md`:
   - First: **what this problem is called elsewhere**, a table of field, name of the method, and the one thing that field would warn us about.
   - Then the papers: question number, one line on what we take from it, **read first** for the best 5.
   - For questions 1 and 4: the method that you would try first, one alternative, and the main risk.
   - What you could not find.
3. The `INDEX.md` line.

Say for each claim whether you read the paper, only its abstract, or remember it. **If the whole idea is wrong (for example, if a finer 2D grid and a carving step after it would do), say that first.**
