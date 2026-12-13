# Input agent: progress log

This file belongs to the input agent. The plan is `docs/input-plan.md`. Newest entries go at the bottom.

## Standing rules from the author

- The module is `modules/InputSystem` (full name, to match `PlatformSystem`).
- **Do not connect InputSystem to existing systems** (PlatformSystem, ImGuiModule, OceanFft, any app) until she
  gives explicit permission. Adding the module and its test target to the CMake build is not a connection: it adds
  one `add_subdirectory` line in `modules/CMakeLists.txt` and one in `tests/unit_tests/CMakeLists.txt`.
- Write progress here, not in `docs/audit.md`.
- Send build and port work to Sonnet, narrow checks to Haiku. Opus plans, reviews diffs, and talks with her.

## Decisions (2026-11-01)

She accepted all six decisions in `docs/input-plan.md` section 6, with the module renamed to `InputSystem`.
Namespace: `input` (my choice; tell her if she wants another).

Phase 1 scope without connections: steps 1, 3 and 4 of plan section 7 (types, frame assembly, recorder and
`input_system_tests`). Step 2 (the GLFW source) changes PlatformSystem, and steps 5 and 6 change OceanFft and
PlatformSystem, so they wait for her permission.

Design details fixed in the Sonnet brief:

- `ControlId : uint16_t`. Keyboard values are the USB HID usage (page 0x07) itself, so 0 = `Invalid` matches HID
  "reserved". Mouse controls start at 0x0100, gamepad controls at 0x0200. `k_ControlCount = 0x0300`.
- Control names: W3C UI Events `code` strings for keys (`KeyW`, `Digit1`, `ArrowLeft`), `Mouse*` and `Gamepad*`
  for the others.
- `InputEvent` is 32 bytes, POD, `static_assert`ed.
- `FrameAssembler` updates the control state on each `Append`, in arrival order, so the state stays correct even
  when the event list is full. A full list folds adjacent motion events and counts the drops.
- Focus loss synthesizes a release for every held control, flagged `Synthesized`.
- Recorder: JSON Lines, hand-written, no dependency on Loom.

## Log

### 2026-11-01

- Survey and plan written (`docs/input-plan.md`).
- Dispatched Sonnet to build phase 1 (types, frame assembly, recorder, tests). Haiku check of the key table
  against Chromium's `dom_code_data.inc` follows the build.

### 2026-11-01, phase 1 landed (uncommitted, unstaged)

What exists: `modules/InputSystem` (CMake target `input_system`): `InputTypes`, `InputFrame` (`FrameAssembler`),
`InputLog`, an internal `src/ControlNameTable.hpp` (two sorted tables, order checked by `static_assert`), and a
README. `tests/unit_tests/input_system` (target `input_system_tests`, 34 tests). Two `add_subdirectory` lines.
Nothing else in the engine includes or links it.

Verification:
- I ran `input_system_tests` myself from both build trees: 34 passed, exit 0, on ninja-msvc and ninja-clang-cl.
- Sonnet planted two bugs (removed the key-repeat check; fixed-3 float formatting). The related tests failed, and
  it restored both.
- I read every source file. I checked the HID values in `InputTypes.hpp` by hand against HID usage page 0x07. All
  match. I skipped the Haiku cross-check to save the 5-hour budget; run it later if wanted.
- Sonnet's report said someone staged the module files. `git status` shows them untracked and nothing staged. The
  claim was wrong.

Key table notes:
- 0x32 (Non-US `#`) has no own name: W3C maps it to `Backslash`. The sources must map 0x32 to `Backslash` (0x31).
- 0x66 (Power) and 0x88 (W3C `KanaMode`) are not in the enum. Add them when a source needs them.

Answers to Sonnet's open questions (my calls; tell the author if she disagrees):
1. `HasFocus` starts true. Keep it. Each source must post its real focus state at startup (GLFW:
   `glfwGetWindowAttrib(GLFW_FOCUSED)`).
2. `AxisDelta` uses X only: one control per axis (MouseX, MouseY, WheelX, WheelY). Y stays 0. Correct as built.
3. Text and event drops share `DroppedEventCount`, and one Text event can count twice. Split into
   `DroppedEventCount` and `DroppedTextCount`. Small follow-up.
4. `LastChangeNs` moves on button edges only. Correct for now: the action layer owns actuation thresholds and
   their timing for analog controls.

Review findings, all minor, none fixed yet:
- `ReadInputLog` does not reserve. Count the `\n` first and reserve once.
- A control inside the space but without a name writes as `"Invalid"`, so it does not round-trip. Sources emit only
  named controls, so this is latent.
- `ApplyToState` has a two-statement `case` (CursorPosition). The switch rule asks for a named function.
- The README and module comment say "no platform source yet". Keep that true until step 2.

Waiting on the author: permission for step 2 (GLFW source inside PlatformSystem) and steps 5 and 6.

### 2026-11-02, review findings fixed (uncommitted, unstaged)

She approved the four fixes. Sonnet made them; I read the diff and ran the tests.

- `InputFrame::DroppedTextCount()` is new. Text overflow counts only there. A Text event on a full event list counts
  once in `DroppedEventCount`.
- `ReadInputLog` counts the lines and reserves once.
- Log control field: a named control writes as a quoted name; a nonzero control without a name writes as a bare
  decimal integer (`"control":50`). The reader takes either. A quoted unknown name gives `UnknownControl`; an integer
  outside 0 .. 767 gives `MalformedNumber`; an unquoted word gives `MalformedLine`. "Has a name" means
  `ParseControlId(ToString(c)) == c`.
- `ApplyCursorPosition` is a private member, so every `case` in `ApplyToState` is one line.

