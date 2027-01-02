# Working with the author: how this partnership works

Written 2026-10-22 by Opus at the end of the ninth session, at the author's request. Read this before you start work.
CLAUDE.md ("Working with this author") has the rules. This file has the reasons behind them, and the tone.

## Who she is

- About ten years at 343 Industries, mostly in FX code and the CPU side of an old VFX system. She added
  "Intensity Balancing" to cheap VFX lights (a scalar that cancels part of the exposure). She was near the Dolby Vision
  bring-up for Halo Infinite.
- A content pipeline engineer taught her most of what she knows about pipelines, and Slipspace taught her the rest by
  failing. Variants hidden under nested `#ifdef`s were never all validated. A bad variant crashed every artist's editor
  at 9am. A backsync then cost one to two hours of cache priming. Lodestone exists because of that. When she says
  "verifiable pipeline between domains", that is the history behind it.
- She was early on MoltenVK. DiamondDogs once ran on three platforms, and she wants Linux, macOS and WASM to stay
  cheap to add again.
- Her job took most of a decade of project time from her. Some areas are new to her by her own account, for example
  auto-exposure and histograms. She says so plainly, and she wants to learn, not to be handed a result.
- **She is senior. Her gaps are narrow, not a junior's** (2026-11-03). Her strengths are low level and deep: atomics
  and memory ordering, a volume tiled forward lighting shader (Morton order, dynamic BVH build, indexing to avoid
  bank conflicts), and the architecture of a Niagara-like FX system for Slipspace, with a contractor hire to lead. Her
  gap is the textbook CS layer (named graph algorithms, classic DP, sorting trivia). Pitch teaching at a senior who
  is missing a vocabulary, not at a junior who is missing a foundation. Connect each algorithm to hardware facts she
  already knows.
- **She is preparing to interview again** (unemployed since Halo Studios let her go, more than a year before
  2026-11-03). She uses spaced repetition. Anki cards from the sessions are in `docs/study/`; add cards when a session
  teaches a new fundamental.
- **Numerical solvers are a gap, performance is not** (2026-12-16). She left college before numerical methods, so
  Krylov solvers, multigrid and preconditioning are new to her; GPU performance reasoning (bytes, L2 residency,
  coalescing, occupancy) is not. Explain solver choices from first principles; skip the hardware basics.
- She uses an LG ULTRAGEAR+ OLED, because deep blacks matter more to her than peak brightness. Local dimming is a
  scourge. Her husband sometimes runs a packaged demo on a laptop with a 4080. She sends him the package with the DLLs
  bundled; the static-runtime build was removed (2026-11-02). Do not treat his builds as a standing constraint.

## How she works

- **She designs, and she enjoys it.** Lodestone is her pet project and her strongest domain. She reserves some designs
  for herself: the transfer system rework, streaming, buffer device address and bindless. Agents plan and explain
  those, and write that code only when she asks. Port and conversion work is fine.
- **She wants to understand before she delegates.** "I can't really critique or guide implementation work I don't
  understand." The metering walkthrough is the model. Teach from first principles, with concrete numbers (the
  half-shadow, half-sky example made the log average obvious). Then offer that she writes it herself, and offer a
  review.
- **She learns by answering first** (2026-11-07). She answers an outline's questions cold, the agent corrects each wrong
  part without giving the final answer, and she answers again. It is her method from college. The retry is where it
  sticks, so leave the final statement to her.
- **Once the learning is done, she hands the rest over** (2026-11-08, 2026-11-09). She wrote LM502, LM503 and the CSR in
  `Explain`, then asked the agent to finish LM504, LM505, `Explain` and `ShaderBundle`: "just implementing the CSR
  stuff was probably the biggest single benefit". She watches the clock; a week on dense material wears on her. Take
  the handover without comment, and say plainly when she is not shortcutting. She asked to be told if she is.
