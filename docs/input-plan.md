# Input: where we stand, and a plan to a contextual, multi-platform input system

Written 2026-11-01 by Opus, from a survey of `modules/PlatformSystem`, OceanFft's camera code, and
`../VeloxRhi/src/core/InputManager.cpp`. Nothing here is built yet. Section 6 lists the decisions for the author.

## 1. What exists today

### 1.1 PlatformSystem

`PlatformWindowSystem` exposes nine `Add*EventListener` calls (cursor position, cursor enter, scroll, char, path
drop, mouse button, key, resize, close). `PlatformSystemImpl.cpp` stores each delegate in a vector, and keeps the
user data in an `unordered_map` keyed by the delegate hash.

**Only two of the nine paths work.** `PlatformSystemImpl` calls `glfwSetWindowSizeCallback` and nothing else. No
code calls `glfwSetCursorPosCallback`, `glfwSetKeyCallback`, `glfwSetMouseButtonCallback`, `glfwSetScrollCallback`,
`glfwSetCharCallback`, `glfwSetCursorEnterCallback` or `glfwSetDropCallback`. The close path works because
`Update()` polls `glfwWindowShouldClose`. The other seven listener lists never fire.
`TestPlatformSystem.cpp` (`EventListenerRegistration`) registers listeners but cannot see that they never fire.

Other defects in the same code. They matter only when the paths are connected, or as patterns to avoid:

- `CharEvent` is `Delegate<void(const char, void*)>`, but `Events::CharEventFn` takes `unsigned int code_point`.
  The delegate truncates every code point above 0xFF.
- Two registrations of the same delegate with different user data share one map slot. The second one wins.
- `Events::PathDropEventData` stores the `const char**` from GLFW. GLFW frees the strings when the callback returns,
  so any queue of these events dangles.
- The Alt+F4 special case in `KeyboardKeyCallback` puts window policy in the input path. On Win32, Alt+F4 already
  goes through `DefWindowProc` to `WM_CLOSE` (check this before you delete it).
- `GetMouseButton(int)`, `GetInputMode(int)`, `SetInputMode(int, int)` and `GetWindowAttribute(int)` take GLFW
  constants. The pimpl hides the GLFW header, but these calls still put GLFW's number space in the public API.
- Every `Events::*` struct has a `void* WindowHandle // GLFWwindow*`.

### 1.2 What the applications actually use

OceanFft reads input only through ImGui. `ImGuiModule` installs the official GLFW callbacks
(`InstallInputCallbacks`), and `OceanScene::updateCamera()` reads `ImGui::GetIO()`: `WantCaptureMouse`,
`IsMouseDown`, `MouseDelta`, `MouseWheel`. So today the real input bus is ImGui's IO struct.

OceanFft also has a command language (`SceneCommands.hpp`: `orbit`, `pan`, `zoom`, `camera_reset`, ...) that comes
from `--script` and `--stdin` through an MWSR queue. **This is already an intent layer.** A future action layer can
emit the same commands, so that scripts, replays and live input go down one path.

### 1.3 VeloxRhi's InputManager

What it does well, and what we keep:

- One platform-neutral event type (`InputEvent`, a `std::variant`) with a timestamp on every event.
- Platform callbacks only post. `PrepareFrame()` is a single-threaded coalesce step at the start of the frame. This
  is the pattern that the threading rules ask for.
- Gesture recognition (tap, double tap, swipe, pan, pinch, rotate) is a second output stream, computed from the
  frame's events, with its thresholds in a config struct.
- The Emscripten path covers mouse, wheel, keys, text, touch and focus on `#canvas`.

What is wrong or missing. Each item is a concrete difference between the two backends, so the same game code
behaves differently on web and desktop:

| Item | GLFW path | Emscripten path | Effect |
|---|---|---|---|
| Key code | `GLFW_KEY_*` | DOM `keyCode` (deprecated, layout dependent) | The same `KeyCode` value is a different key on each platform. |
| Mouse buttons | 0 left, 1 right, 2 middle | DOM `button`: 0 left, 1 middle, 2 right | Right and middle swap between platforms. |
| Wheel | `yoffset`, +1 per notch, positive away from the user | `deltaY`, positive toward the user, in pixels, lines or pages per `deltaMode` | Opposite sign, different unit. |
| Cursor position | window client coordinates | `clientX` (page viewport, not canvas) | Wrong when the canvas is not at the page origin. Use `targetX`, and scale by `devicePixelRatio`. |
| Button position | GLFW gives no position, so `PointerEvent.X/Y` is 0 | real position | Desktop consumers must read the cursor event instead. |
| Timestamp | `glfwGetTime()` at dispatch | DOM event time | Different clock and different meaning (dispatch time vs event time). |
| Key events | not consumed | `return EM_FALSE`, so the browser also acts | Space scrolls the page; Ctrl+W closes the tab. |

