# PlatformSystem

`PlatformSystem` manages GLFW windows, display capability queries (Win32 DXGI/DisplayConfig/EDID, Linux stub), Vulkan
surfaces, swapchain lifecycle/presentation, and raw GLFW input translation. For plant-test logs, driver crash notes,
recreate timings, and EDID history, see [HISTORY.md](HISTORY.md).

## 1. Overview & Pipeline Role

- **`platform_types` (interface library):** Vulkan- and RHI-free value types (`PlatformTypes.hpp`), checked with
  `bootstrap_assert_no_rhi(platform_types)`.
- **`platform_system` (static library):** Owns `PlatformWindowSystem`, `PlatformSurface`, `Swapchain`,
  `GlfwInputSource`, and platform display discovery.
- **Presentation ownership:** `Swapchain` owns all acquire semaphores, per-image render-done semaphores, present fences,
  and retired swapchains. Callers (`SwapchainFrameTarget` or custom loops) follow three rules:
  1. Wait on `SwapchainAcquire::WaitSemaphore` before the first use of the acquired image.
  2. Signal `SwapchainAcquire::RenderDoneSemaphore` when rendering to the image completes.
  3. Call `Present(image_index)` or `Release(image_index)` on the thread that submits to the general queue.

## 2. Quick Start, Key Dials & Tests

- **Window & input lifecycle:** Construct `PlatformWindowSystem(const PlatformWindowCreateInfo&)`. Attach an optional
  `input::FrameAssembler` with `SetInputAssembler(&assembler)` before calling `Update()`. Pass `nullptr` before
  destroying the assembler or window system.
- **Key swapchain dials:**
  - `LimitToCorePresentation()` — disables `VK_KHR_swapchain_maintenance1` / `EXT` for fallback testing (call before
    the first acquire).
  - `SetPresentScaling(bool)` — enabled by default; enables centered aspect-ratio stretch (or stretch) where supported.
  - `SetDeferredImageMemory(bool)` — disabled by default; see Caveats below (crashes on NVIDIA driver 32.0.16.1714).
- **Tests:**
  - `platform_system_tests` — windows, window modes (including `MaximizedWindowed`), display info, `GlfwInputSource`,
    and EDID refresh-range / adaptive-sync parsing (`TestEdidRange.cpp`).
  - `LoomTriangleTest` — end-to-end swapchain proof: `--resize`, `--minimize`, `--no-maintenance1`, `--present-modes`,
    `--no-scaling`, `--deferred-memory`, `--present-wait`, `--present-wait-v1`, `--no-present-wait`,
    `--no-fifo-latest-ready`, `--pacing=uncapped|vrr|cadence:<hz>`, `--latency=k`.

## 3. Technical Layout

| File(s) | Responsibility |
|---|---|
| `include/PlatformTypes.hpp`, `src/PlatformTypes.cpp` | Window, display, color space, present mode, and swapchain create/result types; `DisplayColorCapabilities::GetDetectedColorSpaceName()`. |
| `include/PlatformSystem.hpp`, `src/PlatformSystem.cpp`, `src/PlatformSystemImpl.{hpp,cpp}` | `PlatformWindowSystem` public façade and GLFW PImpl, window mode handling, input callback installation, and surface/swapchain factory helpers. |
| `include/PlatformSurface.hpp`, `src/PlatformSurface.cpp` | `PlatformSurface` wrapper around `VkSurfaceKHR` created via GLFW. |
| `include/Swapchain.hpp`, `src/Swapchain.cpp`, `src/SwapchainImpl.{hpp,cpp}` | Swapchain creation, recreation, surface format selection, HDR metadata, and present-mode compatibility. |
| `src/SwapchainPresent.cpp` | Acquire, present, release, present-fence retirement, consumed semaphore cleanup, and `WaitForPresent` / `WaitForPresent2`. |
| `src/GlfwInputSource.{hpp,cpp}`, `src/GlfwInputTranslation.{hpp,cpp}` | Translates GLFW key, char, mouse, scroll, focus, and cursor-enter callbacks into `input::InputEvent` records for `input::FrameAssembler`. |
| `include/FileDialog.hpp`, `src/ShowFileDialog.hpp`, `src/{Win32,Linux}/ShowFileDialog.cpp` | `AskOpenFile` and `AskSaveFile`: the system's file dialogs. They block the calling thread; call them on the window's thread, outside of an ImGui frame. The Linux file is a stub that returns `Failed`. |
| `src/EdidRange.{hpp,cpp}` | Platform-free EDID refresh-range (`0xFD` descriptor + EDID 1.4 offsets) and adaptive-sync parser. |
| `src/Win32/PlatformDisplayInfo.{hpp,cpp}` | Win32 `DisplayConfig`, `DXGIOutput6`, and live-connection registry EDID lookup. |
| `src/Linux/PlatformDisplayInfo.{hpp,cpp}` | Linux display-info stub. |