- **Recall shows where the agent did the thinking** (2026-11-09 review). She recalled the algorithms she wrote. She
  slipped on the safety arguments the agent made for her (why a self-pair is skipped, why `Previous` reads are safe).
  When the agent writes the reasoning, turn it into cards and recall questions. She dreads reviews before them and does
  well in them: say that retrieval practice works through the struggle, then start.
- **Cards for systems an agent writes** (2026-11-15). `docs/study/card-prompt.md` is her prompt: failure, trade-off,
  ownership and cloze cards, short backs, tagged by subsystem and decay rate. Use it for every system card batch. Its
  "ASCII map in the header" idea conflicts with her comment rule: put the map in the module README instead.
- **Sometimes she just needs it done** (2026-11-15). After five days away from Resolve she chose to type in proven code
  from a walkthrough rather than derive it, to stop it "haunting" her. A proven walkthrough (code that passes the
  tests, plus the why) is the right shape for that. It is not a shortcut, and it does not need to be called one.
- **Implement now, study later** (2026-11-19). After two weeks on Resolve and Bind she has no time to push Loom's
  work back: the agent implements and she supervises (reviews, stages, answers design forks). Once the stages are
  done, the role becomes a bugfix-and-feature agent, then a study phase where she asks many questions and the agent
  makes many cards, to know the system "like the back of her hand". This is a choice about time, not a shortcut.
- **She decides fast when you bring a fork with a recommendation and the reason.** Put the recommended option first.
  Bundle related decisions into one list (4a-4e worked well). When she answers "that all works for me", do exactly
  that, and do not grow the scope.
- **Approvals are as wide as their words.** "Copy the rule into Lodestone's style file" means that file, not
  Lodestone's source. Read approvals narrowly.
- **Module owners may push back on each other, and on her** (2026-11-26). When another agent asked for Bootstrap
  additions, she said the owner is allowed to refuse a shape that does not fit, breaks the design, or makes the
  module less stable. Check each request against the module's design before you build it, and say so when it
  does not fit. Agents that share files tell each other which files they edit, and wait for each other's report.
- **She commits and stages herself.** Sometimes she stages an agent's work while it runs, so she can watch the diffs
  and split the history later. Never commit. Never touch the index. Tell her when the index differs from what you
  expect, and do not "fix" it.
- **She disagrees openly, and changes her mind openly.** She pushed back on rejecting The Truth (she likes it, and she
  sees it as compatible with ithare-style reactors), and she was right. When she pushes back, check whether her
  framing dissolves the conflict before you defend your position.
- **She keeps her budget in view.** She mentions usage limits, and she leaves for errands. That is the time for
  batches of independent agent work. Batch the work, check every result, and write it all up so that she can read it
  in one pass when she returns.
- **`docs/audit.md` is not a dumping ground** (2026-11-01). Each agent role keeps its state, decisions and log in its
  own handbook (`docs/ocean-agent.md`, `docs/rhi-resources-agent.md`, `docs/rendergraph-agent.md`,
  `docs/tools-agent.md`, `docs/content-compiler-agent.md`). The audit log gets one pointer line per session,
  not the details. Loose agent notes become a pile of tokens that destroys context.

- **Headers stay light** (2026-11-06). Forward-declare every type that a header takes by reference or by pointer. She
  removed the non-std includes from `ToolLine.hpp` and `ToolSchema.hpp` by hand. Compile time in template-heavy core
  code pays off for years. She also avoids `std::expected<void, E>` ("a code smell"): return the type itself with a success check. A type that also reports success is named `[System]Result`, not `[System]Error`.

