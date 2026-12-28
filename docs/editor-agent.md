# Editor agent: handbook

Rewritten 2026-12-15 by the editor agent, from Claude Duet's brief of the same day. Started 2026-11-26. This file
stores what the other documents do not: the goals, the live state, the open items, the traps, and the log. Keep it
current. Add a fact when you learn it, and delete a fact when it stops being true.

## 0. Goals (the author's words)

- Put OceanFft's panel on the engine editor UI (`modules/EditorUi`), as the first real consumer of that module. Then
  add persistence that survives a restart: sea state presets, graphics settings, and the editor session (camera
  pose, active tab, panel state).
- The editor must be "robust and easy to edit".
- The UI must not make her "narrow my eyes and feel the ghost of a headache to look at or use".
- It must not feel like generic AI-made UI. It must not feel like Unreal or Unity: "functional, but they don't feel
  good to use".
- OceanFft is the test bed: it is stable, self-contained and good to look at. PlanetGen is not a test bed for this
  work.

| The topic | Lives in |
|---|---|
| Decisions E1 to E10, module graph, API spec, roadmap | `docs/editor-api-spec.md` |
| The look: eight principles, components, token structure | `docs/editor-ui-direction.md` |
| The ocean app, and how she works on the ocean | `docs/ocean-agent.md` (sections 2, 3, 7) |
| `Describe<T>`, `TypeInfo`, `ResolvePath`, `SetValue` | `foundation/include/reflect/README.md` |
| Canonical encoding, `JsonSink`, `JsonDecode`, recipe keys | `foundation/include/content/README.md` |
| EditorUi API and conventions | `modules/EditorUi/README.md` |
| ImGui setup today (GLFW + Vulkan, fonts, theme) | `modules/ImGuiModule/include/ImGuiModule.hpp` |

Do not copy those documents here. `docs/audit.md` gets one pointer line per session, not details. Her preference:
no new markdown research or plan files. Update this file and the editor docs above.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. Compare with the log in section 8.
2. Read `CLAUDE.md`, `.github/copilot-instructions.md` (style rules), and `docs/working-relationship.md`.
3. Read this file, then `docs/editor-api-spec.md` and `docs/editor-ui-direction.md`.
4. Run `git status`. She stages and commits during a run. Never touch the git index.
5. Before you edit `applications/OceanFft`, tell her what is uncommitted there. OceanAgent is paused, and its work
   can be in progress.

## 2. House rules for this work

- Do not commit. Do not change the git index.
- One building agent at a time, across all agents.
- Ask before you launch OceanFft or any windowed test. She games on the same GPU.
- Ask before you touch `third_party/imgui`. The one exception is the ImGui update in section 4, step 3.
- No Lodestone source edits. Stub on the DiamondDogs side and add a row to `Lodestone/docs/diamonddogs-requests.md`.
- Build and test only `ninja-clang-cl`, Debug (her decision, 2026-12-15). The name is a misnomer: the compiler is
  clang++. Her shipping builds are clang, it builds 10 to 20 % faster, and a second compiler gave the same result
  99 times in 100. She builds `ninja-msvc` herself before major merges and ship milestones, and fixes divergences
  in one pass then. A pass is exit 0 and zero validation messages (`CLAUDE.md`, "What counts as a pass"). Every new
  test gets a planted-fault proof.
- Judge every color on the composited output (a capture through ColorPipe), not on the constant in the code.
- The ocean shading is hers. This work changes the panel, not how the ocean looks.
- Bring each fork to her as one question with a recommendation. Then do what she picks.
- At each stop: lead with the result and what she must decide, then the build and test results,
  then what you did not verify. Keep it short; details go here.

## 3. Ownership and context

- **The editor agent writes the code itself** (her decision, 2026-12-15). Do not split implementation off to a
  builder subagent: a cold subagent re-reads the context and costs more usage. She gives the agent ownership of its
  code, as she does any engineer.
- **Keep context light.** It is the biggest lever on usage. Keep this file current, and ask her for a compaction at
  each STOP or when the context grows large. After a compaction, start again from section 1.
- A read-only search agent is still fine for a wide sweep whose answer is short.
- The code rules: no locks, no default arguments, no `std::expected<void, E>`, signed `int32_t`/`int64_t` for counts
  and sizes, and the brace and spacing rules from `.github/copilot-instructions.md` and `CLAUDE.md`.

