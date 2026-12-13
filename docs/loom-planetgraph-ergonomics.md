# Loom ergonomics: what PlanetGraph repeats (input for Loom design)

Written 2026-11-29 by PlanetGen Opus at the author's request. She asked for pattern counts from the largest Loom user
(`applications/PlanetGen/loom/PlanetGraph.cpp`) and suggestions for brevity and ease of use, for agents as well as
for her. **Loom's design is hers.** These are inputs and options, not decisions. Fewer lines means fewer bugs is her
stated goal.

## Size

| File | Lines |
|---|---|
| `PlanetGraph.cpp` | 2,345 |
| `PlanetGraph.hpp` | 501 |
| `PlanetRecord.cpp` | 814 |

One graph: 62 dispatch passes, 3 record passes, 56 pass keys declared in the .cpp, 73 resource keys in the .hpp,
indirect dispatch, 8 erosion substep slots, 6 dump stages, up to 6 record streams on 2 encode queues.

## Counts

| Pattern | Count | Notes |
|---|---|---|
| `seq.AddDispatch(...)` blocks | 51 counted, 62 calls | mean 15.2 lines per block, 775 lines in total |
| `pass.Bind(ep::X, Key)` | 366 | 470 `.Bind(` overall in the file |
| ...binding name == key name | 200 | `pass.Bind(ep::Owners, Owners)` |
| ...binding name == key + `In`/`Out`/`RW` | 125 | `pass.Bind(ep::LowVotesIn, LowVotes)` |
| ...binding name == key + `Words` (variant) | 38 | byte/word variant of the same buffer |
| ...different name | 3 | all `CrustFlagsPackedIn` -> `CrustFlags` |
| `SomeVariants::` binds (variant pairs) | 76 | the byte and word variants both bound to one key |
| `namespace ep = pl::XCS;` | 62 | one per pass |
| `pass.Shader(k_Module, "XCS")` | 62 | string entry name; `k_Module` is always "PlanetLab" |
| pass key name matches entry (`XPass` <-> `XCS`) | 45 of 56 | |
| run policy argument | 60 | 59 `simPolicy`, 1 `renderPolicy` |
| queue argument | 60 | all `k_Queue` (Graphics) |
| dispatch sizes | 62 | `points,1,1` x19; indirect from `LiveDispatch` x9, `CollideDispatch` at offsets x12, `ShardDispatch` x3 |
| hand-kept pass lists | 3 | `AllPassKeys` (121), `SimulationPassKeys` (67), `TelemetryPassKeys` (6) |
| hand-kept resource lists | 1 + 5 | `PersistentCounters` (14); `PlanetGraphImports` repeats 16 names in members, Supply, Update, Reset, Destroy |
| literal key arrays for slots | 9 | erosion substeps (`"Planet.Pass.ErodeRelief.1"` .. `.7`), record streams/panels |

So 99 % of binds (363 of 366) are derivable from names, and every dispatch repeats the same policy and queue.

## What the repetition costs

- **Bugs by drift.** The `PlanetGraphImports` members have the same names as 16 keys. After the 2026-11-29 `k_`
  rename, the bare key names inside its member functions found the members instead (32 sites had to be qualified).
  Five parallel lists of the same 16 names must stay in sync by hand.
- **Silent misses for agents.** The trigger lists (`SimulationPassKeys`, `TelemetryPassKeys`) must name every pass;
  Loom ignores a pass key that the graph does not record, so a pass missing from the list just never runs.
- **Noise for review.** A 15-line block where 8 lines are `Bind(ep::X, X)` hides the 1-2 lines that matter (the
  dispatch size, the odd binding).

## Suggestions, biggest win first (estimates, not measured)

