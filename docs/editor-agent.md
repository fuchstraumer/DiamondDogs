# Editor agent: handbook

Written 2026-11-26 by the Editor architecture agent (`foundation` reflection/JSON decode extensions, `modules/EditorUi`, and `modules/EditorShell`). This file stores what the other documents do not: the live state, safe work boundaries, open items, traps, and the session log. Keep it current: add a fact when you learn it, and delete a fact when it stops being true.

| The topic | Lives in |
|---|---|
| Locked decisions (E1 to E10), module graph, C++23 API spec, and phased roadmap | `docs/editor-api-spec.md` |
| `Describe<T>`, `TypeInfo`, `ResolvePath`, and `SetValue` | `foundation/include/reflect/README.md` |
| Canonical encoding, `JsonSink`, `JsonWriter`, and recipe keys | `foundation/include/content/README.md` |
| Current ImGui setup (GLFW + Vulkan, fonts, telemetry theme) | `modules/ImGuiModule/include/ImGuiModule.hpp` |
| ContentCompiler kinds and versioning (complementary to JSON schema migration) | `modules/ContentCompiler/README.md` |

Do not copy those documents here. `docs/audit.md` gets one pointer line per session, not details.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. Compare with the log in section 5.
2. Read `CLAUDE.md`, `.github/copilot-instructions.md` (style rules), and `docs/working-relationship.md` (the author and the tone).
3. Read this file.
4. Read `docs/editor-api-spec.md`.
5. Run `git status`. She stages and commits during a run. Never touch the git index.

## 2. Role and delegation model

- **Coordinator role:** Plan, write core public headers and subtle reflection/template code, review every diff line by line, and verify builds and tests on both presets (`ninja-msvc` and `ninja-clang-cl`).
- **Builder subagent:** Implement `.cpp` files, CMake wiring, and unit test suites from tight ASD-STE100 briefs.
- **One building agent at a time.** Read-only research subagents may run in parallel.
- **Every builder brief must state:**
  - exact files the subagent may create or edit;
  - no commit and no change to the git index;
  - no Lodestone source edits;
  - no locks, no default arguments, no `std::expected<void, E>`, signed `int32_t`/`int64_t` for counts and sizes, and Allman brace/spacing rules from `.github/copilot-instructions.md` and `CLAUDE.md`;
  - build and test on both `ninja-msvc` and `ninja-clang-cl` (Debug, exit 0, zero Vulkan validation messages);
  - planted-fault proof for new unit tests (plant a fault, confirm failure, restore, confirm pass).
- **Read every diff before calling work done.** A subagent report is a claim, not proof.

## 3. State (2026-11-26)

Phases 1a, 1b, and 2 are committed/verified green. Phase 3a source and unit-test code is written and statically reviewed, intentionally **not wired into `CMakeLists.txt` and not built yet** so we stay out of Ninja/CMake while PlanetGen GPU-AV debugging runs.

| Phase | Scope | Downstream impact | State |
|---|---|---|---|
| **Phase 1a** | `foundation/reflect`: `TypeInfo` mutation pointers (`ResizeSequence`, `EmplaceOptional`, `ResetOptional`, `EmplaceVariant`), `TypeInfo::UiWidget`, `FieldUiMetadata`, and `CheckStructDescriptor` slider-range validation. | Additive only. `Encode` and recipe keys ignore `FieldMetadata` and `UiWidget`. Zero downstream breakage (`known_answer_keys.py` and `foundation_tests` pass). | Done (2026-11-26) |
| **Phase 1b** | `foundation/content`: `JsonDecode.hpp/.cpp` (`DecodeJsonErased`, `DecodeDocumentErased`, `EncodeDocumentErased`, `SchemaMigration`, `DecodeResult`) + `foundation_tests` coverage. `nlohmann/json` stays `PRIVATE` inside `foundation`. | New files only inside `foundation`. Zero downstream impact. | Done (2026-11-26) |
| **Phase 2** | `modules/EditorUi`: new module (`UiTheme`, RAII `VBox`/`HBox`/`Grid`/`Card`/`PropertyRow` in `UiLayout` using `foundation::SmallVector`, `UiControls`) + headless unit tests (`editor_ui_tests`). | New standalone module. Does not touch `OceanFft`, `ImGuiModule`, or `OceanUi.cpp`. | Done (2026-11-26) |
| **Phase 3a** | `modules/EditorUi`: `EditProposal`, `EditProposalSink`, `ProposalBuffer`, `ApplyEditProposal`, `WidgetRegistry`, `Inspector`, `FieldDecorator` + `test_inspector.cpp`. | Unwired in CMake and unbuilt (frozen until PlanetGen GPU-AV all-clear). | Code written — pending CMake wire & build (2026-11-26) |
| **Phase 0** | Switch `third_party/imgui` to official `docking` branch (single-window docking only) + add `IniFilePath`, `MaxUserTextures`, and `UiTextureHandle` facade to `ImGuiModule`. | Touches `third_party/imgui` and `ImGuiModule` (`ImGuiTest`, `OceanFft`). Wait for author go-ahead before touching `third_party/imgui`. | Deferred |
| **Phase 3b** | Annotate `SeaState.reflect.hpp`, `ExposureSettings`, `FoamSettings`, `ArcballCamera::State`, `OceanGraphicsSettings`, `OceanEditorSession` and wire `"ocean.SeaStatePanel"` drawer. | Touches `applications/OceanFft`. Wait until her `OceanFft -> Loom` port settles. | Deferred |
| **Phase 4** | `modules/EditorShell` + Path A split (`OceanRuntime` + `OceanFft` + `OceanFftEditor`) + `PresetStore`, `SessionStore`, and snapshot-based PIE. | Touches `applications/OceanFft`. Wait until her `OceanFft -> Loom` port settles. | Deferred |

