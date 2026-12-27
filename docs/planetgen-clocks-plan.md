# Clocks, state and order 9: the transition of the tectonics (Opus, 2026-12-26, proposal)

The author's ideas: decouple the rate of the physics from the rate of what we look at; use the same plumbing to change the order during a run; finish a planet with 10 to 20 My at order 9; edit a planet by hand. This file says how they fit. **She agreed to all of it (2026-12-26, about 14:45): erosion after the last step for now, edits as events, several futures, the order of work at one moment. Opus builds.**

## What is coupled today (read in `SphereRunner.cpp`, measured)

- **Saving still changes the planet.** `SphereScene.cpp` joins the regular surface updates (every 1 My) with the times of the saved frames. Saves at whole My add nothing. Other times add updates. Order 5, 200 My, `tools/tick_test.py`:

  | Saved every | Cells with another height | Land in another place |
  |---|---|---|
  | 5 and 25 My | 0 % | 0 % |
  | 2.5 My | 100 % | 2.2 % |
  | 0.7 My | 100 % | 5.1 % |

  Test C10 uses 5 and 25 My, so it could not see this. The chosen planets were saved every 5 My and are not touched by it.
- **The sim waits for its reader.** Each saved frame is read back, computed and written inside the loop.
- **The time step depends on the length of the run:** it follows the strongest drive of the whole span.
- **No list of the state.** One loop holds buffers, CPU values (heat rifts, live mantle sources, the active flood basalt) and results. Nothing can stop and go on.

## The shape: three clocks, one state

| Clock | Rate | May change the planet |
|---|---|---|
| Physics step | about 0.1 My, from the speed of the crust | yes |
| Slow processes: sea level, basins, plate bending, rifts | every 1 My, a fixed list that nobody else adds to | yes |
| Observers: saved frames, sheets, the editor, checks | whatever they ask for | **never** |

- **State, derived, record.** State is what the next step needs (cell fields, markers, CPU values, time, time step). Derived is computed from it (height, connected ocean, depressions). Records are sums and tables. Only state goes into a checkpoint.
- **An observer gets a copy.** The sim copies the state into a free slot on the GPU and goes on. The observer reads, computes the derived fields and writes or draws on its own time. A viewer may skip a frame when no slot is free. A saved frame may not: then the sim waits.
- **A checkpoint** is one whole state on disk. Computed for order 8: about 0.3 GB of markers and under 0.1 GB of cells.

## A change of order is a checkpoint with a step between

checkpoint at order 8 -> refine -> run at order 9 -> hand over.

- **Cell fields:** the four children keep the sum of the parent (thickness, volcanic crust, fill), with a slope inside that makes no new highs or lows.
- **Markers:** their position is a direction on the sphere, not a cell. So they only need new tiles, and enough of them in each small cell.
- **Not carried:** solver levels, the mesh, all derived fields. The new order builds its own.
- **Watch:** numbers that are counted in cells, and rifts that get narrower with the cell.
- **Cost at order 9,** computed from order 8: 4 times the cells, half the step: about 17 s per My, about 9 GB. Not measured.

## The timeline (her idea, 2026-12-26, worked out by Opus; the fork at its end waits for her)

Her words: "an object that can sit as the core around which things hook themselves and "listen in" to the progression of time in our sim". A run is a span that is used up; each step reports how much time it took; stops may be fractions of the span ("1/3 of the way? Time to increase order").

- **It holds:** the time now, the end, and a list of what is due. Nothing else owns time.
- **Unit: whole years in an int64, not a fraction from 0 to 1.** Rates of the physics are in real time (a torn plate heals in 62.8 My), so a longer run must not stretch them. She writes a stop as a fraction or in My; it becomes a year once, at the start. Whole years add without rounding, so a stop and a resume hit the same moment.
- **Whole My have no meaning any more.** 1 My stays only as the interval of the slow processes.
- **Two kinds of listeners.** One kind changes the planet (slow processes, rifts, a new order, edits): a step gets shorter so that it ends exactly there. The other kind watches (frames, editor, checks): it never moves a step and gets the first state at or after its time, with the true time on it.
- **Each step takes what it can.** Today one step length, from the strongest drive of the whole run, serves all steps. The crust moves far slower most of the time (share of a cell per step, sampled every 5 My):

  | Planet | Steps today | Median / largest | Steps at 0.4 of a cell |
  |---|---|---|---|
  | Volcanic chains | 3412 | 0.16 / 0.26 | 1457 |
  | Rifted plateau | 4378 | 0.23 / 0.37 | 2784 |
  | Long coasts | 4962 | 0.21 / 0.30 | 2639 |
  | Inland sea | 5087 | 0.19 / 0.37 | 2659 |

  An upper limit of the gain: longer steps may need more solver iterations, and the peaks between the samples are not known. It also ends the dependence on the span. It gives other planets, so it is for new ones.