1. **Bind by name.** Given the entry point's reflected bindings, Loom binds each one to the graph key of the same
   name, after stripping a declared suffix set (`In`, `Out`, `RW`) and binding every variant of a variant group
   (`SomeVariants::CrustFlags` and `CrustFlagsWords`) to the one key. Explicit `Bind` overrides stay for the odd case.
   Unmatched or ambiguous names are a Compile diagnostic, and `explain` lists what was auto-bound. Saves ~360 lines
   here. Better still: Lodestone reflects read-only vs read-write access, so the `In` suffix convention is not needed
   for access at all.
2. **Typed entry points.** `seq.AddDispatch<pl::SwapToMajorityCS>(SwapToMajorityPass, ...)`, where the generated
   host header's entry type carries the module and entry name. Removes `namespace ep = ...` and the string in
   `pass.Shader(...)`: ~124 lines, and a typo class. Optionally derive the pass key from the entry name when one
   entry is used once.
3. **Sequence defaults.** `seq.Defaults(policy, queue)` (or a sequence-level policy and queue that passes inherit).
   Removes two arguments from 60 calls; 1 exception overrides.
4. **Trigger and enumerate by sequence.** `graph.Trigger(StepSequence)` triggers every pass of a sequence;
   `graph.Passes()` (or per sequence) enumerates them for timing tools. Deletes the three hand-kept pass lists
   (~200 lines) and the "pass silently never runs" failure.
5. **Indexed keys.** `PassKey::Indexed("Planet.Pass.ErodeRelief", i)` (or keys built at Compile from a base name and
   an index) instead of literal arrays of keys for substep and stream slots: ~80 lines.
6. **Owned persistent buffers with initial data.** `graph.Persistent(key, initialBytes)` with `graph.Reset(key,
   bytes)`, Loom owning the allocation and lifetime. Most of `PlanetGraphImports` (members, Supply, Reset, Destroy)
   goes away, with the drift trap. This touches the Loom/RhiResources boundary, so it is a design question for her.
   A tagged group (`graph.ZeroEachStep({...})`) would also cover `PersistentCounters`.
7. **Dispatch size helpers.** Minor: `pass.DispatchThreadsOver(key)`-style helpers for "one thread per cell" and a
   named indirect slot instead of a raw offset (`CollideDispatch, 24`).

With 1-4 a typical pass becomes 3-4 lines instead of 15:

```cpp
seq.AddDispatch<pl::SwapToMajorityCS>(SwapToMajorityPass, [&](loom::DispatchBuilder& pass)
{
    pass.DispatchThreads(points, 1, 1);
});
```

Rough total if 1-6 existed: `PlanetGraph.cpp` from ~2,350 to ~1,300 lines. Not measured; an estimate from the counts.

## For agents in particular

- Name-driven binding turns the most common agent mistake (bind the wrong buffer, or miss one) into a diagnostic.
- One source of truth per list (the graph itself) removes the "keep N lists in sync" instructions from handbooks.
- Keep the explicit form available and printable (`explain` showing the resolved binds), so a reviewer can still see
  every binding without reading the shader.

## Rendergraph agent's reply (2026-11-29, not reviewed with the author; nothing planned)

- Agrees with 4 (do it first: it fixes a bug class; also make `Trigger` report a key the graph did not record, and
  add pass groups so `ExpectedSimulationPassCount`'s 38/49 can go), 2 (a Lodestone request plus a stub here), 3 (only
  if stated once, explicitly, on the sequence, with per-pass override; no default arguments), 5 (CC-R5 runtime keys
  plus a constexpr family helper) and 7.
- On 1: not implicit. Order builds dependency edges and barriers from binds, so a wrong automatic match adds a real
  dependency nobody wrote. Proposal: an explicit per-pass call that binds each unbound slot to the same-named key,
  unmatched or ambiguous = Compile error; drop the In/Out/RW suffix convention; byte/word variant pairs via
  `SameAs:<root>` tags once the PlanetStep path (and its `Aliased:` tags) is gone. Needs a design session with her.
- 6 is her call (RhiResources transfer boundary).
- Its estimate: 4, 2, 3 and 5 alone remove ~500-600 lines with no new design from her.