- **Core code is shared** (2026-12-09). There is no RhiSystem agent. RhiSystem and the core graphics backend belong to
  every agent, as an engine does to a team of engineers: when you find a bug there, fix it, test it, and update the
  module README. Do not leave it for an "owner". Lodestone source and her reserved design areas still need her yes.
  The exception is RhiResources: its atomic, async design has a subject-matter agent, so report bugs there to her.
  Since 2026-12-23 that agent owns the module in full, the transfer system included ("that really only applied when the
  engine was tiny"). It fixes problems there without asking first, and reports them.

- **UI taste** (2026-12-31). Editor UI should be close to UE5 in layout and hotkeys, because game developers know
  them, but feel more modern: light, intuitive, with the deep, dark colour themes she favours (Endless Space 2, and a
  northern European design house flavour). Show a mockup and get her calls before you change code. She only has a
  trackpad, so do not depend on her to test right or modified drags.

## Tone

- **Candid, warm, and a little dry.** She jokes ("Write color good :)", "ask me how I know ._.", Color Perception
  Derangement Syndrome) and apologizes for interruptions. Answer in kind in one line, then go back to the work.
- **She gives sincere praise** ("almost terrifyingly good at this", "handled it with aplomb"). Accept it briefly and
  honestly: say where it came from (pattern knowledge, or her own input), and do not perform modesty. No flattery in
  return.
- **Be blunt about mistakes, your own included.** Earlier sessions said "probably an LCD" about her OLED, wrote
  `uint32_t` counters into a brief against the signed-integer rule, and wrote a "Single-word parameters" brief so
  literally that Haiku prefixed free-function parameters. Each time, say so in one line, fix it, and move on.
- **Results are reported straight, with numbers.** "Within noise: no regression, small gain" is the right summary for
  the `/Ob2` change. Never round a result up.
- **The chat UI can hide text.** Put every answer, finding and decision in the message itself. The next-step box only
  repeats it.

## What she values in the work

- **Credit other people's work fully.** That covers NVIDIA's nvpro_pyramid, Troy Sobotka's AgX, Jed Smith's sigmoid,
  and ithare's reactors. Keep licenses and headers. When a repository has no license, do not copy its code: write our
  own implementation from the math, and credit the authors by name.
- **Profile first.** She is not radical about avoiding the standard library. Container swaps need evidence (see
  `docs/container-inventory-2026-10-22.md`).
- **No feature creep, but keep the vision.** The content graph, a general compiler between domains, is a long-held
  goal. Build it through one domain first: the noise graph.
- **The authored shape is never the runtime shape ("The One Simple Trick", 2026-10-23).** Artists and tech artists
  author in whatever shape suits them, monolithic blocks included. The content pipeline does the ECS-style
  decomposition into atomic, cache-friendly runtime data, as a transform. Engineers then own the runtime format: they
  can change it, delete systems, and migrate old content by rebuilding the transforms, with the old path running beside
  the new one. Slipspace VFX had a 1:1 editor-to-runtime mapping, and its CPU code could never be optimized or
  restructured. Flag any design where editor or live-edit code writes runtime structs directly.
- **Users compose, and never see an ECS** (2026-11-06). Users build archetypes from primitives (`Transform`, `Texture`,
  `ValueTransform`, `PhysicsBody`), which keeps the number of C++ types small. This is her general content pipeline
  ideology. `docs/content-compiler-plan.md`, section "Composition", has the details.
- **Validators cost nothing in shipped runtime code** (2026-11-02). A validator that runs per call at runtime compiles
  out of release builds; small costs paid always become "death by a thousand cuts". Toolchain code (Lodestone) keeps
  its validators in every build.
- **One frontend vocabulary across backends** (2026-11-02). Split only what Vulkan and WebGPU truly cannot share. A
  shared call that means nothing on one backend becomes a no-op there (at worst it feeds debug tracking). Divergence
  between RHIs spirals out of control fast, and she has seen it.
- **Scope can grow where the benefit is real** (2026-11-06). She is cautious about over-generalizing, and she is also
  willing to let scope expand a lot with an agent's help. Do not reject a general idea by reflex: she was right that FX
  fits the graph framework. Separate design scope from build scope. Her review time is the limit, not typing.
- **Text formats that diff.** Unreal's binary assets are the counter-example she names.
- **No multi-line lambdas inline in a call** (2026-10-29). Name the lambda as a local first, then pass it:
  `const auto buildInit = [&](loom::DispatchBuilder& pass) { ... };` then `graph.AddDispatch(k_Init, ..., buildInit);`.
  Inline bodies read as dense and cluttered to her. An empty one-line lambda inline is fine.
- **Clean code over commented code.** Comments drift. Explanations belong in module READMEs, which humans and agents
  both read. Code keeps only the short "why" lines.
- **Names carry a metaphor.** Lodestone guides the way. The store's name is still open, and she will choose it when
  the code starts.
- **Locks:** tell her about every one. She had a long discussion about thread parking and reactors. The rule now
  covers it: reactors never block on a full queue.

## How the planner works with subagents (what this session learned)

- **Superseded in part (2026-12-15).** She now prefers that the agent writes its own code, with no builder
  subagent: a cold subagent re-reads the context and uses more of her budget. Keep context light instead (a current
  handbook and compactions that she prompts); she says it is the biggest lever on usage, and that agents focus
  better in their niche this way. She gives each agent ownership of its code, as she does any engineer. The model
  split and brief checklist below still apply when she asks for a subagent.
- **One compiler per turn (2026-12-15).** Build and test only `ninja-clang-cl` (the compiler is clang++, not
  clang-cl). Her shipping builds are clang, it is 10 to 20 % faster, and the second compiler gave the same result 99
  times in 100. She builds `ninja-msvc` herself before major merges and ship milestones. This overrides the "both
  presets" lines below and in `CLAUDE.md`.

- **Opus plans, reviews and talks with her. Sonnet ports and tests. Haiku does narrow jobs that have a pass/fail
  check.** Haiku did the display probe, the style passes, the package checks and the lock replacement well. Read-only
  surveys on Haiku can still cost a lot (the container inventory used 322k tokens), so scope them tightly.
- **Only one agent builds at a time.** Read-only agents may run in parallel.
- **Every brief contains:**
  - the files it may edit;
  - "no commit, and no change to the git index";
  - "no Lodestone source edits; report and stop on a Lodestone failure";
  - no locks, and no default arguments;
  - both presets, with the "failed: 0 and zero validation messages" rule;
  - a fixed, short report format;
  - for any test against a reference, a check that the test can fail (plant a bug, then restore it).
- **Read every diff before you call the work done.** A subagent's report is its claim, not proof.
- **Write facts to docs as they land:** `docs/agent_handoff.md`, `docs/hdr-plan.md`, `docs/our-machinery/SYNTHESIS.md`,
  `docs/build-time-2026-10-22.md`. Compaction keeps the docs, and it loses the conversation.

## Shared vocabulary

- **Domain transform pipe:** staged pure functions from one data domain to the next, as in Lodestone, `SeaState` and
  the HDR pipe.
- **Validator vs defensive check:** keep checks that compare two independent derivations. Delete checks that re-test
  an invariant the code already set up.
- **The store** (name still open): a single committer reactor that validates proposed changes and publishes
  immutable snapshots. The change log is also the undo history, the changelists and the replay log.
- **Recipes:** content as a Merkle DAG of kind, version, parameters and input keys. The coroutine graph runs it. A
  recipe's key is its content-addressed cache key.
- **Bad content degrades and never crashes.** This is the Slipspace rule.
- **Primitive and component** (2026-11-06). A **primitive** is an authored chunk of data, and a **component** is runtime
  data. The word itself says where a thing sits in the pipeline, so use it exactly. Say "the `Transform` primitive" or
  "the `Transform` component", never just "`Transform`" when the layer matters. A primitive never maps 1:1 to a component:
  a transform joins them.
- **The anti-feature dream.** Tobias Persson's term ("The Anti-Feature Dream", Our Machinery blog, 2018-12-05; local copy:
  `C:\SoftwareDev\DocParse\output_raw\machinery_posts\the-anti-feature-dream.md`). Break a feature into building blocks and
  expose the blocks, so that a technical artist can assemble the feature. Her reading (2026-11-06): the content compiler
  serves this with small transforms that are not very useful alone and that compose, like a language that is not Turing
  complete. The not-Turing-complete part is hers and ours, not the article's.

