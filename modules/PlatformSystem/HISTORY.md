# PlatformSystem History

Topic-indexed trap, driver-bug, measurement, and plant-test log for `PlatformSystem`. For current behavior and API
contracts, read [README.md](README.md).

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| [PS-PRES-01](#ps-pres-01-p1-semaphore-and-retirement-plants-verified--2026-11-23) | Presentation | Verified | P1 plant tests: release submit & acquire semaphore reuse caught; immediate destroy not catchable on NVIDIA | `Release`, `TryAcquire`, `RetiredWithPendingPresents` |
| [PS-PRES-02](#ps-pres-02-nvidia-deferred-image-memory-crash-audited--2026-11-23) | Maintenance1 | Audited | `SetDeferredImageMemory(true)` crashes `nvoglv64.dll` 32.0.16.1714 on second recreate | `SetDeferredImageMemory`, `--deferred-memory` |
| [PS-PRES-03](#ps-pres-03-swapchain-recreate-timings-measured--2026-11-23) | Maintenance1 | Measured | Debug recreate times: 7–8 ms (maintenance1) vs 8–9 ms (core); 266 ms outlier in `--present-modes` | `Statistics`, `--resize`, `--present-modes` |
| [PS-PRES-04](#ps-pres-04-p2-maintenance1-plants-verified--2026-11-23) | Maintenance1 | Verified | P2 plant tests: mode-switch and `WindowHasArea` plants caught; `FIFO_LATEST_READY` gate unproven on capable GPU | `SetPresentMode`, `WindowHasArea`, `--minimize` |
| [PS-WAIT-01](#ps-wait-01-p3-present-id-and-wait-plants-verified--2026-11-24) | PresentWait | Verified | P3 plant tests: missing id, missing v2 flags, and ignored tier caught; `FirstPresentId` guard not triggered post-present | `WaitForPresent`, `FirstPresentId`, `--present-wait-v1` |
| [PS-PACE-01](#ps-pace-01-p4-framepacer-and-edid-unit-plants-verified--2026-11-24) | Pacing / EDID | Verified | P4 unit-test plants: VRR burst, latency off-by-one, wait order, EDID +255 Hz offset, checksum all caught | `FramePacer`, `VrrCeiling`, `ParseEdidRefreshRange` |
| [PS-PACE-02](#ps-pace-02-p5-loomtriangletest-pacing-plants-verified--2026-11-24) | Pacing | Verified | P5 integration plants: VRR grid bug (4.016 ms vs 4.252 ms), zero present id, doubled cadence interval all caught | `--pacing=vrr`, `--pacing=cadence:60`, `--latency=1` |
| [PS-EDID-01](#ps-edid-01-live-monitor-device-path-edid-lookup-fixed--2026-11-24) | EDID | Fixed | Friendly-name registry lookup returned stale 128-byte EDID; switched to DisplayConfig `monitorDevicePath` | `GetEDIDFromRegistry`, `monitorDevicePath` |
| [PS-EDID-02](#ps-edid-02-lg-ultragear-adaptive-sync-edid-verification-verified--2026-11-24) | EDID | Verified | Confirmed `DeclaresAdaptiveSync` before/after monitor firmware VRR toggle; adaptive-sync unit plants caught | `DeclaresAdaptiveSync`, `EdidDeclaresAdaptiveSync` |

---

## Presentation & Maintenance1

### [PS-PRES-01] P1 Semaphore and Retirement Plants (`Verified` · 2026-11-23)
- **Symbols / Files:** `SwapchainImpl::Release`, `SwapchainImpl::TryAcquire`, `SwapchainImpl::RetirePresentation`, `Statistics().RetiredWithPendingPresents`
- **Evidence (`ninja-msvc`, each plant restored byte for byte):**
  - `Release` returns semaphore to free list without empty submit: **caught** (`VUID-vkAcquireNextImageKHR-semaphore-01286`).
  - Acquire frees its own semaphore immediately instead of at the next acquire of that image: **caught** (crash with `VUID-VkSubmitInfo-pWaitSemaphores-parameter`).
  - Old swapchain destroyed immediately instead of retired: **not caught, and cannot be on NVIDIA** (2026-11-24). Present fences signal as soon as the present consumes its semaphore (already signaled under Rule R), and `vkCreateSwapchainKHR` with `oldSwapchain` waits internally for queued presents (a recreate took as long as a 200 ms hold). Holding a present back with a host-signaled timeline is illegal (`VUID-vkQueuePresentKHR-pWaitSemaphores-03268`). The deferred path remains for spec compliance on drivers that do not wait.

### [PS-PRES-02] NVIDIA Deferred Image Memory Crash (`Audited` · 2026-11-23)
- **Symbols / Files:** `Swapchain::SetDeferredImageMemory`, `VK_SWAPCHAIN_CREATE_DEFERRED_MEMORY_ALLOCATION_BIT_KHR`, `LoomTriangleTest --deferred-memory`
- **Evidence:** On NVIDIA driver `nvoglv64.dll` `32.0.16.1714` (both presets, every run), the first recreate into a deferred swapchain succeeds, and the second recreate from it triggers an access violation at offset `0xdec1b8` with no validation message. Likely a driver bug in the `oldSwapchain` handoff of deferred images (unproven).

### [PS-PRES-03] Swapchain Recreate Timings (`Measured` · 2026-11-23)
- **Symbols / Files:** `Swapchain::Statistics`, `LoomTriangleTest --resize`, `--present-modes`
- **Evidence (both presets, Debug):**
  - `--resize` mean recreate: **7–8 ms** with maintenance1 (no device idle) vs **8–9 ms** on core presentation (device idle first).
  - `--present-modes` core presentation max recreate: **266 ms** (attributed to a `FIFO_LATEST_READY` or `IMMEDIATE` swapchain coming up; not broken down further).
  - On RTX 4080, `FIFO` switches in-place to `MAILBOX` or `IMMEDIATE` and back; `FIFO_RELAXED` and `FIFO_LATEST_READY` switch to nothing.

### [PS-PRES-04] P2 Maintenance1 Plants (`Verified` · 2026-11-23)
- **Symbols / Files:** `SwapchainImpl::SetPresentMode`, `Swapchain::WindowHasArea`, `k_FifoLatestReadyFeature`, `LoomTriangleTest --minimize`
- **Evidence (`ninja-msvc`, each plant restored byte for byte):**
  - `SetPresentMode` treats every mode as switchable: **caught** (`VUID-VkSwapchainPresentModeInfoKHR-pPresentModes-07761`).
  - `SwapchainFrameTarget` skips `WindowHasArea()` check: **caught** by `--minimize` (33 submits after the first 10 Ticks; 31–40 frames drawn while minimized in earlier observations).
  - `FIFO_LATEST_READY` offered without its feature enabled: **not caught** on this machine because the device enables the feature as `Wanted`. Only a device lacking the feature can prove the gate.

---

## Present IDs & Waits

### [PS-WAIT-01] P3 Present ID and Wait Plants (`Verified` · 2026-11-24)
- **Symbols / Files:** `SwapchainImpl::Present`, `SwapchainImpl::ChoosePresentWait`, `SwapchainImpl::WaitForPresent`, `FirstPresentId`, `LoomTriangleTest --present-wait-v1`, `--resize`
- **Evidence (`ninja-msvc`, each plant restored byte for byte):**
  - Present id incremented but never attached to `VkPresentInfoKHR::pNext`: **caught** (`VUID-vkWaitForPresent2KHR-presentId-10817`; waits time out).
  - `PresentWait2` without `PRESENT_ID_2` / `PRESENT_WAIT_2` create flags: **caught** (`VUID-VkPresentId2KHR-None-10820`, `VUID-vkWaitForPresent2KHR-None-10816`).
  - Tier selection ignores device (`--present-wait-v1`, attaches `VkPresentId2KHR` anyway): **caught** (tier check, `VUID-VkPresentInfoKHR-pNext-10821`, then access violation).
  - `FirstPresentId` not advanced at recreate (`--resize`): **not caught** because the test waits on `N - 1` only after `N` went to the new swapchain, which the driver satisfies under "or a later one". The guard protects waits issued before the first present on the new swapchain.

---

## Frame Pacing & EDID

### [PS-PACE-01] P4 FramePacer and EDID Unit Plants (`Verified` · 2026-11-24)
- **Symbols / Files:** `foundation::FramePacer`, `ParseEdidRefreshRange`, `TestEdidRange.cpp`
- **Evidence (`ninja-msvc`, unit tests, each plant restored byte for byte):**
  - `VrrCeiling` catches up like `FixedCadence`: **caught** by `VrrCeilingDoesNotBurstAfterASlowFrame` (initially missed with a 30 ms stall; tightened to 1.5 intervals).
  - Latency limit waits on `N - k` instead of `N + 1 - k`: **caught** by `LatencyLimitWaitsForTheRightPresent`, `LatencyLimitOfOneWaitsForTheLastPresent`.
  - Schedule runs before display wait: **caught** by `ReportsTheWaitsItMade`.
  - EDID `+255 Hz` offsets ignored: **caught** by `AddsTheMaxOffset`, `AddsBothOffsets`.
  - EDID checksum unchecked: **caught** by `RefusesABadBlock`.

### [PS-PACE-02] P5 LoomTriangleTest Pacing Plants (`Verified` · 2026-11-24)
- **Symbols / Files:** `foundation::FramePacer`, `FramePacerWait::Start`, `LoomTriangleTest --pacing=vrr`, `--pacing=cadence:60`, `--latency=1`
- **Evidence (`ninja-msvc`, each plant restored byte for byte):**
  - `VrrCeiling` keeps a grid (`nextStart += interval`, bug found on first real run): **caught** by `--pacing=vrr` (4.016 ms gap under 4.252 ms ceiling) and `VrrCeilingCountsFromTheRealStart`. (A descheduled thread previously made one gap look 31 us short when measured outside `FramePacerWait::Start`.)
  - Loop passes present id `0`: **caught** by `--latency=1` (latency limit never waited).
  - Cadence interval doubled: **caught** by `--pacing=cadence:60` (mean 33.3 ms; check updated to compare against settings rather than the pacer's own interval).

### [PS-EDID-01] Live Monitor Device Path EDID Lookup (`Fixed` · 2026-11-24)
- **Symbols / Files:** `GetEDIDFromRegistry`, `Win32/PlatformDisplayInfo.cpp`, `DISPLAYCONFIG_TARGET_DEVICE_NAME::monitorDevicePath`
- **Problem:** Searching `Enum\DISPLAY` by friendly name returned the first matching connection key, which could hold a stale 128-byte EDID from an older connection or firmware.
- **Decision:** Parse the live registry instance key directly from DisplayConfig's `monitorDevicePath`.

### [PS-EDID-02] LG ULTRAGEAR+ Adaptive-Sync EDID Verification (`Verified` · 2026-11-24)
- **Symbols / Files:** `DisplayRefreshRateCapabilities::DeclaresAdaptiveSync`, `EdidDeclaresAdaptiveSync`
- **Evidence:**
  - Before monitor firmware VRR toggle: EDID listed 48–240 Hz range with neither EDID 1.4 continuous-frequency bit nor FreeSync CTA block; Windows offered no VRR.
  - After toggle: both signs present, G-SYNC Compatible enabled, active refresh rate `239.989 Hz`.
  - Plants: feature bit accepted in EDID 1.3 (**caught** by `TheFeatureBitCountsOnlyInEdid14`); CTA block with bad checksum read (**caught** by `ABrokenCtaBlockIsIgnored`).