Logic defects:

- **Stale replay on focus gain.** When `PrepareFrame()` finds a focus-gained event, it clears `incomingEvents` and
  returns before `evaluateGestures()`. `coalescedEventsForFrame` and `gestureEvents` still contain the previous
  frame, so every consumer reads last frame's input a second time.
- It reads only the first focus event of the frame, and it drops every event after a focus gain in that frame.
- Focus loss resets the gesture state but does not release held keys or buttons. Keys held during Alt+Tab stick.
- `PathDropEvent` stores `std::span<const std::string_view>`, which dangles after the callback (as in 1.1).
- `Initialize()` calls `glfwSetWindowUserPointer(window, this)`. PlatformSystemImpl uses the same pointer, so a
  direct port breaks every PlatformSystem callback.
- The DOM `keypress` event is deprecated.
- There is no gamepad path on either backend.

The structure is good. The normalization is the part to redo.

## 2. Where latency actually lives

This section is first principles, because the Win32 question depends on it.

Input-to-photon latency is the sum of these parts:

1. **Device to OS.** USB polling (1 ms at 1000 Hz, 0.125 ms at 8000 Hz) plus driver time. We cannot change this.
2. **OS to our code.** The time from the message in the thread queue to our read of it. GLFW reads the queue in
   `glfwPollEvents()`, once per loop iteration. An event that arrives just after the poll waits one whole frame.
3. **Our code to submit.** Simulation and command recording after the read.
4. **Submit to scan-out.** The frames in flight, plus the present queue. With FIFO and two frames in flight, this
   is two to three refresh intervals.

At 120 Hz one interval is 8.3 ms. Part 4 is about 17 to 25 ms. Part 2 is 0 to 8.3 ms. Part 1 is about 1 ms.

So:

- **Raw Input or GameInput does not cut much latency by itself.** `WM_MOUSEMOVE` is made when we read the queue,
  so it is not old data. What Raw Input gives is precision: unaccelerated counts, every report at high poll rates,
  and a separate identity for each device. That is worth having, for different reasons.
- **The big win is in parts 2 and 4: sample late, and queue less.** Wait for the frame (the in-flight fence, or
  `VK_KHR_present_wait`) first, then read input, then build the view. On the 4080, `VK_NV_low_latency2` (Reflex)
  goes further. That work belongs to the frame loop, not to the input bus. The input bus must make it possible:
  the read must be cheap, and it must be callable at any point in the frame.
- **A dedicated input thread helps part 2 only for consumers that read state late in the frame** (for example a
  late latch of the camera just before submit). It lets the thread record events with exact timestamps while the
  main thread renders.

## 3. The target shape: buses as a domain transform pipe

Each stage is a pure function from one data domain to the next. Each stage can be tested with no window and no GPU,
the way `loom_tests` tests Loom.

```
 platform sources        raw bus           frame coalesce          action layer (later)        sinks
 GLFW / Win32 / Web  ->  InputEvent[]  ->  InputFrame          ->  ActionFrame             ->  SceneCommand,
 (translate, stamp)      (neutral, POD)    (state, edges,          (contexts, modifiers,       game code,
                                            analog values,          triggers)                  ImGui
                                            text, gestures)
```

### 3.1 One control space (the most important foundation)

Unreal's Enhanced Input works because every bindable thing is an `FKey`: a keyboard key, a mouse button, a mouse
axis, a gamepad stick, all in one name space. Mappings then say "this control drives this action", and the
mapping does not care which device the control is on.

We need the same thing: a `ControlId`, one integer space for every control:

- Keyboard keys: **USB HID usage page 0x07**, which is a physical key position. Win32 scan codes, GLFW key tokens
  (GLFW names them by the US layout position, so they are physical too), and DOM `KeyboardEvent.code` all map to it
  with fixed tables. Chromium's `ui/events/keycodes/dom/dom_code_data.inc` has one table that maps HID usage, Win32
  scan code, evdev, XKB, macOS and DOM code. It is BSD-licensed: port it with its license and credit.
- Mouse: Left, Right, Middle, Back, Forward, plus the axes MouseX, MouseY, WheelX, WheelY.
- Gamepad: buttons and axes on the standard layout (the Xbox layout, which XInput, GameInput, the SDL mapping
  database that GLFW uses, and the W3C Gamepad "standard" mapping all share).
- Touch and pen: pointer IDs, as in VeloxRhi's `PointerEvent`.

Physical keys are what bindings want: WASD stays in the same place on AZERTY. Text is a separate stream (code
points from `WM_CHAR` or the DOM `key` value), because text needs the layout and the IME. To show a binding to the
user, ask the platform for the key name in the current layout (`GetKeyNameTextW`, `glfwGetKeyName`,
`navigator.keyboard.getLayoutMap()`).