Verification: 40 tests, exit 0, on ninja-msvc and ninja-clang-cl (I ran both). Planted bugs (text drop also counted
as an event drop; unnamed controls written as "Invalid") made the new tests fail, and Sonnet restored both.
Index unchanged: all six changed files show as unstaged modifications.

Still waiting on the author: permission for step 2 and steps 5 and 6.

### 2026-11-02, style rules and step 2 (GLFW source)

Style rules from the author, now in `.github/copilot-instructions.md` and `CLAUDE.md`: private member functions
are camelCase; a `case` that does more than return a value puts label, statement and `break` on separate lines.

Her commit 795098dd changed `releaseHeldControls` to call `storeEvent(release)` instead of `Append(release)`. The
synthesized release then never updates the control state, and
`FrameAssembler.FocusLossReleasesEveryHeldControlWithSynthesizedEvents` fails on both presets (39/40). Proposed fix:
`applyButtonUp(release); storeEvent(release);`. Not applied: her code, her call.

Step 2 (she approved it), Sonnet built it, I reviewed the diff:
- `PlatformSystem/src/GlfwInputTranslation.{hpp,cpp}`: GLFW key, mouse button and mods to `ControlId` and
  `ModifierFlags`. `GLFW_KEY_WORLD_1` and `WORLD_2` both map to `IntlBackslash`: Win32 GLFW reports the ISO key
  (scancode 0x56) as WORLD_2 (`win32_init.c:226`), X11 and macOS as WORLD_1.
- `PlatformSystem/src/GlfwInputSource.{hpp,cpp}`: owned by `PlatformSystemImpl`. Cursor in framebuffer pixels,
  MouseX/MouseY deltas with no delta on the first move after construction, focus gain or cursor enter. Zero
  components are skipped. WheelX is negated, because GLFW inverts the Win32 horizontal wheel
  (`win32_window.c:984`); WheelX is positive to the right.
- Seven callbacks installed at window creation. ImGuiTest and OceanFft pass `InstallInputCallbacks = true`
  positionally, so imgui_impl_glfw installs later and chains ours. (Sonnet's report said otherwise; it read only
  the default.)
- Public: `PlatformWindowSystem::SetInputAssembler(input::FrameAssembler*)`. `input_system` links PRIVATE; the
  header forward-declares. No application calls it.
- Old listener API untouched (step 6).

Verification: `platform_system_tests` 49/49 exit 0 on both presets (I ran both). Sonnet ran TriangleTest and
ImGuiTest with `--frames=120 --resize`, exit 0, no validation messages, both presets. Planted bugs (Right/Middle
swap, no first-move baseline) failed the new tests and were restored.

Unrelated working-tree changes seen: `modules/Loom/src/order/OrderedGraph.{cpp,hpp}`. Not from this agent.

Focus-loss fix applied on her approval: `releaseHeldControls` now calls `applyButtonUp(release)` then
`storeEvent(release)`. `input_system_tests` 40/40, exit 0, on both presets.

Next: step 5 (OceanFft camera on `InputFrame`) and step 6 wait for her permission.

### 2026-11-02, steps 5 and 6 (she approved "as you see fit")

Step 5: `OceanScene` owns `input::FrameAssembler` (1024 events, 256 code points). `Initialize` connects it;
`Destroy` disconnects it first, before the `setup` guard (a throwing `Initialize` must not leave a dangling
pointer). `update()` calls `FinishFrame` at the top and `StartFrame` at the end. `updateCamera(input)` keeps the
`WantCaptureMouse` return and reads MouseLeft/Right/Middle `Down`, MouseX/MouseY/WheelY `Delta`. When
`acquireImage` fails, `update()` does not run and events carry into the next frame (up to the cap).

Step 6 scope (my call): no window bus yet, because nothing consumes drop or DPI. Deleted the seven input listeners,
their delegates, `Events::` structs and dead GLFW callbacks (with the Alt+F4 code), and `GetMouseButton`,
`Get/SetInputMode`. Kept resize and close listeners and `Get/SetWindowAttribute`. The close listener already fires:
`PlatformSystemImpl::Update()` calls it by hand. New test `ResizeAndCloseListeners` replaces a test whose checks
were all `>= 0`.

Verification: I ran `platform_system_tests` 48/48 and `input_system_tests` 40/40 on both presets. Sonnet ran
TriangleTest and ImGuiTest `--frames=120 --resize` and `OceanFft --frames=120`: exit 0, no validation messages,
both presets. Planted bug (no close callback call in `Update()`) failed two tests; restored. Not tested: real mouse
input on the camera. She must drag, pan and scroll once.

Static package: not built. Lodestone request E5 (open, 2026-11-02): the isolated SPIRV-Tools build ignores the
parent's `/MT`, so `lodestone_cooker_console.exe` fails with LNK2038. Not caused by this change.

Close path fixed (her approval, 2026-11-02): `PlatformSystemImpl::Update()` no longer destroys the window. The
owner destroys it (destructor or `Destroy()`). The close listeners fire once per close request (`CloseReported`
flag; it resets when the request is withdrawn). `ShouldCloseBehavior` now also checks: a further `Update()` does not
fire again, `ShouldWindowClose()` stays true, the window handle stays valid. Planted bug (fire on every Update)
failed that test; restored. Both presets: `platform_system_tests` 48/48; TriangleTest and ImGuiTest
`--frames=120 --resize` and `OceanFft --frames=120` exit 0, no validation messages.

Open findings, pre-existing, not fixed:
- Resize and close listeners key user data by the delegate hash: the same delegate twice overwrites its user data.
  A registration handle fixes it; do it with the window bus.