## 4. State and plan (2026-12-15)

| Phase | Scope | State |
|---|---|---|
| 1a | `foundation/reflect`: `TypeInfo` mutation pointers, `UiWidget`, `FieldUiMetadata`, slider-range checks. | Done, committed. |
| 1b | `foundation/content`: `JsonDecode` (envelope, upgraders, lenient decode). `nlohmann::json` stays `PRIVATE`. | Done, committed. |
| 2 | `modules/EditorUi`: `UiTheme`, `UiLayout` (RAII `VBox`/`HBox`/`Grid`/`Card`/`PropertyRow`), `UiControls`, `editor_ui_tests`. | Done, committed. |
| 3a | `EditProposal`, `ProposalBuffer`, `ApplyEditProposal`, `WidgetRegistry`, `Inspector`, `FieldDecorator`, `test_inspector.cpp`. | Built and tested on `ninja-clang-cl` (2026-12-15). |
| 0 | `third_party/imgui` to the docking branch; `IniFilePath`, `MaxUserTextures`, `UiTextureHandle` in `ImGuiModule`. | Approved 2026-12-15. Docking pin done in step 3; the `ImGuiModule` items remain (docking and viewports not turned on). |
| 3b | The ocean panel on EditorUi. | Next after the foundation fixes. |
| 4 | `EditorShell`, Path A split, `PresetStore`, `SessionStore`, snapshot PIE. | Later. |

The OceanFft Loom port is done, so Phases 0, 3b and 4 no longer wait on it. OceanFft is the first consumer. Its
panel today is `OceanPanel` (`applications/OceanFft/OceanLoomUi.cpp`, 647 lines) on the OceanUi widget kit
(`OceanUi.cpp`, 1,544 lines). OceanFft does not link `editor_ui` yet.

### Decided (2026-12-15)

- **ImGui update.** Her yes to change `third_party/imgui` for this update only. The pin is `d4f722d` (master,
  2025-09-18, `1.92.4 WIP`). The target is the `v1.93.1` tag, or `v1.93.1-docking` if she approves Phase 0 first.
- **E2 is settled: a Loom renderer backend of our own.** It replaces `imgui_impl_vulkan`; `imgui_impl_glfw` stays.
  Her reasons: no tonemapping or color conversion of the UI as a special case, and UI work goes through Loom
  directly, not through Record callbacks that must be isolated with care. It also closes ocean-agent open item 9.

### The steps (Duet's brief, 2026-12-15). Stop and report at each STOP.