### 3.2 The raw event

A small, fixed-size POD record. No pointers, no spans, no strings:

- timestamp: `int64_t` nanoseconds on one steady clock (QPC on Win32, `performance.now()` on web). Each source
  converts once.
- source and device index (keyboard 0, mouse 0, gamepad slot N, or a Raw Input device).
- kind (`Invalid = 0`, then button, axis, motion, text, pointer, focus, ...).
- `ControlId`, and a payload of up to two floats or one code point.

About 32 bytes. Strings (dropped paths, IME composition) go to a frame arena, and the event stores an offset.
Better: path drop, resize, close and DPI change are window events, not input. They go on a separate, low-rate
window bus. Focus goes on the input bus, because the coalesce step needs it.

Normalize in the source, never later:

- cursor position: framebuffer pixels, origin top left, float.
- wheel: notches, positive away from the user, float (touchpads and free-spin wheels send fractions).
- mouse motion: raw counts when the source has them, and pixels otherwise, with a flag that says which.

### 3.3 The frame coalesce step and `InputFrame`

At the start of a frame (or at the late-latch point), one thread drains every source into the frame and builds an
immutable `InputFrame`:

- the events of this frame, in timestamp order (a span);
- per control: down now, pressed this frame, released this frame, and the timestamp of the last change
  (Hold and Tap triggers need time);