### Downstream-safe work queue (safe right now while she converts `OceanFft` to Loom)

1. ~~**Phase 1a:** Reflection extensions in `Describe.hpp` and `TypeInfo.hpp` + unit tests in `foundation_tests`.~~ Done.
2. ~~**Phase 1b:** JSON decode and versioned document envelope in `JsonDecode.hpp` and `JsonDecode.cpp`.~~ Done.
3. ~~**Phase 2:** Stand up `modules/EditorUi` (`UiTheme`, `UiLayout`, `UiControls`) and `editor_ui_tests`.~~ Done.
4. **Phase 3a (wire & verify next on all-clear):** Add `EditProposal.hpp/.cpp` and `Inspector.hpp/.cpp` to `modules/EditorUi/CMakeLists.txt`, add `test_inspector.cpp` to `tests/unit_tests/editor_ui/CMakeLists.txt`, run planted-fault proof, and verify both `ninja-msvc` and `ninja-clang-cl` Debug builds.

## 4. Open items and traps

- **Do not touch `applications/OceanFft` right now.** She is actively porting `OceanFft` to Loom. Keep all work in `foundation` (additive) and new `modules/EditorUi` until she says `OceanFft` is open.
- **Do not touch `third_party/imgui` without asking.** Switching from `master` to `docking` affects `ImGuiModule` and `OceanFft`. Wait for explicit approval before Phase 0.
- **JSON parser linkage in `foundation`:** Check how `modules/AgentTools/CMakeLists.txt` links `nlohmann::json` (`third_party/json`) before wiring `foundation/CMakeLists.txt`. Keep `nlohmann::json` `PRIVATE` so no `foundation` header includes it.
- **`foundation` has zero graphics dependencies.** Never include ImGui, Vulkan, or WebGPU headers anywhere in `foundation`.
- **Recipe key stability:** `Encode` and `MakeRecipeKey` must continue to ignore `FieldMetadata` (including `FieldUiMetadata`) and `Describe<T>::UiWidget`. Verify existing `foundation_tests` content-key tests pass without modification.
- **ImGui 1.92 WIP quirks:** `ImGuiModule` currently disables `IniFilename` and uses `IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE`. Keep `modules/EditorUi` layout math (`Rect`, `SizeSpec`, `VBox`/`HBox` slot solver) testable headless in `editor_ui_tests` without requiring a Vulkan device.
- **Build environment:** Run Ninja Multi-Config builds for both `ninja-msvc` and `ninja-clang-cl` from a shell with `vcvars64.bat` initialized. Read PowerShell exit codes with `$LASTEXITCODE`.
- **Module naming:** `EditorUi` and `EditorShell` (namespace `dd::ui` / `dd::editor`) are working names. Confirm before exposing them widely if she wants metaphorical names.

## 5. Log

- **2026-11-24.** Audited reflection, content encoding, ImGuiModule, Loom, and OceanUi. Ran three `/grill-me` rounds with the author and locked decisions E1 to E10. Wrote `docs/editor-api-spec.md`.
- **2026-11-26 (Phase 3a, code-only).** Implemented `EditProposal.hpp/.cpp`, `Inspector.hpp/.cpp`, and `tests/unit_tests/editor_ui/test_inspector.cpp`, updated `modules/EditorUi/README.md` and `docs/editor-api-spec.md`. Left `CMakeLists.txt` files untouched and ran zero builds/tests while PlanetGen GPU-AV diagnosis runs.
- **2026-11-26 (Phase 2).** Created `modules/EditorUi` (`UiTheme`, `UiLayout` with `foundation::SmallVector` layout stack/column lists, `UiControls`, `README.md`) and `tests/unit_tests/editor_ui/` (`editor_ui_tests`, 7/7 headless + pure-math tests with planted-fault proof). Both `ninja-msvc` and `ninja-clang-cl` Debug builds pass `editor_ui_tests`, `foundation_tests`, `content_compiler_tests`, `agent_tools_tests`, and `sea_state_tests` (now unblocked on `ninja-msvc`) with exit 0 and zero validation messages. Stopping here for author review before Phase 3a.
- **2026-11-26 (afternoon).** Completed Phase 1a (`Describe.hpp`, `TypeInfo.hpp`, `test_describe.cpp`, `test_type_info.cpp`) and Phase 1b (`JsonDecode.hpp`, `JsonDecode.cpp`, `test_json_decode.cpp`) with planted-fault proofs. Both `ninja-msvc` and `ninja-clang-cl` Debug builds pass `foundation_tests` (290/290), `content_compiler_tests` (55/55), `agent_tools_tests` (68/68), and `known_answer_keys.py` with exit 0 and zero validation messages; `sea_state_tests` passes 17/17 on `ninja-clang-cl` (`ninja-msvc` blocked by pre-existing NUL byte in `../Lodestone/src/compile/impl/SlangReflector.cpp`).
- **2026-11-26.** Created this handbook (`docs/editor-agent.md`) to prepare for context compaction and downstream-safe execution (Phase 1a, Phase 1b, Phase 2, Phase 3a) while the author works on the `OceanFft -> Loom` port.