- **Timeline semaphore:** good for "step N is done" without a fence. It carries only numbers that the CPU chose at submit, so the time that a step used comes back in a small buffer beside it.
- **The velocity solve stays led by the CPU for now.** It takes 12 to 18 iterations and about 20 to 25 submits per step. A stop on the GPU with conditional rendering was tried on 2026-12-16 and was slower (solve +14 % at order 7, +72 % at order 8); all round trips together are 7 to 8 ms of a step of 100 ms and more. Indirect dispatches of size zero were not tried; they can win at most those ms.
- **The slow processes** (sea level, ocean, basins) run on the CPU and stop the GPU. They can work on a copy while the GPU goes on, and their result goes in at the NEXT due time, always. Never "when it is ready": then the speed of the CPU would change the planet, the same fault again.
- **Orders on the timeline.** Rough cost for 445 My: all at order 8 about 8 minutes (measured alone, 465 s); order 7 for the first third, 8 to 5/6, 9 for the last sixth about 15 minutes, 10 of them at order 9 (computed). With order 9 for the last 15 My only: about 7 to 8 minutes.
- **A gain that she did not ask for:** the first part is the same run for a preview and for the final planet. So a planet picked at order 7 IS the start of the real one. Today order 6 and 7 of one seed share only 63 to 65 % of the land.
- **Keep it small:** one struct and a list of listeners in the tectonics. No framework for others before a second user is there.

**A GPU that runs free** (her correction: the GPU leads, the CPU follows): the CPU hands over a plan for one interval between two due times, with room for more steps than needed; steps and iterations that are not needed become empty (size zero, or skipped). Fits the timeline. Needs the time on the GPU, the solver's stop on the GPU (tried once, slower, see above) and the slow processes with a fixed delay. Win in ms small; win in shape: no reader or CPU can hold the sim. After the adaptive step.

### Reconciling fast and slow processes (her idea, 2026-12-26)

Her words: "we need to have a rule that states how they fuse their results or reconcile their results at the end of the smallest common shared interval between them". Known in numerics as operator splitting with several rates. Each field gets ONE of four rules, by what it is:

| Kind | Rule | Examples |
|---|---|---|
| Amount | the slow process gives a rate, the steps add it; sums stay exact | thickness, fill, wear, volcanic crust |
| Level | glide from the last value to the new one | sea level, plate bending |
| Map of "is it in" | a share from 0 to 1, and it moves with the crust | basin, ocean, shelf |
| Shared room | all ask from the same state, then all are scaled so that it fits | fill against room, wear against rock |

- **It fits the basin speckle.** The basin map holds for 1 My on the grid. The crust moves 0.6 of a cell in that time in the median, 1.6 for the fastest hundredth (`tools/stale_map.py`, three planets). On gentle ground filled cells are twice as rough where the crust moves fast (21 against 11 m); bare cells do not care (5 to 6 m). On steeper ground there is no such trend, and filled cells are rougher at every speed. So the old map is a part of it, and the hard yes or no at the edge of a basin probably another. Not tested in the program.
- **Her bowl is right for the thickness of the fill:** thick in the middle, thin at the edge. It must not be drawn: a nearly flat top over a bowl gives it. The missing part is the edge, where a cell is all basin (no wear) or no basin (full wear). Rule to test: the share of the cell that lies under the spill level, from the relief around it. That is a smooth step, and its width comes from the ground, not from a dial.
- **A limit at the local relief** would hide the bumps and lose rock, so the sums break. A curve may say who gets how much, never how much there is.
- **No switch in the shader:** the rule of a field is known when the graph is built, so each field gets its pass by kind. `OnTrigger` of Loom fits for the passes at a due time. Curves as float4 (cubic, Horner) are good for dials of art; none is needed here.

