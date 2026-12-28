# WebPlatform

WebPlatform translates browser DOM input into `input::InputEvent` records for `input::FrameAssembler`. It keeps
`BootstrapWebGpu` focused on WebGPU display and device setup.

## Targets

| Target | Platforms | Purpose |
|---|---|---|
| `web_input_translation` | All | Pure DOM translation helpers with no Emscripten headers. Tested on desktop by `input_system_tests`. |
| `web_platform` | Emscripten | `WebInputSource`, which registers DOM listeners and drains staged events into a `FrameAssembler`. |

## Translation rules

`WebInputTranslation.hpp` defines pure functions in namespace `web_platform`:

- `ControlFromDomCode`: delegates to `input::ParseControlId` and maps browser aliases (`OSLeft`, `OSRight`,
  `NumpadReturn`).
- `ControlFromDomMouseButton`: maps DOM buttons `0..4` to `MouseLeft`, `MouseMiddle`, `MouseRight`, `MouseBack`,
  and `MouseForward`.
- `WheelNotchesFromDom`: divides pixel deltas by `100`, divides line deltas by `3`, and multiplies page deltas by
  `3`. `invert_sign` negates the result so DOM `deltaY` matches InputSystem wheel direction.
- `DeviceFromDomPointerType`: maps `"mouse"`, `"touch"`, and `"pen"` to `input::DeviceKind`.
- `ModifiersFromDomMask`: converts the packed bitmask (Shift, Control, Alt, Super, CapsLock, NumLock) into
  `input::ModifierFlags`.
- `ShouldPreventDefaultForControl`: returns `false` when `Control` or `Super` is held, and `true` for navigation
  and function keys otherwise.

## WebInputSource

`WebInputSource` registers DOM listeners using `EM_JS` and writes raw POD records through `HEAP*` typed arrays.
It uses no locks and needs no `EXPORTED_FUNCTIONS`, so it works with `--closure=1`.

- Canvas listeners: `pointerdown`, `pointermove` (reading `getCoalescedEvents()` when available), `pointerup`,
  `pointercancel`, `wheel` (`{ passive: false }`), and `contextmenu` (`preventDefault`).
- Window listeners: `keydown`, `keyup`, `focus`, and `blur`.
- The constructor sets `canvas.style.touchAction = 'none'` and calls `setPointerCapture` on `pointerdown`.
- Call `SetAssembler(&assembler)` once, and call `Flush()` between `assembler.StartFrame()` and
  `assembler.FinishFrame()`.
- Mouse pointers emit `CursorPosition`, `AxisDelta` (`MouseX`/`MouseY`), and mouse button edges. The mouse delta
  baseline resets on focus changes.
- Touch and pen pointers emit `PointerDown`, `PointerMove`, `PointerUp`, and `PointerCancel` with `PointerId`.
- The staging buffer stores at most `512` events between flushes.