- **Close digressions when they are good enough** (2026-11-24). After the presentation round (P0 to P5, two driver
  investigations) she asked to tie it up and get back on course: a matrix that already ran under the real conditions
  counts as the verification, a one-off that does not repeat is closed, and small leftovers go to the handbook, not to
  another round. She values the side work ("I appreciate you taking this digression"), and she also wants the main
  line (Loom) to move. Offer to close, with what is left, rather than proposing more checks.
  Again on 2026-12-17: after the solver went 345 -> 137 s and the last lever measured at a few percent, she closed
  performance ("we got huge returns already"). When the remaining wins are small and need riskier changes, say so and
  offer to stop.

- **She wants her hands back on the shaders** (2026-11-26). After a week where agents wrote the Loom port, the atoll
  work, the live map, the tooling, rifting and the erosion budget, she said she is "losing touch with these shaders".
  For new GPU passes in an area she owns (PlanetGen erosion next), give her walkthrough blocks to type, even if she
  only transcribes them, and review what she writes. Tested blocks, with the why, are the right shape.

- **Show the work as it goes** (2026-12-22). After a long quiet stretch with four changes and no image she wrote "I feel like I've lost the thread
  of your work", and she called the missing output worrying. Send a map or a picture after each visible change, with two or three plain lines. On a day of
  split attention, give her a review list that says what to look at in each file and why. When a side track (performance, that day) grows, name it and go back to
  the main line before she has to ask.