**Fork:** does the first version keep today's fixed step (her four planets repeat bit for bit, which proves the new spine), and the adaptive step comes after as its own change? Pick: yes.

## One world, one app (her idea, 2026-12-26; proposal, not decided)

Tectonics commits its result to a "world" state. Climate gives the first kick on the same grid, erosion and climate take turns, and then the last passes make relief, weather, biomes and rock textures. One app, in memory, with files on demand.

- **Today:** five programs (tectonics, patch cut, climate, erosion, start editor). The editor starts the tectonics as a child process. Climate, patch cut and descriptor are libraries already; the main parts of the tectonics and the erosion still sit in their programs.
- **World** = what is committed at the end of a stage: read-only, complete, with a version. The next stage reads it and commits a new one. The running state of a stage (markers, solver) is not in it.
- **Complete is not true yet.** The patch cut builds the rock history of a terrane from every second saved frame (`k_PastFrameStep`, written for frames 5 My apart). So the save interval also changes the rocks (read in the code, not tested). That history must be a listener of the timeline, and part of the world.
- **Memory:** a stage gives its GPU memory back before the next one starts. Order 9 (about 9 GB, computed) and an erosion region (6.9 GB) do not fit on one card together. The world itself is small: under 1 GB at order 9 (computed).
- **Files stay a check:** a stage that starts from the file must give the same bits as one that starts from memory. The small programs stay as thin shells over the libraries, for tests and Python.
- **Stable is true for a part only.** Climate and lakes settle in a few rounds. Erosion never settles, it goes on until the land is flat. So erosion ends at a TIME, and the climate follows it at due times.

## Her answers: yes to all four picks

1. **When does erosion run?** After the last tectonic step with the uplift held (today, pick), or beside the last 10 to 20 My? Beside is truer, but both wear the land, so wear would count twice.
2. **Hand edits:** events on the timeline with a time (pick), or a change of the finished world? As events the sim settles around them, and start + list of edits makes the planet again.
3. **May a checkpoint have several futures?** Yes (pick): "strait open" and "strait closed" from one moment. Each future is named by its recipe.
4. **Due at the same moment:** edits, then a new order, then slow processes, then watchers (pick).

Settled without her, unless she objects: time goes forward only, and back means "load a checkpoint"; no sliver steps, the last two steps before a due time share the rest; watchers never write; whole years.

## Order of work

1. **BUILT 2026-12-26 (not committed; she commits): `Timeline.hpp/.cpp`, continuum README "The timeline", four unit tests, C10 with 2.5 and 0.7 My (the old program fails it, sea level off by 4.3 m).** Still a fixed step in My and frames at the nearest step, so that the chosen planets repeat; whole years come with the adaptive step. **Observers off the physics.** Saves no longer add surface updates. Test: saves every 0.7 My give the same bits as every 5. The chosen planets keep their bits.
   **Proof at order 8:** the timeline program made Rifted plateau again, 34 fields x 90 frames, all the same bits as the chosen planet (`tools/same_planet.py`).
   **A race, found on the way:** a first run of the SAME program, on a card that also ran a test suite, had 19 differences: one cell each, last digit, only in averages over markers (fold direction, fold shortening, warm shelf rock). Two runs of one program differ, so it is a race and not the timeline. Likely cause, not proven: markers are sorted by a hash of their position and then by slot (`TileSortP2G.slang`), the slot comes from an atomic counter, and two markers can have one position (`JitterCellPosition` starts from 32 bits). Fix to try before the checkpoints: break ties by the content of the marker. `tools/field_diff.py`, `tools/race_test.py` (order 6 is too small to show it).
2. **BUILT 2026-12-26 (`d7f194be`), the race of point 1 fixed too; continuum README "Checkpoints". Mantle swells are not state: each step makes them again. The first list, from before the build:** GPU: thickness, volcanic crust, trait, damage, flood basalt, basin fill, strain rate (its memory), ocean state and floor height, plate bending, mantle swells, velocity (start of the next solve), arc budget, sea state, basin targets, lava waiting to be laid, mantle sources; markers with their page table, counts and allocator. CPU: heat under the continents with its last times and rift events, the live mantle sources, the active flood basalt, step and step length. One trap: the end of a run is always a slow update, also when none is due; a run that goes on later must not have had it.
   **State by name, and checkpoints.** Test: stop at 200 My, go on, and get the same bits as one run.