- per analog control: the current value, and the sum of deltas this frame (mouse motion, wheel);
- the cursor position, the text code points, the focus state;
- the gestures (the VeloxRhi recognizer, ported as a stage over the frame's events);
- a capture mask: the controls that UI took this frame (from ImGui's `WantCaptureMouse` and
  `WantCaptureKeyboard`).

Focus loss synthesizes a release for every held control, so that no key sticks.

### 3.4 Threading: no locks needed

- GLFW and Emscripten call back on the main thread, during the poll. The main thread is then both producer and
  consumer, so the source appends directly to a frame-local array. No queue is needed.
- **Do not use `mwsrQueue` for this.** It has 64 slots, and `push()` blocks while the queue is full. A main-thread
  producer that fills it waits for a reader that is itself: a deadlock. An 8 kHz mouse gives about 130 reports per
  60 Hz frame, and a 200 ms hitch gives much more.
- An off-thread source (a Raw Input thread, GameInput callbacks) fills a block that it owns, and hands it over with
  a release store, as `rhi::GpuTimers` does. The coalesce step takes the full block with an atomic exchange and
  returns an empty one. The producer also folds motion into one delta per block, so a fast mouse does not flood
  the block.
- Capacity is fixed and reserved once (the web memory rule). When a block is full, the producer folds more motion
  into the last record. A button edge is never dropped.

### 3.5 Record and replay

The raw bus is a text log for free: one JSON Lines record per event. The JSON writer that `loom_tests` covers can
write it. With it:

- an `input_tests` suite feeds recorded logs through the coalesce and action stages, and compares the output with
  a reference, with no window;
- a bug report from the laptop becomes a log file;
- OceanFft's `--script` path and live input meet at the same command stream.

## 4. Sources

### 4.1 GLFW (desktop, now)

Install all seven callbacks in `PlatformSystemImpl`, translate to `InputEvent`, and stamp each event with QPC.
Install them **before** `ImGui_ImplGlfw_InitForVulkan`: the ImGui backend saves the callbacks that exist and calls
them from its own, so both receive every event. Later, feed ImGui from the `InputFrame` instead
(`io.AddKeyEvent`, `io.AddMousePosEvent`, ...). Then the same path works on web, and we decide the order of capture.

### 4.2 Emscripten (web)

Start from VeloxRhi's callbacks, and fix the items in section 1.3:

- keys from `EmscriptenKeyboardEvent::code` through the HID table;
- button remap; wheel sign, and unit from `deltaMode`;
- `targetX`/`targetY` times `devicePixelRatio`;
- return `EM_TRUE` for keys that a mapping uses, so that the browser does not also act;
- text from `keydown`'s `key` field, not `keypress`;
- the canvas selector as a parameter, not a literal;
- gamepads by polling `emscripten_get_gamepad_status` in the coalesce step;
- pointer events (mouse, touch and pen in one API) need `EM_JS`, because `html5.h` does not cover them. Touch
  events are enough to start.

This source is independent of WebGPU. It needs only the canvas.

### 4.3 Win32, beside GLFW

GLFW keeps the window, the surface and text input (`WM_CHAR` handles the IME and the layout). New sources:

- **Raw Input** for the mouse, on its own thread, with a message-only window and `RIDEV_INPUTSINK`. Read with
  `GetRawInputBuffer` so that an 8 kHz mouse costs one call per batch, not one message per report.
  Raw Input registration is one target per usage per process, and the last call wins. GLFW registers the mouse
  when `GLFW_RAW_MOUSE_MOTION` is on, so never turn that on while our thread runs.
- **Gamepads:** XInput is in the box (`xinput1_4.dll`) and simple, but it sees only Xbox-type pads. GameInput is
  Microsoft's current API for every device, with microsecond timestamps. Check its redistributable before you pick
  it: the packaged demo must run on the laptop with only a GPU driver.
- One source per device class, chosen at startup, so that no key arrives twice.

## 5. The action layer (later): Enhanced Input, in our shape

What Unreal has, for reference:

- **Input Action:** a named value with a type: bool, Axis1D, Axis2D, Axis3D.
- **Mapping Context:** a list of mappings, each one "control drives action", with its own modifiers and triggers.
  Contexts go on a stack with priorities, and a higher context can consume a control.
- **Modifiers:** stages on the value: dead zone, negate, swizzle (YXZ), scale, smoothing, response curve. WASD to
  an Axis2D is four mappings, with negate and swizzle.
- **Triggers:** state machines on the value: down, pressed, released, hold, hold and release, tap, pulse, chord.
- **Events:** Started, Ongoing, Triggered, Completed, Canceled.
- **Player mappable keys:** user remapping, saved per user.

How it fits this repository:

- **Authored shape is not runtime shape.** Contexts are authored in a text file that diffs (TOML, as Lodestone
  uses), with readable control names (`Key.W`, `Gamepad.LeftStick`). A transform cooks them into flat runtime
  tables: per context, an array of `{ControlId, action index, modifier range, trigger range}`, and an inverted
  index from control to mapping, rebuilt when the context stack changes, not per frame. Live edit replaces the
  cooked tables. Live edit never writes the runtime structs.
- **Modifiers are a short list of ops per mapping** (a tiny program), not virtual calls.
- **The action layer is a pure function:** `(InputFrame, context stack, last trigger state) -> (ActionFrame, new
  trigger state)`. It needs a clock, and the frame has the timestamps.
- **Actions emit intents.** In OceanFft, an action can emit the same `SceneCommand` that a script line emits.

What the foundations must provide so that this layer can plug in with no change below it: the `ControlId` space,
edges with timestamps, analog values with per-frame deltas, the capture mask, and replayable logs. Sections 3.1 to
3.5 provide each of these.

## 6. Decisions for the author

Each one has a recommendation first.

1. **Where the code lives.** Recommended: a new module `modules/Input` with the types, the coalesce step, the
   recorder and (later) the action layer. It has no GLFW and no Win32, so it builds for web with no change and
   tests with no window. The sources live with the platform code (`PlatformSystem` for GLFW and Win32, a web
   platform module later). Alternative: all of it in PlatformSystem.
2. **Key identity.** Recommended: physical keys as USB HID usages, from Chromium's table. Alternative: GLFW key
   tokens (simpler today, but they tie the web build to GLFW's number space).
3. **Clock.** Recommended: `int64_t` nanoseconds on the steady clock, converted in each source.
4. **Cross-thread handoff.** Recommended: per-producer blocks with an ownership handoff, as `rhi::GpuTimers`.
   Alternative: a larger MWSR queue with `try_push` only. Neither needs a lock.
5. **ImGui.** Recommended: keep ImGui's GLFW callbacks for step 1, chained after ours. Feed ImGui from the
   `InputFrame` in step 2.
6. **The old listener API.** Recommended: delete the seven input listeners and their `Events::*` structs (they
   never fired). Keep resize and close, and move them to the window bus. Delete the GLFW-int passthroughs
   (`GetMouseButton`, `Get/SetInputMode`, `Get/SetWindowAttribute`) when their users move to the frame. Today the
   only user is `TestPlatformSystem.cpp`.

## 7. Steps, smallest first

1. **Types.** `ControlId` (keys from the HID table, mouse, gamepad), `InputEvent`, modifier flags. Each enum
   reserves 0 for `Invalid`.
2. **GLFW source.** Install the callbacks, translate, stamp. Fix the char truncation on the way.
3. **Coalesce step and `InputFrame`.** Edges, analog sums, focus release, capture mask.
4. **Recorder and `input_tests`.** JSON Lines out and in. Tests for the edges, the focus release, and the
   normalization of each source (fed with synthetic callbacks, no window).
5. **Move OceanFft's camera to `InputFrame`.** Keep the ImGui capture check. This proves the path end to end, and
   leaves ImGui's own callbacks in place.
6. **Window bus.** Resize, close, drop, DPI. Delete the old listener API (decision 6).

Steps 1 to 6 are the foundations. After them, in any order:

- Feed ImGui from the frame.
- Emscripten source and the gesture stage (section 4.2).
- Win32 Raw Input thread and a gamepad source (section 4.3).
- Late input sampling and present pacing in the frame loop (section 2). This is where the latency is.
- The action layer (section 5).