**Window lifecycle & `GlfwInputSource`:** `PlatformSystemImpl` installs GLFW input callbacks during construction before
any ImGui backend initializes (because ImGui chains the callbacks already registered). Each `Update()` calls
`glfwPollEvents()`, which dispatches events to `GlfwInputSource`. Passing a non-null `FrameAssembler*` immediately emits
one focus event matching the window's real focus state. Callers should pass `nullptr` before destroying the assembler.

## 4. Core Algorithms & Presentation Contracts

### Maintenance1 vs. Core Presentation

`UsesMaintenance1()` is true when the device enabled swapchain maintenance1 (requested as `Wanted` by `WindowStage`)
and `LimitToCorePresentation()` was not called.

| Operation | With maintenance1 | Core presentation |
|---|---|---|
| Present | Per-present fence (`VkSwapchainPresentFenceInfoKHR`), ring of 8 | No fence |
| `Release` | `vkReleaseSwapchainImagesKHR` | Returns `Unsupported` |
| `WaitForPresents` | Waits on pending present fences | Returns `false` (caller waits on device) |
| `Recreate` | Requires Rule R only; retired swapchain destroyed once presents complete | Device must also be idle |
| Destruction | Waits for pending presents internally | Device must be idle |

**Rule R (both paths):** Before calling `Recreate()`, no image may be acquired and neither presented nor released, and
every submit that waited on an acquire semaphore must have completed.

### Semaphore & Fence Reuse

```mermaid
sequenceDiagram
    participant C as Caller (Loom)
    participant S as Swapchain
    participant Q as Queue
    participant P as Present engine
    C->>S: TryAcquire(0)
    S->>P: vkAcquireNextImageKHR(acquire semaphore a)
    Note over S: a stored for image i; previous semaphore for i returns to free list
    S-->>C: image i, wait a, signal RenderDone[i]
    C->>Q: submit: wait a ... signal RenderDone[i]
    C->>S: Present(i)
    S->>P: vkQueuePresentKHR(wait RenderDone[i], fence of serial n)
    P-->>S: fence signals: serial n finished, old swapchains up to n destroyed
```

- **Acquire semaphores:** Drawn from a free list (grows to roughly image count + 1). Failed acquires return their
  semaphore immediately. Successful acquires store the new semaphore for image `i` and recycle the previous one for `i`.
- **Released images:** `Release()` submits an empty batch waiting on the signaled acquire semaphore with a fence; once
  the fence signals, both return to their free lists.
- **Render-done semaphores:** One per image. After a recreate, the old swapchain's render-done semaphores move into the
  `RetiredSwapchain` entry and are destroyed with it.
- **Present fences:** Ring of 8 with monotonically increasing serials. Any retired swapchain whose `LastSerial` is at
  or below the oldest pending serial minus one is destroyed during `pollPresentation()` (called on acquire and present).

### Maintenance1 Extras

- **Present-mode switching:** Creation queries `VkSurfacePresentModeCompatibilityKHR` and attaches
  `VkSwapchainPresentModesCreateInfoKHR`. `SetPresentMode()` returns `NextPresent` for switchable modes (no recreate),
  `NeedsRecreate` for other supported modes, or `Unsupported`. `FIFO_LATEST_READY` is filtered by
  `k_FifoLatestReadyFeature`.