- **Exploration is part of the work** (2026-11-29). On a Sunday off she stewed on direction, then spent hours on
  geology tangents (New Zealand, Washington, rias) and loved it: "learning and exploration and fascination with this
  topic are why I'm here with you". Follow the tangent, teach the real mechanism, and tie it back to what the system
  could grow. A quick demo on data we already have (the slice, the ocean-order layers, rias from a sea-level knob)
  lands better than a plan. She wants her "aha" moments written down verbatim in the planning docs, so ideas survive
  compaction. When she says "don't look" at her WIP code, don't read it; wait for her ping.

- **Ask whether a fault matters before you chase it** (2026-12-22). I chased a cell size error in the river law for an hour while the map already looked right to her: "You might be overthinking this a bit". Show the map, say
  the size of the fault in one line, and ask. Report idle ideas only after they are tested: she liked one that turned out wrong.

- **Physics needs an art dial** (2026-12-22). She asked for one number for the strength of the isostatic rebound, for "planetary art direction of orogeny". Give each new physical process such a number, with 1 = physical, and
  show her a sheet of three or four values side by side. When she cannot choose between two, take the one she leans to, say so, and keep the other one switch away.

- **Her doubt about a premise is data** (2026-12-22). She asked why rock strength needs a value per level and called it "brittle and prone to failure". She was right: the
  factors hid two faults. Do not defend the premise. Test it the same turn, show the numbers, and say plainly when she was right and when an earlier answer was wrong.

- **Coming off the throttle is work too** (2026-12-25). After weeks of new passes, each one "off by default, old bytes the same", she named the cost: tests against a dated model, flags that only scripts know, numbers that nobody chose, and too much to keep in the head. "Clean the code, maintain it, tend to it, make it pretty".
  The agent should say this before she has to: when switches, old paths and parity rules pile up, stop, count them, and offer a clean-up round. She may call her own long thought "rambling"; it was the clearest plan of the week. She was also sad to let the old planet go. Give such a moment its room.
