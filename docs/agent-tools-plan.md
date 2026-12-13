# Agent tools: plan and decisions

Started 2026-11-04. The goal: replace the text-only `SceneCommands` with a self-describing tool surface for agents.
State, open questions, edge cases and test gaps: `docs/tools-agent.md`.

## Architecture

- Agent <-> MCP over stdio <-> Python sidecar <-> JSON-RPC 2.0 over loopback <-> engine module.
- The sidecar outlives the engine. MCP churn stays out of C++. No embedded scripting language for now.
- About 12 stable MCP tools. Parameters are tree paths (`ocean.sea.WindForce`), not one tool each.
- A socket thread parses JSON (nlohmann, in one source file). The frame thread runs handlers. No locks planned.
- Pixels do not travel in JSON. JSON has no NaN or Infinity, so `pick` returns raw bits beside the value.
- `set` writes runtime structs only until the store exists. Then it proposes changes to the store.

## Decisions

- **Reflection source:** `Describe<T>` only. Never a second registration.
- **Type table:** own `TypeInfo`, not `entt::meta` (2026-11-05, after a benchmark on both compilers). The reason is no
  registration step, not speed. A later system can generate `entt::meta` from `Describe<T>`.
- **Reflection scope:** authored types only. Runtime data reaches agents through a command's described `Reply` struct.
- **Exposure is opt-in:** `Describe<T>` costs nothing until used. `registry.AddObject` exposes one live object.
- **Docs:** field comment and `Doc` both stay, and the checker (step 6) fails on a difference. She agreed 2026-11-05.
- **Range:** the limit that `set` enforces. A slider range is only a hint. She agreed 2026-11-05. Hard and soft limits
  may come later; do not design them now.
- **Descriptor location:** a descriptor goes in its own `<Type>.reflect.hpp`, not in the authoring header. She decided
  2026-11-06: authoring headers stay clean, and later tooling changes only reflection files.

## Sequence

1. Done, staged by her for review: extend the schema (metadata, doc, compile-time checks).
2. Done, staged by her for review: `TypeInfo` tables and lookups.
3. Done 2026-11-05: `content::EncodeErased`, byte-identical to `Encode`.
4. Done 2026-11-05: `reflect::ResolvePath` and `SetValue`, with `ValueResult`. A refused write changes no byte.
5. Done 2026-11-05: `SeaState` descriptor with metadata, `k_SeaStateFields` deleted, `sea` and `print` use the table.
   New target: `sea_state_tests`. Descriptor moved to `SeaState.reflect.hpp` on 2026-11-06.
6. Clang AST checker and scaffold (spike worked on `SeaState`: 15 of 15 fields). Open fork: generate the `.reflect.hpp`
   files from field comments with tags (`@unit`, `@range`), checked in, with a check mode that fails on a stale file.
7. Order changed 2026-11-06, at her choice: the tool path goes before the generator (step 6).
   - 7a. Done 2026-11-06, not committed: `modules/AgentTools` (registry, commands, replies, schemas, `RunToolLine`),
     `content::JsonSink`. `JsonWriter` moved from Loom to `foundation/include/content`. The `sea` command writes through
     the registry. New commands: `camera.get`, `camera.set`, `camera.lookat`, `frame.info`, `frame.wait`.
     New target: `agent_tools_tests`.
   - 7b. Built 2026-11-06, not committed: `ToolServer`, `ToolRpc`, `ToolRequests` in `modules/AgentTools`, sockets in `foundation/include/net`.
     `OceanFft --tool-port=N`. The module README, section "Transport", has the protocol and the reasons.
   - 7c. Built 2026-11-07: `scripts/agent_sidecar`, 12 MCP tools, on the official MCP SDK (`mcp` 2).
   - 7d. Built 2026-11-07: pause, captures (screen, region, pixel), debug views by name. Live shaders not started.
     G-buffer capture is a proposal: `docs/debug-view-capture-proposal.md`.

## Facts found

- MSVC 14.51 evaluates `NaN <= 1.0` and `NaN < 1.0` as true in a constant expression, and false at runtime. Clang is
  correct. `NaN == NaN` is correct on both. `Describe.hpp` works around this.
- `SceneCommands`: 7 of 52 commands are missing from the header's list, and 18 have hand-written parsers.
- `sea` is stricter since step 5. A value outside the limits, NaN or infinity now fails on its script line. The pipe
  clamped most of these silently before. The Depth minimum of 0.1 m is a chosen value, because the pipe has no clamp.
- Found while testing step 5, fixed 2026-11-06 at her request: `WriteImageData` and `WriteBufferData` in
  `UploadBuffer.cpp` advanced `runningSpan` by the cumulative offset on each element, so the advances compounded. From
  `d13e92e0` (2026-11-04). It needed 3 or more elements. New tests in `test_buffers.cpp` and `test_images.cpp` cover it.
- `StagingRingTest.ManyThreadsUploadBuffersAndImagesThroughASmallRing` was flaky in Debug: `EXPECT_GT(StagingRingStalls, 0)`
  depended on timing, and 2 of 60 Debug runs had 0 stalls. She had the check removed 2026-11-06. The timeline test in the
  same file still forces a stall on purpose.
- `mwsrQueue::try_push(T item)` takes its item by value and destroys it when the queue is full. `ToolServer` queues raw
  pointers to avoid this. It holds 63 items through `try_push`, not 64. Not changed in foundation; her call.
- Round trips: `docs/tools-agent.md`, section 4. The socket costs about 20 us. Since the wake (2026-11-07), a tool call takes
  one frame, 4.16 ms at 240 Hz.
- `ToolSocket` moved to `foundation/include/net/Socket.hpp` on 2026-11-06, at her request. No UDP, no non-loopback listener and no
  POSIX source until a user exists. `Poll` reports readiness, so an IOCP path would be a second backend, not a layer on top.