1. Tidy this handbook. **STOP.** (Done 2026-12-15; she approved it with two changes.)
2. Wire Phase 3a into CMake. Build and test, with a planted-fault proof. (Done 2026-12-15: 13/13; the fault `ResetOptional` routed to emplace fails `ApplyEditProposalSequenceOptionalAndVariantOps`.)
3. Update Dear ImGui (see "Decided"). (Done 2026-12-15 on `v1.93.1-docking`, `144727fad`. #9651: her pick is the
   per-file `/O1` on `imgui_draw.cpp` for cl.exe non-Debug, in `modules/ImGuiModule/CMakeLists.txt`; remove it when
   the pin contains `e2a3de38`. 1-px axis lines moved to `AddLineH`/`AddLineV`; diagonals, circles and 2 px lines
   keep `ImDrawFlags_StrokeLegacy` until step 6. `ScrollbarPadding = Px(1)` in both themes: a 4 px bar with the
   default padding 2 has a 0 px grab, which old ImGui drew by accident. Panel capture at t = 10 s: inside the panel
   max 1 code value; the scrollbar grab is in the same 2 columns but dimmer, 185 to 150; she accepted it.)
   - Read `docs/CHANGELOG.txt` from 1.92.4 to 1.93.1 first.
   - MSVC 19.44 (VS 2022 17.14) and later miscompile `_AddRectTinyRounding()` at /O2 (imgui #9651). The fix is
     `e2a3de38` on master, after 1.93.1. This hits her MSVC milestone builds, not our clang builds. Check the cl
     version on her machines. If it is affected, tell her and propose a pin.
   - 1.92.8 swaps the last two arguments of `AddRect()`, `AddPolyline()` and `PathStroke()`. Define
     `IMGUI_DISABLE_OBSOLETE_FUNCTIONS` so the compiler finds every old call (EditorUi and OceanUi).
   - 1.93.0 changes the stroke model (no +0.5 offset in `AddLine()`). Use `AddLineH()`/`AddLineV()` for hairlines.
     Capture the panel before and after, and show her any visible change.
   - Keep `imgui_impl_vulkan` working until step 4 (1.92.8 moved it to separate image views and samplers).
   - Build and test, `ImGuiTest` included.
   - Found 2026-12-15 (target `v1.93.1-docking`; she approved Phase 0 in the reinit). `e2a3de38` landed today on
     master and is in no tag and not in `origin/docking`. The laptop has MSVC 14.44 and 14.52, both affected.
     Call sites: OceanUi.cpp 21, UiControls.cpp 5, UiLayout.cpp 3. Also check: 1.92.9 turns off
     `LiveEditOnInputScalar` (typed values commit on validate, which changes Preview proposals); 1.92.6 makes
     `BeginPopupContext*(…, 0)` mean right button; `FontDataOwnedByAtlas = false` now keeps the pointer, so font
     data must live until the atlas dies; 1.92.7 `Separator()` has height. `applications/OceanFft` was clean.
4. Loom renderer backend for ImGui (E2). (Built 2026-12-15, at the STOP with captures. `imgui_loom` in
   `modules/ImGuiModule/loom`, the shader in `modules/ImGuiModule/shaders`, Loom `BindArray` with a review bundle in
   `docs/review-queue/loom.md`. ImGuiTest `--backend=loom --capture=100` against the official backend: max 2 code
   values, the UI pixels only. Planted fault (first update rect dropped): max 186. Changes from the design are in
   `modules/ImGuiModule/README.md`: `SetImageData` in place of a staging ring; the composite blends in its shader
   (LM503); the `drawIndirectFirstInstance` need; `SV_VulkanVertexID`; the y flip. OceanFft wiring and the UI-tick
   policy wait until after this STOP.)
   - **Milestone 1 is accepted (2026-12-24).** She accepted STOP C ("meets the acceptance bar"). Open, all small, none urgent (she is on other systems for a while): remove the NEW/OLD toggle and `drawOldSeaStateTab`; her call on scaling the merged Greek range (~8%, glyphs look small next to Inria Sans); Depth slider log vs linear; the milestone 2 list (other six tabs, presets and persistence through `JsonDecode`, review items 2, 3, 7, 13, the OKLCH generator, PlanetGen via `Describe<RunOptions>` from `k_TuningKnobs`, a wave spectrum chart if wanted, the menu bar: File save/load layout and quit, Window reset layout and show/hide panels); discuss her planned improvements on this EditorUi work. Not verified yet: live mouse input on the new rows, MSVC.
   - **Milestone 1, step 3 (2026-12-24, accepted at STOP C).** Greek merge face: Source Sans 3 3.052R (`assets/fonts/Greek/Greek-{Light,Regular,Bold}.ttf`, `SourceSans3-OFL.txt`, credit in the ImGuiModule README); γ σ ω λ Δ render on an 80-nit capture, a little small next to Inria Sans. Sea State tab on the Inspector, behind a NEW/OLD toggle (`OceanPanel::useInspectorSeaState`, default NEW). Items 6, 8, 9, 10, 12, 14 done: `PropertyRow` is the one row layout (clamped label column, ellipsis and tooltip, non-default dot, badge, right-click menu: reset, copy value, copy path); `DrawLitDrag` (relative drag, click-to-type through `io.ConfigDragClickToInputText`, doubles with `NoRoundToFormat`, tint fill, 2 px thumb, cyan ring); groups are small-caps folds with no indent, folded groups last. New `FieldUiMetadata` fields: `Tint`, `Badge`, `Folded`, `Locked`, `NotInInspector`. `Remap` + `RemapRegistry` (in `WidgetRegistry`); Wave order and Swell length remaps in `applications/OceanFft/SeaStateEditor.*`. `ocean.SeaStatePanel` drawer (hero readout and heading rose) through the decorator's user data. OceanUi's BeginTelemetryPanel, EndTelemetryPanel, DrawRestoreMenuButton and DrawPanelSurface removed. editor_ui_tests 22/22, sea_state_tests 10/10 (7 new, each with a planted fault). Captures `step3_before.png`, `step3_after.png`, `step3_after_advanced_open.png`, `step3_greek_zoom.png`. There was no wave spectrum chart to keep.
   - **Milestone 1, steps 1 and 2 (2026-12-24, at STOP B).** FreeType 2.13.3 (`third_party/freetype`, cloned, `.gitmodules` row added, not staged) and imgui_freetype in imgui_module (`IMGUI_ENABLE_FREETYPE`, default hinting). `ImGuiFontSet` is Light, Regular, Bold (Inria Sans Tab), Caption (Regular, +0.75 px tracking), Hero (Saira Tab Medium); Michroma and Blinker are gone. No face in `assets/fonts` has Greek: the merge reads `assets/fonts/Greek/Greek-{Light,Regular,Bold}.ttf` and skips a missing file (her face choice pending). `dd::ui::Frame` + `FrameScope` + `CurrentFrame()` (theme, fonts, data colors, proposal sink, DPI scale, time); widgets take no theme, font or color parameter. `MakeEditorTheme()` has the item 15 tokens; `ApplyImGuiTheme` is the only ImGuiStyle writer (ImGuiModule's and OceanUi's style code removed). `DataColorRegistry` (application fills, `DataColor(name)`, magenta when missing). OceanUi reads tokens and faces from the frame. Shell: docking on, ini in `%LOCALAPPDATA%\DiamondDogs\OceanFft\imgui.ini` (`foundation::io::UserConfigDirectory`), `OceanShell` with a pass-through dockspace, workspace "Ocean" (Details left, her choice; Output log under the scene), `dd::ui::OutputLog` (ring, filter, copy, one-thread assert), `dd::ui::CommandLine` (history) running `agent::RunToolLine`, F focuses the camera at the cursor. OceanFft `--paper-white=<nits>`: captures encode nits/80, so judge UI colors at 80. editor_ui_tests 19/19 (6 new, each with a planted fault).
   - **Milestone 1, step 0 (2026-12-24, at STOP A).** OceanFft draws its UI with imgui_loom into `ocean_loom::k_UiImage`
     (RGBA8, persistent, declared by `RegisterComposite`), and the ColorPipe composite reads it: open item 9 of the
     ocean agent is closed. The Record pass onto the screen is gone. `--ui-backend=official` keeps the official backend
     as a Record pass into the same image, for comparison. `UiTickPolicy` (header-only, `imgui_module_tests` 6/6,
     planted fault proven) runs UI ticks; OceanFft prints `ui:` counts at exit. OceanFft parses its flags with
     `foundation::cli` (her request); the boot flags are a second "Boot" layer so that `Finish` accepts them.
     Captures in `docs/captures/editor-m1`. Not verified: a live mouse session (input and 60 Hz paths), the k_MaxDraws
     cap, MSVC.
   - The 1.92 texture protocol (`ImGuiBackendFlags_RendererHasTextures`): `ImTextureData` as Loom images. The font
     atlas grows at run time, so updates are partial and frequent.
   - `ImTextureID` is the bindless index (the `UiTextureHandle` facade). A scene view in a panel is then an image.
   - Shaders in Slang through Lodestone.
   - Color, recommended: an 8-bit UNORM UI target, blend in the encoded values (no sRGB view), and ColorPipe decodes
     and scales to paper white at the composite. ImGui's anti-aliasing and text weight assume blending in the sRGB
     encoding. Any other way needs captures of both for her first.
   - `ImDrawCallback` user callbacks and the reset-render-state callback.
   - Proof: the official and the Loom backend draw the demo window; compare captures, zero validation
     messages. `ImGuiTest` keeps passing. **STOP.** Show her the captures.
   - **Her decisions (2026-12-15):** a new Loom feature, tightly scoped, with a small texture array (no bindless;
     bindless is the Loom agent's big work). She allows the editor agent to change Loom code. The draw waits on the
     transfer ticket through Loom (Supply with the future), never by a manual wait on the main thread.
   - **Design (2026-12-15), proposed to her:**
     - Buffers need no Loom change. The backend owns a ring of host-visible buffers (vertices, indices, commands,
       count), one set per frame slot, and calls `Graph::Supply(key, ReferenceResource(buffer))` each frame. A set
       is reused only after `LastSubmit()` passes its frame. Growth: make a bigger set, Supply it, free the old
       one after `LastSubmit()`.
     - The draw is one `DrawIndirectCount` (indexed, uint16, `vertexOffset` per command). `firstInstance` is the
       command index; the shader reads `SV_VulkanInstanceID` to get the command record (clip rect, texture index).
       The scissor is a fragment discard against the integer clip rect (same pixels as a hardware scissor).
     - The one Loom feature: `pass.BindArray(name, span<ResourceKey<Image>> elements, ResourceKey<Image> filler)`
       for a `Texture2D[N]` slot. An element that is not Created gets the filler's descriptor and does not stop the
       pass (`PassUse::Optional`: DecideRuns skips it; PlanBarriers plans only recordable rows). Touches the builder,
       Records, Freeze, Bind (count must equal the shader's array count, new LM codes), Uses, DecideRuns,
       PlanBarriers, Realize (`SlotIsSupported`), Tick (descriptor writes per element), loom_tests.
     - Textures: each `ImTextureData` is an imported image key `ImGui.Texture.<i>`, i < 64; `ImTextureID` = i
       (the `UiTextureHandle` facade). WantCreate: CreateImage + upload, Supply. WantUpdates: `CopyBufferToImageRegions`
       for the changed rects, then Supply again with the copy's `GpuWait` (`supplier_wait`). WantDestroy: free after
       `LastSubmit()`. The filler is a 1x1 image.
     - Shader: `assets/shaders/.../ImGuiDraw.slang`, vertex pulling of `ImDrawVert` as five 4-byte fields
       (stride 20). Target `R8G8B8A8_UNORM`, straight alpha blend in encoded values.
     - Callbacks: ResetRenderState and SetSamplerLinear are no-ops; any other user callback asserts.
     - **UI rate, her request (2026-12-15):** ImGui must not run at the engine rate (up to 244 Hz). The UI pass is
       `RunPolicy::OnTrigger` and draws into its own persistent 8-bit UI image; the composite samples that image
       every frame (contents persist because the writer is not EveryFrame). The app runs NewFrame/Render and
       triggers the pass only on a UI tick: on input (mouse move, key, wheel, resize) at once, else at a cap
       (60 Hz proposed) while something animates (an active item, a value that changes), and at a low idle rate
       (proposed 4 Hz, for readouts such as FPS) otherwise. Frames between UI ticks cost no ImGui CPU and no UI
       draw. Captures and the ImGuiTest comparison force a UI tick per frame.
5. Foundation fixes (section 5, items 1 to 14), before EditorUi has callers. Small, tested changes. **STOP.**
6. Token and type pass. Waits on her decisions (section 6). One theme source, the generator, A/B captures of the
   composited output against today's theme, the typeface trial for the digit test. **STOP.**
7. Phase 3b: the ocean panel on EditorUi.
   - Annotate `OceanSettings.reflect.hpp` and `SeaState.reflect.hpp` with `FieldUiMetadata`. Example:
     `FoamSettings.Enabled` is a `uint32_t` with range 0 to 1 and wants a toggle.
   - Register the `ocean.SeaStatePanel` drawer (compass and readouts through `FieldDecorator`).
   - Move each tab (Sea State, Surface, Foam, Physics, Timings, Scene, Debug). The `PanelChanges` flags (sea state,
     atmosphere, foam rebuild) must still fire.
   - Delete the OceanUi widget kit and `ocean::HeaderFontMode`. **STOP.** Ask her to launch it, with before and
     after captures of each tab.
8. Persistence through `JsonDecode`, on the path that `OceanSettings.reflect.hpp` already gives scene commands,
   snapshots and agent tools.
   - Presets: `ocean::SeaState` (atmosphere too if she agrees) in `assets/presets/sea_states/<name>.json`. Save,
     load, a preset list in the panel.
   - Graphics settings fixed at graph build (tonemapper, bloom, sky, async compute, CDLOD) in the user config
     folder. A change that needs a graph rebuild says so in the UI.
   - Session: camera pose, active tab, panel state, paused, time scale. Save on exit and on a timer, load at boot.
   - Tests: round trips, missing fields keep defaults, unknown fields warn, one upgrader. **STOP.**

### Next, after this plan

Phase 0 (docking branch), the Path A split, `EditorShell`, snapshot PIE, the command layer, the graph canvas.

## 5. Open items: the review findings, in order

From the review of 2026-12-13 (Claude Doc "EditorUi review: architecture, feel and code"). Items 1 to 14 are step 5.

Architecture:

1. Theme and fonts go to every call (`DrawArtistSlider(params, value, theme, fonts)`). Add one `ui::Frame` (theme,
   fonts, DPI scale, time, proposal sink), pushed per ImGui frame.
2. `SizeKind::Fit` returns the frame height, not the content height, so content can overflow into the next slot.
   Measure the slot after its content, or cache last frame's size per ID. Assert in Debug on overflow.
3. `SizeSpec::Fixed` and `BoxStyle::Gap{ 6 }` are raw pixels, but theme spacing is `Px()` scaled. Use one design
   unit, scaled once in the solver. Gaps come from the 4/8/12/16 spacing tokens.
4. `UiColors` and `AccentTone` contain ocean and profiler data colors (Wind, Swell, queues). Move data colors to a
   registry that the application fills. Widgets ask by name.
5. Three places set `ImGuiStyle`: `ImGuiModule::ApplyTelemetryTheme`, `dd::ui::ApplyImGuiTheme`, OceanUi. Make
   EditorUi the only one.
6. `Inspector.cpp` `DrawFloat` copies a `Float64` into a `float` before the slider. Keep full precision.
7. Proposal paths are strings that `std::format` builds per field per frame, and index paths shift on a vector
   insert. Keep strings for logs. Resolve with field-index paths built once per type. Coalesce Preview proposals by
   target and path.

Interaction and look:

8. `DrawSliderRowImpl`: the whole row (label and track) is the `SliderBehavior` hit area, so a click on the label
   sets the value. Use relative drag with click-to-type (Blender's model), or limit absolute moves to the track.
9. Bounded floats draw a stacked row (label above track, 34 px); other kinds draw `PropertyRow` (label left). Use
   one row layout for every scalar kind.
10. `DrawStruct` and groups use `CollapsingHeader` plus `Indent`. A section is a small capitals heading and a
    hairline. Collapse at most one level. No indent.
11. `Card(title, theme, AccentTone)` and `BoxStyle::BackgroundColor/BorderColor` take colors. A widget takes no
    color parameter. Remove them.
12. Add reset to the `Describe<T>` default (double-click or context menu), copy value, copy field path, and a mark on
    non-default fields (a brighter label or a dot, not a reset arrow per row).
13. `DrawKeyValue` is draw-list only, so readouts cannot be copied or reached by keyboard. Register an item.
14. `LabelColumnWidth{ 150 }` is fixed and truncates labels. Use a fraction of the panel with a minimum and a
    maximum. Ellipsize, with the full label in the tooltip.

Tokens and type (step 6, after her decisions):

15. Token values in `MakeTelemetryTheme()`, WCAG contrast against the panel, sRGB:

    | Token | Now | Ratio | Proposed | Ratio |
    | --- | --- | --- | --- | --- |
    | Surface | gradient 12,16,22 to 7,10,14 | n/a | flat 20,23,28 | n/a |
    | Value text | 236,241,247 | 16.8:1 | 214,219,226 | 12.9:1 |
    | Label | 152,163,178 | 7.5:1 | 150,158,170 | 6.6:1 |
    | Hint, unit | 108,120,136 | 4.25:1 | 124,133,146 | 4.8:1 |
    | Field rest | white at 14/255 | 1.13:1 | keep the fill, add a 3:1 edge (96,103,114) | 3.2:1 |
    | Slider track | white at 70/255 | 2.4:1 | the edge color | 3.2:1 |
    | Accent | 72,208,232 | 10.4:1 | 110,200,222 | 9.4:1 |

16. Generate the tokens in OKLCH from three inputs (base, accent, contrast), as Linear does. The contrast input is
    also an accessibility and low-luminance setting.
17. Typography: Michroma for titles and the hero readout only (not 9.5 px captions). Values in a face with
    equal-width digits, so a number does not move sideways while it changes.

## 6. Decisions she is making

- **Decided 2026-12-24: the Greek merge face is Source Sans 3** (OFL, Adobe). She approved the download. Put Light, Regular and Bold in `assets/fonts/Greek/` as `Greek-Light.ttf`, `Greek-Regular.ttf`, `Greek-Bold.ttf`, with its OFL text beside them, and credit it in the ImGuiModule README. Later she may pick a new main face from Google Fonts (usable, accessible, distinct, pleasing to her eye).
- She has planned improvements that build on this EditorUi work. Discuss them after STOP C.

Ask at step 6 if they are not recorded here.

- Overlay on the live scene, or full-screen editor views (`docs/editor-ui-direction.md` section 6). This sets scrim
  against solid.
- The token proposal (section 5, item 15): yes, or her own values.
- The typefaces: Blinker or Michroma for titles; the body face.
- Phase 0: the go-ahead to move `third_party/imgui` to the docking branch.
- Whether presets contain atmosphere settings too.

## 7. Traps

- **`foundation` has zero graphics dependencies.** No ImGui, Vulkan or WebGPU header in `foundation`.
- **Recipe key stability.** `Encode` and `MakeRecipeKey` must ignore `FieldMetadata` (`FieldUiMetadata` included)
  and `Describe<T>::UiWidget`. The content-key tests in `foundation_tests` and `known_answer_keys.py` must pass
  unchanged.
- **Keep layout math headless.** `Rect`, `SizeSpec` and the slot solver stay testable in `editor_ui_tests` with no
  Vulkan device.
- **`ImGuiModule` today** sets `IniFilename = nullptr` and sizes its descriptor pool with
  `IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE`. Both change in steps 3 and 4.
- **Build environment.** Run builds from a shell that has run `vcvars64.bat` (Visual Studio 18). Read PowerShell
  exit codes with `$LASTEXITCODE`. The laptop is a new machine and can lack tools; the desktop (BARKBOX) is
  reachable over SSH (`docs/lan-ssh.md`). Its checkout is `C:\SoftwareDev\DiamondDogs`. `git push` over SSH fails
  there (Git Credential Manager has no credential store in an SSH session): bundle the commits, copy them here, and
  push from the laptop.
- **Module names.** `EditorUi` and `EditorShell` (namespaces `dd::ui`, `dd::editor`) are working names. Ask before
  you expose them widely; she may want names with a metaphor.

## 8. Log (one line per session, newest first)

- **2026-12-24.** STOP C accepted; milestone 1 done. Docs updated for compaction.
- **2026-12-24.** Milestone 1 step 3: Source Sans 3 Greek merge, Sea State on the Inspector with lit rows, remaps, folds. At STOP C.
- **2026-12-24.** Milestone 1 steps 1-2: fonts, tokens, ui::Frame, data colors, the docked shell. At STOP B.
- **2026-12-24.** Milestone 1 step 0: OceanFft on imgui_loom through ColorPipe, UiTickPolicy, foundation::cli, the ImGuiTest stress proof (destroy, growth). At STOP A.
- **2026-12-15.** Step 4 to its STOP: Loom `BindArray` (loom_tests 363/363, planted faults), `imgui_loom`, ImGuiTest `--backend`/`--capture`. Clang: ImGuiTest official and loom, capture and `--resize` 240 frames, exit 0, zero validation. Three bugs found by the capture: Loom's y-up viewport, `drawIndirectFirstInstance` off, Slang `SV_VertexID` drops `vertexOffset`.

- **2026-12-15.** Step 3: ImGui at `v1.93.1-docking` (Phase 0 approved). Clang: `editor_ui_tests` 13/13, `foundation_tests` 317/317, `agent_tools_tests` 68/68, ImGuiTest 120 frames and `--resize` clean, OceanFft capture clean. Scratch capture script: `ui_capture.py` (sidecar `McpClient`, `hold_time` 10, `hide_ui` false).

- **2026-12-15.** Step 2: Phase 3a in CMake; added the missing `imgui_internal.h` include in `Inspector.cpp`; `editor_ui_tests` 13/13, `foundation_tests` 317/317 on clang. Pushed BARKBOX's two strata commits through a bundle (its SSH session has no GitHub credentials).
- **2026-12-15.** Rewrote this handbook from Duet's brief: goals, state after the Loom port, review findings as open
  items, ImGui update and E2 decided. Fixed the spec's status line.
- **2026-11-26.** Phase 3a code and `test_inspector.cpp` written, not in CMake, not built (PlanetGen GPU-AV freeze).
- **2026-11-26.** Phase 2: `modules/EditorUi` and `editor_ui_tests` (7/7), green on both presets.
- **2026-11-26.** Phases 1a and 1b with planted-fault proofs; `foundation_tests` 290/290 on both presets.
- **2026-11-24.** Audited reflection, encoding, ImGuiModule, Loom and OceanUi. Locked E1 to E10 in three
  `/grill-me` rounds. Wrote `docs/editor-api-spec.md`.
