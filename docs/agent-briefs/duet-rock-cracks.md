# How cracked is the rock, everywhere on a planet?

**Your task: find papers and sketch a method. Do not download PDFs, do not convert them, do not write model code.** We do that on our machine.

## Why

El Capitan stands because it has few cracks. Our planet cannot make it: we know the kind of rock at each place, but not how broken it is. We now need that as a field on the whole sphere, for the 2D erosion first, and for the small 3D patches later.
In your note `2026-12-24-planetgen-3d-patches.md` (Q5) you gave the parts: bed thickness, cooling, strain, and stress from the shape of the ground. You found no open model that computes joint spacing over a region from the history of the crust. **So this brief asks for the pieces to build one, and for the name of this problem in fields that need it:** quarrying, tunnels, dam sites, groundwater, geothermal energy, oil in fractured rock, nuclear waste storage, earthquakes.

## What we have at each place (25 km cells, 5 My steps, 425 My of history)

- Kind of rock, and layers with their thickness (shale, sandstone, limestone, granite, gneiss, lavas).
- `worn_km`: how much rock is gone from above, so how far the rock rose from depth and lost its load.
- Greatest thickness of the crust, and the metamorphic grade at its bottom.
- Damage: how far the crust stretched (ln beta). Shortening and direction of the folds. How often mountains were built there, and when last.
- Distance to old faults, to the seams between pieces of crust, and to volcanoes. Age of the last eruption.
- Climate: rain and temperature (frost). Ice at present, not yet its history.
- On the fine levels: the ground itself, down to about 150 m.

## What we want out of it

One or two numbers per place, that a river, a glacier and a cliff can use: for example **joint spacing in metres** and one main direction. It must give at least these cases without a special rule: massive granite domes, blocky granite beside them, columnar lava, well-bedded limestone, crushed rock along a fault, soft slate that splits.

## Questions, in order of importance

1. **What sets joint spacing, by origin?** Loss of load as rock rises, folding, stretching, cooling, bedding, frost. For each one a simple law with its constants, and the rock property that it needs. How do several sets add up: the smallest spacing, a sum of densities, something else?
2. **Why is some granite massive and the granite beside it not?** What varies between them: size of the body, speed of cooling, depth, magma pulses, later stress? How large are the massive parts (we need their size, to draw them)? Yosemite is the best-known case.
3. **What does the spacing do to erosion?** How much faster does cracked rock wear, for rivers (plucking against abrasion), for glaciers, and for cliffs that fall? Numbers or a law, for a stream-power K and for the steepest angle that a wall keeps. Molnar et al. 2007 is a start, from memory.
4. **From rock classification to strength.** Engineers turn spacing and condition of joints into strength and stable angles (RQD, RMR, GSI, Hoek-Brown, Selby). Which one fits a planet that knows only spacing, rock kind and height of the wall?
5. **Data to test against.** Maps or tables of joint spacing or fracture density over a whole region, best with the rock kind, open to read.

## Limits

A formula per cell, no simulation of single cracks. No number that is fitted by hand for one place. It must hold on other planets: say what changes with gravity and temperature.

## Deliver in one pull request

1. **Entries in `papers/index.yaml`** in the form of the existing ones (`sha256: null`, `status: {marker: todo, brief: todo}`, a direct link to an open-access PDF, tag `rock-joints`). 10 to 15 papers. Do not add again: Slim2015, Goehring2009, LambDietrich2009, Campforts2020. A paper with no open PDF goes into the note with its DOI.
2. **A note of 1 to 2 pages**, `notes/<date>-planetgen-rock-cracks.md`:
   - What this problem is called elsewhere, and the one warning of each field.
   - A table: origin of the joints, law, constants, which of our fields feeds it, and how sure you are.
   - The first field that you would build, in a few lines, with one alternative and the main risk.
   - Papers by question, **read first** for the best 5.
   - What you could not find.
3. The `INDEX.md` line.

Say for each claim whether you read the paper, only its abstract, or remember it. **If joint spacing is the wrong number to carry, say that first, and say which one is better.**
