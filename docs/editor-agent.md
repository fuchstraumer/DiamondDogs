# Editor UI agent: handbook

Rewritten 2026-12-31 by the agent that did the Svarog UI redesign. The earlier handbook (OceanFft's move to EditorUi,
milestone 1) is in git history. This file stores what the code and the READMEs do not: the goals, the live state, the
open items, the traps and the log. Keep it current. Delete a fact when it stops being true.

## 1. Read at the start of every session, and after a compaction

1. `docs/working-relationship.md`, then `CLAUDE.md` and `.github/copilot-instructions.md`.
2. This file.
3. `git status`. She stages and commits herself. Never touch the index.
4. The README of the code you are about to change: `applications/Svarog`, `modules/EditorUi`, `modules/Verity`.

## 2. Goals (her words)

- 2026-12-31, the current target: "landing closer to UE5 would be nice, but maybe something more... modern-feeling too?
  Light, intuitive, but with the deep and dark color theme I favor (Endless Space 2 and that northern-european design
  house flavor inspired)". UE5 because its layout and hotkeys are known to game developers.
- The reader to satisfy is a senior tech artist. She accepted the direction: "Artists would not hunt me for sport if we
  gave them this, now."
- The UI must not make her "narrow my eyes and feel the ghost of a headache to look at or use".
- The 2026-12-15 goal "it must not feel like Unreal or Unity" is older. The UE5 statement replaces it for layout and
  hotkeys. The look is still ours.
- An editor options system is wanted "before too long". The theme choice is its first setting.

Other documents: `docs/editor-ui-direction.md` (the look: principles and components, still good),
`docs/editor-api-spec.md` (decisions E1 to E10 and the module graph).

## 3. House rules

- Write the code yourself. No builder subagent unless she asks.
- Build and test only `ninja-clang-cl`, Debug. A pass is exit 0 and no validation message.
- No commit. No locks without telling her. No default arguments.
- Ask before you launch a windowed app or take the screen, unless she asked for it in that session. She games on the
  same GPU. Stop only the programs that you started, by process id.
- Send her a picture after each visible change. Bring a design fork as one question with a recommendation.
- She has a trackpad only, and reads replies in chat.

## 4. State (2026-12-31)

The redesign is built, tested and **not committed** on `workstream1`. `git status` also lists `third_party/slang/`,
which is not ours: do not use `git add -A`.

- Three themes (Gilded ink is the default, Deep space, Fjord) and Slate, which OceanFft uses.
- UE5 layout: Place, viewport with a tool strip, Outliner over Details, Content and Output log, status bar.
- Icons are lines and curves in `UiControls.cpp`. No icon pack is needed so far.
- Airy by default; `CompactScope` for inspector and list panels.
- She checked nothing by hand yet. The agent clicked through her list with screen control; all of it passed.

### Next task (she said yes, 2026-12-31)

1. **Selection outline in place of the tint.** The tint hides the colour that you edit: a dark red box draws gold.
   Today the flag is `Color.a` of the instance (`SvarogViewport::BuildScene`). First idea, not checked against the
   graph: a second draw of the selected instance, scaled about its centre, front faces culled, in the accent colour.
   All four primitives are convex. Keep the line about the same width in pixels at any distance.
2. **Asset references in Details as a read-only asset name.** A level's `Frame` reference draws as two raw 64-bit
   numbers that a user can edit. `EditorUi` must not depend on Verity, so the drawer belongs in `modules/Verity/ui`.
   Read how `WidgetRegistry` picks a drawer first.

### Open items

| Item | Note |
|---|---|
| Colour swatch | Twice a click showed the tooltip and opened no picker, in a maximised window. Not reproduced later, and the headless tests pass. Cause unknown. |
| Theme choice | Not saved. Do it with the options system. |
| Gizmo | No scale mode, so no R key. No snapping. |
| Saving | **Save view** stores the camera and time of day only. Placed items live in a temporary project that a normal exit deletes. |
| Time of day | Stored, with no visual effect. |
| App host | Svarog copies OceanFft's boot and frame loop. A task card for a shared host was proposed and not started. |
| OceanFft, milestone 2 | The other tabs on EditorUi, presets, session persistence, the NEW/OLD toggle, review items 2, 3, 7 and 13, a token generator in OKLCH. From the earlier handbook; not rechecked since 2026-12-24. |

## 5. Testing the UI

- Targets: `Svarog`, `OceanFft`, `editor_ui_tests`, `verity_ui_tests`, `verity_tests`, `world_types_tests`,
  `noise_lab_tests`, `imgui_module_tests`, `sea_state_tests`, `svarog_camera_tests`.
- Smoke: `Svarog.exe --frames=120`, once more with `--theme=fjord`, and `OceanFft.exe --frames=120`.
- Judge colour at `--paper-white=80`.
- Reproduce an input bug headless first. `test_inspector_color.cpp` and `test_inspector_rows.cpp` show how to click and
  type with no window.

## 6. Traps

- A running Svarog makes the link fail. Stop yours before you build.
- Take a new screenshot after a resize or **Reset layout**. Old coordinates caused a false "colour editing is broken"
  report.
- A gizmo arrow or ring takes the click before the object behind it. This is correct.
- Background clicks do not reach the GLFW client area: you need full control. Release an app lock first.
- A hard stop leaves `svarog_sandbox_*` in `%TEMP%`.
- The repository's files use CRLF. Keep it when a script edits them.
- `foundation` has no graphics dependency. `EditorUi` has no Verity dependency.
- The outliner lists placed items only and drops other selections; `SvarogApp::drawPanels` restores them.

## 7. Log (newest first)

- **2026-12-31.** Svarog redesign and click-through. Fixed: opening a level or frame from Content, the Save and Load
  labels, Reset layout panel sizes. She approved the outline and asset-name changes. This handbook rewritten.
- **2026-12-24.** OceanFft milestone 1 accepted (the earlier handbook).