- **Present scaling:** Requests centered `ASPECT_RATIO_STRETCH` (falling back to `STRETCH`) where supported.
- **Statistics:** `Statistics()` reports recreate counts, total/max recreate nanoseconds, in-place mode switches, and
  retired swapchains with pending presents.

### Present IDs & Present Waits

Every present increments `NextPresentId` (even if the present fails). `LastPresentId()` returns the last accepted id.
`PresentWaitTier()` selects the best supported tier at each create:

| Tier | Requirements | Per-present struct | Wait function |
|---|---|---|---|
| `PresentWait2` | Device features `presentId2`/`presentWait2` **and** surface capabilities (`VkSurfaceCapabilitiesPresentId2KHR`, `...PresentWait2KHR`) | `VkPresentId2KHR` | `vkWaitForPresent2KHR` |
| `PresentWait` | Device features `presentId`/`presentWait` | `VkPresentIdKHR` | `vkWaitForPresentKHR` |
| `None` | Fallback | None | `Unsupported` |

`WaitForPresent(id, timeout_ns)` immediately returns `NotPresented` for `id == 0` or `id > LastPresentId()`, and
`Retired` for ids below `FirstPresentId` (ids issued before the last recreate).

### Frame Pacing & Display EDID

`foundation::FramePacer` (`foundation/include/timing/FramePacer.hpp`) enforces:
1. Optional latency cap (`MaxFramesToDisplay = k`): waits until present `N + 1 - k` reaches the display.
2. Mode schedule: `Uncapped`, `FixedCadence` (fixed grid at `CadenceHz`), or `VrrCeiling` (minimum gap
   `1 / (VrrMaxHz - VrrGuardHz)` measured from `FramePacerWait::Start`).

On Win32, `Win32/PlatformDisplayInfo.cpp` reads the EDID from the registry key matching DisplayConfig's live
`monitorDevicePath`. `src/EdidRange.cpp` extracts `MinRefreshRate` / `MaxRefreshRate` (descriptor tag `0xFD` plus
EDID 1.4 `+255 Hz` offsets) and sets `DeclaresAdaptiveSync` when either the EDID 1.4 continuous-frequency bit or a
valid CTA-861 AMD FreeSync block is present.

## 5. Key Shortcuts, Caveats & Non-Obvious Behavior

- **Deferred image memory crashes NVIDIA:** `SetDeferredImageMemory(true)` crashes inside `nvoglv64.dll`
  (driver `32.0.16.1714`) on the second recreate of a deferred swapchain. Keep it disabled by default.
- **Present scaling masks minimized windows:** With present scaling active, a minimized window does not report out of
  date. Callers must check `WindowHasArea()` before acquiring.
- **EDID adaptive-sync flag is necessary, not sufficient:** `DeclaresAdaptiveSync` only reports display capability, not
  whether VRR/G-SYNC is enabled in the driver. HDMI Forum VRR and DisplayID Adaptive-Sync blocks are not parsed.
- **Non-throwing error path:** Surface creation (`CreateSurface` / `EnsureSurface`), `Swapchain` format/handle/view
  failures, and Win32 display-config failures log to `stderr` and return fallback values (`false`,
  `SwapchainRecreateResult::Invalid`, empty vectors, or null handles) instead of throwing exceptions.
- **`PlatformWindowBehaviorFlags::Moveable`:** Retained as a field so external positional aggregate initializers
  continue to compile; it has no runtime effect in `PlatformSystemImpl`.

## 6. Data Contracts & Serialization

- `platform_types` must never link `rhi_system` or include Vulkan/GLFW headers (`SwapchainCreateInfo::RhiDevice` uses a
  forward-declared `rhi::Device*`).
- `PlatformWindowSystem` exposes no JSON config constructor; configuration is passed directly via
  `PlatformWindowCreateInfo` and `SwapchainCreateInfo`.
- `DisplayValueSource` distinguishes `Dxgi`, `Edid`, and `Fallback` sources for luminance and chromaticity fields.