3. **Observers on copies.** Test: with and without a slow viewer, the same bits.
4. **ANSWERED 2026-12-26: the fill makes them, because the basin map is old; see "Forks" below. No rule changed yet.** The ridges on torn coasts (handbook, 2026-12-26). Before order 9, or they come along finer. A checkpoint just before a rift, continued once with and once without basin fill, is the clean test that was not possible until now.
5. **BUILT 2026-12-26 (not committed; she commits): continuum README "A new order during a run", test C13.** **Refine to order 9.** Tests: sums stay the same; the mean of the children is the parent; a planet at rest stays at rest. Then the last 10 to 20 My of one planet at order 8 and 9, side by side.
6. **Edits:** a list of changes (cut a strait, move a coast) that goes in at the checkpoint, before the last steps. The saved planet stays as it is, the result is a new file.

1 is small. 2 is the large one. 3 is not needed for 5 and 6.

## Forks of 2026-12-26, evening (for her)

**1. How often is the basin map made?** Today every 1 My. Measured on Rifted plateau, 387 to 445 My, order 8 (`tools/ridge_slow.py`, `fill_knobs.py`, `fill_sum.py`; sea level, bending and rifts were renewed at the same interval):

| New map every | Knobs on filled ground, per M km2 | Fill on the planet at 445 My, M km3 | Fill in the trough of the torn coast, thousand km3 |
|---|---|---|---|
| 3 My | 5.1 | 23.5 | 370 |
| 1 My (today) | 3.5 | 16.7 | 540 |
| 0.2 My | 0.07 | 12.7 | 32 |
| 0.1 My (each step) | 0.00 | 12.1 | 25 |

So the interval is not only a matter of looks: from one start, a fresh map gives about a quarter less fill in 58 My. Over a whole run the total is not lower (18.1 against 16.7), because it is another planet. Guess, not proven: an old map puts sediment on the wrong cell, the knob dams a pit, and the pit is filled in turn.
Order 9 does not cure it: 4.5 knobs per M km2 of filled ground with a map every 1 My (387 to 445 My at order 9).
Ruled out: the missing wear in basin cells (same coast without fill, with and without that protection: both clean).
- **DECIDED (her, 2026-12-26, evening): 0.2 My for new planets. Built.** At orders 7 and below each step is an update, so C12 no longer sees sea state, basins and bending; check a checkpoint at order 8 with a stop between two updates.
- **Pick: a new map every 0.2 My.** No new rule, only the number, tested. For new planets only; the four chosen ones stay. Cost alone at order 8: 62 -> 91 s for 58 My.
- Or: a map that moves with the crust (the rule "map of is it in" above). Cheaper, but a new rule, not tested.
- Not separated yet: sea level, plate bending and rifts had the short interval too. The basins alone may be enough.

**2. When does order 9 begin?** Pick: the last 15 My (3 minutes). A start before a rift makes the rift itself at 13 km (about 12 minutes from 387 My).
**3. Relief inside wide ranges** does not come from order 9. That stays with the amplification (roadmap).

## Memory at order 9 (her question, 2026-12-26)

About 8 GB measured. From the buffer sizes in the code: matrix blocks and columns 2.0 GB, products for the coarse matrices 0.7 to 1 GB (estimated), marker pool 1.2 GB, vectors of the levels 0.7 GB, vectors of BiCGStab 0.4 GB, the rest about 3 GB. Not urgent, order 10 needs it. Best first:

1. Solver rows only for tiles with crust. Ocean cells never enter the solve, but have rows. About half of the tiles have crust (24,817 of 49,152 at the start).
2. Matrices share memory with transport and marker scratch: they are made again in each step. Loom does this inside a frame; these buffers live over several submits.
3. No column lists on level 0 (52 bytes per cell): the grid is regular.
4. A marker pool that grows with the tiles in use.

## For later, not now

- The erosion needs the same three ideas (one clock for a region, recorded edges, the climate loop). Build it for the tectonics first, and share code only when the second user is there.
- Copy-on-write mapping of a checkpoint would let an edit start from a saved planet without a copy of the file. The author's backlog; nothing here waits for it.
- Who builds it: Opus (her word, 2026-12-26); the reference runs of the erosion wait. `SphereRunner.cpp` (2,038 lines) is also where new tectonic regimes would go, so 1 and 2 should be done before that work starts, or by the same hands.
