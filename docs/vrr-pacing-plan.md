# DiamondDogs Variable Refresh Rate (VRR) Frame Pacing Plan

> **Replaced 2026-11-24** by `docs/presentation-plan.md` P4: `foundation::FramePacer` (not an extended
> `FrameLimiter`), the EDID range in `DisplayRefreshRateCapabilities`, and the PlatformSystem README's frame pacing
> section. Two corrections to this document: an EDID range does not prove VRR (fixed displays list one), and 2 % of
> 144 Hz is 2.88 Hz, not 3. The VRR ceiling takes its top from the active refresh rate.

This document outlines the step-by-step implementation plan for adding **Variable Refresh Rate (VRR)** support (G-Sync, FreeSync, and VESA Adaptive-Sync) to DiamondDogs. It covers the mathematical formulation of the VRR ceiling governor, the detection of monitor VRR capabilities via EDID/platform APIs, the expansion of `FrameLimiter`, and integration with `Swapchain` and `VulkanScene`.

---

## 1. The Mathematics of VRR Pacing

### 1.1 The VRR Window and the Penalty Zone

A VRR monitor operates within a hardware refresh window:
$$[f_{\text{min}}, f_{\text{max}}] \quad (\text{typically } [48\text{ Hz}, 144\text{ Hz}], [48\text{ Hz}, 165\text{ Hz}], \text{ or } [48\text{ Hz}, 240\text{ Hz}])$$

Within this window:
- The monitor's VBlank period varies dynamically.
- The display controller begins scanout **immediately** when the GPU presents a frame.
- Frame delivery is judder-free, tear-free, and has zero artificial presentation delay.

However, if the engine renders faster than $f_{\text{max}}$:
- **VSync ON (`VK_PRESENT_MODE_FIFO_KHR`)**: The display driver leaves VRR and reverts to fixed VSync at $f_{\text{max}}$. Frames queue up in the driver/compositor backpressure buffer, spiking input latency by $2\text{--}3$ frames.
- **VSync OFF (`VK_PRESENT_MODE_IMMEDIATE_KHR`)**: The display tears because frames arrive faster than the physical scanout speed.

### 1.2 The VRR Ceiling Governor Equation

To stay permanently inside the VRR envelope, the engine must never exceed $f_{\text{max}}$, but must run completely unconstrained whenever rendering takes longer than the maximum refresh rate:

```
Framerate (FPS)
 ^
 |             [PENALTY ZONE: Driver Queuing or Tearing]
-+----------------------------------------------------------- f_max (e.g. 144 Hz)
 |   - - - - - [GUARD MARGIN: Δf ≈ 2 to 3 Hz] - - - - - - - -
-+=========================================================== f_ceiling (e.g. 141 Hz)
 |
 |             [ACTIVE VRR WINDOW: ZERO ARTIFICIAL WAIT]
 |             Monitor dynamically matches GPU render speed
 |
-+----------------------------------------------------------- f_min (e.g. 48 Hz)
 |             [LFC ZONE: Driver Frame Doubling]
 0-----------------------------------------------------------> Time
```

The target ceiling frequency $f_{\text{ceiling}}$ includes a guard margin $\Delta f$:
$$f_{\text{ceiling}} = f_{\text{max}} - \Delta f$$
$$\Delta f = \max\left(2.0, \; 0.02 \cdot f_{\text{max}}\right)$$

For common monitors:
- $144\text{ Hz} \implies \Delta f = 3.0\text{ Hz} \implies f_{\text{ceiling}} = 141.0\text{ Hz}$
- $165\text{ Hz} \implies \Delta f = 3.3\text{ Hz} \implies f_{\text{ceiling}} = 161.7\text{ Hz}$
- $240\text{ Hz} \implies \Delta f = 4.8\text{ Hz} \implies f_{\text{ceiling}} = 235.2\text{ Hz}$

### 1.3 Minimum Frame Duration (Maximum Speed Threshold)

Convert the ceiling frequency into a minimum frame duration $\Delta t_{\text{min}}$:
$$\Delta t_{\text{min}} = \frac{1000.0}{f_{\text{ceiling}}}\text{ ms} = \frac{10^9}{f_{\text{ceiling}}}\text{ ns}$$

At $141.0\text{ Hz}$:
$$\Delta t_{\text{min}} \approx 7.092\text{ ms} = 7\,092\,198\text{ ns}$$

### 1.4 The Governor Decision Rule

Let $t_{\text{prev}}$ be the timestamp when the previous frame completed presentation, and $t_{\text{now}}$ be the timestamp after the current frame finishes rendering and presents:

$$\tau_{\text{elapsed}} = t_{\text{now}} - t_{\text{prev}}$$

```cpp
if (tau_elapsed >= delta_t_min)
{
    // Frame is inside the VRR window (e.g. took 10 ms at 100 FPS).
    // Zero sleep: present immediately to allow the monitor to scan out.
    tau_wait = 0;
    t_prev = t_now;
}
else
{
    // Frame is rendering too fast (e.g. took 2 ms at 500 FPS).
    // Throttle just enough to stay at the ceiling without crossing f_max.
    tau_wait = delta_t_min - tau_elapsed;
    PrecisionSleep(tau_wait);
    t_prev = t_now + tau_wait;
}
```

---

## 2. File & Component Modification Inventory

| File Path | Status | Purpose |
| :--- | :--- | :--- |
| [`modules/PlatformSystem/include/PlatformTypes.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/include/PlatformTypes.hpp) | **MODIFIED** | Add `MaxRefreshRate`, `MinRefreshRate`, `SupportsVRR`, and `FramePacingMode`. |
| [`modules/PlatformSystem/src/Win32/PlatformDisplayInfo.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/Win32/PlatformDisplayInfo.cpp) | **MODIFIED** | Parse EDID Range Limits Descriptor (Tag `0xFD`) to extract $f_{\text{min}}$ and $f_{\text{max}}$. |
| [`modules/PlatformSystem/src/Linux/PlatformDisplayInfo.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/Linux/PlatformDisplayInfo.hpp) | **MODIFIED** | Add Linux stub/query for VRR range via DRM/XRandR. |
| [`modules/PlatformSystem/include/Swapchain.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/include/Swapchain.hpp) | **MODIFIED** | Expose `SupportsVRR()`, `MaxRefreshRate()`, `MinRefreshRate()`, and `RecommendedVrrCap()`. |
| [`modules/PlatformSystem/src/SwapchainImpl.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/SwapchainImpl.hpp) | **MODIFIED** | Store VRR capabilities in `SwapchainImpl`. |
| [`modules/PlatformSystem/src/SwapchainImpl.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/SwapchainImpl.cpp) | **MODIFIED** | Populate VRR capabilities from `PlatformWindowSystem`. |
| [`modules/PlatformSystem/src/Swapchain.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/Swapchain.cpp) | **MODIFIED** | Implement accessors forwarding to `SwapchainImpl`. |
| [`foundation/include/timing/FrameLimiter.hpp`](file:///c:/SoftwareDev/DiamondDogs/foundation/include/timing/FrameLimiter.hpp) | **MODIFIED** | Add `FramePacingMode`, `ConfigureVRR()`, and `lastPresentTime`. |
| [`foundation/src/timing/FrameLimiter.cpp`](file:///c:/SoftwareDev/DiamondDogs/foundation/src/timing/FrameLimiter.cpp) | **MODIFIED** | Implement dual-path pacing (`FixedCadence` vs. `VariableRefreshRate`). |
| [`tests/integration_tests/fixtures/VulkanScene.cpp`](file:///c:/SoftwareDev/DiamondDogs/tests/integration_tests/fixtures/VulkanScene.cpp) | **MODIFIED** | Automatically configure `FrameLimiter` for VRR if swapchain supports it. |
| [`tests/unit_tests/foundation/threading/test_frame_limiter.cpp`](file:///c:/SoftwareDev/DiamondDogs/tests/unit_tests/foundation/threading/test_frame_limiter.cpp) | **MODIFIED** | Add unit tests verifying zero-wait inside VRR and throttling at the ceiling. |

---

## 3. Step-by-Step Implementation Guide

### Step 1: Extend Platform Capability Types

**Target File**: [`modules/PlatformSystem/include/PlatformTypes.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/include/PlatformTypes.hpp)

1. Add `FramePacingMode` to define engine pacing behavior:
```cpp
enum class FramePacingMode : uint8_t
{
    /** @brief Hard-lock to exact desktop refresh rate. */
    FixedCadence = 0,
    /** @brief Unconstrained below max refresh rate, capped at (MaxHz - margin). */
    VariableRefreshRate = 1,
    /** @brief Custom user-defined FPS ceiling. */
    CustomCap = 2,
    /** @brief Unconstrained (benchmark mode). */
    Uncapped = 3
};
```

2. Update `DisplayRefreshRateCapabilities`:
```cpp
struct DisplayRefreshRateCapabilities
{
    float RefreshRate{ 0.0f };        // Current active desktop refresh rate (Hz)
    bool IsInteger{ true };           // True if refresh rate is effectively an integer
    float RoundedRefreshRate{ 0.0f }; // Rounded to nearest whole number
    float MinRefreshRate{ 0.0f };     // Minimum VRR refresh rate (Hz), or 0 if unsupported
    float MaxRefreshRate{ 0.0f };     // Maximum VRR refresh rate (Hz), or 0 if unsupported
    bool SupportsVRR{ false };        // True if display reports a variable refresh rate range
};
```

---

### Step 2: Query VRR Range via EDID in PlatformSystem

**Target File**: [`modules/PlatformSystem/src/Win32/PlatformDisplayInfo.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/Win32/PlatformDisplayInfo.cpp)

DiamondDogs already reads the raw 128/256-byte monitor EDID from the Windows registry via `GetEDIDFromRegistry()`. In standard VESA EDID:
- Bytes 54 to 125 contain four 18-byte **Descriptor Blocks**.
- When `block[0] == 0x00 && block[1] == 0x00 && block[2] == 0x00 && block[3] == 0xFD`, it is a **Display Range Limits Descriptor**.
- `block[5]` = Minimum Vertical Rate ($f_{\text{min}}$ in Hz, e.g. 48).
- `block[6]` = Maximum Vertical Rate ($f_{\text{max}}$ in Hz, e.g. 144).

Add a helper to extract VRR range:
```cpp
struct EDIDVrrRange
{
    bool HasRange{ false };
    float MinHz{ 0.0f };
    float MaxHz{ 0.0f };
};

EDIDVrrRange GetEDIDVrrRange(const std::vector<uint8_t>& edid_data)
{
    EDIDVrrRange range{};
    if (edid_data.size() < 128)
    {
        return range;
    }

    // Inspect the 4 descriptor blocks in the base EDID (offsets 54, 72, 90, 108)
    for (size_t offset = 54; offset + 18 <= 126; offset += 18)
    {
        if (edid_data[offset] == 0x00 && edid_data[offset + 1] == 0x00 &&
            edid_data[offset + 2] == 0x00 && edid_data[offset + 3] == 0xFD)
        {
            const uint8_t minRate = edid_data[offset + 5];
            const uint8_t maxRate = edid_data[offset + 6];
            if (maxRate > minRate && (maxRate - minRate) >= 10)
            {
                range.HasRange = true;
                range.MinHz = static_cast<float>(minRate);
                range.MaxHz = static_cast<float>(maxRate);
                return range;
            }
        }
    }
    return range;
}
```

In `DisplayInfoFromDisplayConfigMonitorInfo()`, populate the new fields:
```cpp
const EDIDVrrRange vrr = GetEDIDVrrRange(edidData);
if (vrr.HasRange)
{
    result.RefreshRateCapabilities.SupportsVRR = true;
    result.RefreshRateCapabilities.MinRefreshRate = vrr.MinHz;
    result.RefreshRateCapabilities.MaxRefreshRate = vrr.MaxHz;
}
else
{
    result.RefreshRateCapabilities.SupportsVRR = false;
    result.RefreshRateCapabilities.MinRefreshRate = monitor_info.ActiveRefreshRate;
    result.RefreshRateCapabilities.MaxRefreshRate = monitor_info.ActiveRefreshRate;
}
```

---

### Step 3: Expose VRR Capabilities on `Swapchain`

**Target Files**:
- [`modules/PlatformSystem/include/Swapchain.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/include/Swapchain.hpp)
- [`modules/PlatformSystem/src/SwapchainImpl.hpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/SwapchainImpl.hpp)
- [`modules/PlatformSystem/src/Swapchain.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/Swapchain.cpp)
- [`modules/PlatformSystem/src/SwapchainImpl.cpp`](file:///c:/SoftwareDev/DiamondDogs/modules/PlatformSystem/src/SwapchainImpl.cpp)

1. Add accessors to `Swapchain.hpp`:
```cpp
[[nodiscard]] bool SupportsVRR() const noexcept;
[[nodiscard]] float MinRefreshRate() const noexcept;
[[nodiscard]] float MaxRefreshRate() const noexcept;
[[nodiscard]] float RecommendedVrrCap() const noexcept;
```

2. In `SwapchainImpl`, store the queried values:
```cpp
bool SupportsVRR{ false };
float MinRefreshRate{ 60.0f };
float MaxRefreshRate{ 60.0f };
```

3. In `Swapchain.cpp`, implement `RecommendedVrrCap()`:
```cpp
float Swapchain::RecommendedVrrCap() const noexcept
{
    if (!impl || !impl->SupportsVRR)
    {
        return RefreshRate();
    }
    const float maxRate = impl->MaxRefreshRate;
    const float guardMargin = std::max(2.0f, 0.02f * maxRate);
    return std::max(30.0f, maxRate - guardMargin);
}
```

---

### Step 4: Implement VRR Governor in `FrameLimiter`

**Target Files**:
- [`foundation/include/timing/FrameLimiter.hpp`](file:///c:/SoftwareDev/DiamondDogs/foundation/include/timing/FrameLimiter.hpp)
- [`foundation/src/timing/FrameLimiter.cpp`](file:///c:/SoftwareDev/DiamondDogs/foundation/src/timing/FrameLimiter.cpp)

1. In `FrameLimiter.hpp`, add:
```cpp
public:
    void SetPacingMode(FramePacingMode mode) noexcept;
    [[nodiscard]] FramePacingMode PacingMode() const noexcept;
    void ConfigureVRR(double max_fps, double guard_margin = 3.0) noexcept;

private:
    FramePacingMode pacingMode{ FramePacingMode::FixedCadence };
    Clock::time_point lastPresentTime{};
    Clock::duration minFrameDuration{}; // Maximum speed threshold (delta_t_min)
```

2. In `FrameLimiter.cpp`, implement `ConfigureVRR()`:
```cpp
void FrameLimiter::ConfigureVRR(double max_fps, double guard_margin) noexcept
{
    if (max_fps <= 10.0)
    {
        max_fps = 60.0;
    }
    const double capFps = std::max(10.0, max_fps - guard_margin);
    SetTargetFramerate(capFps);
    minFrameDuration = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double, std::ratio<1, 1>>(1.0 / capFps)
    );
    pacingMode = FramePacingMode::VariableRefreshRate;
}
```

3. In `FrameLimiter::WaitNextFrame()`, implement the branch:
```cpp
void FrameLimiter::WaitNextFrame() noexcept
{
    if (pacingMode == FramePacingMode::Uncapped)
    {
        return;
    }

    const auto now = Clock::now();

    if (pacingMode == FramePacingMode::VariableRefreshRate)
    {
        if (!initialized)
        {
            lastPresentTime = now;
            initialized = true;
            return;
        }

        const auto elapsed = now - lastPresentTime;

        // If the frame took longer than minFrameDuration, it is inside the VRR window.
        // Present immediately with ZERO wait!
        if (elapsed < minFrameDuration)
        {
            const auto remainingWait = minFrameDuration - elapsed;

            // Coarse sleep if wait is larger than spinMargin
            if (remainingWait > spinMargin)
            {
                precisionTimer.SleepFor(remainingWait - spinMargin);
            }

            // Fine spin for the remaining sub-millisecond tail
            const auto targetWake = lastPresentTime + minFrameDuration;
            while (Clock::now() < targetWake)
            {
                #if defined(_M_X64) || defined(__x86_64__)
                _mm_pause();
                #elif defined(__aarch64__) || defined(_M_ARM64)
                __yield();
                #else
                std::this_thread::yield();
                #endif
            }
            lastPresentTime = targetWake;
        }
        else
        {
            // Frame was slower than max FPS ceiling; update baseline to current time
            lastPresentTime = now;
        }
        return;
    }

    // Default: FixedCadence deadline accumulation (existing implementation)
    ...
}
```

---

### Step 5: Integrate into `VulkanScene`

**Target File**: [`tests/integration_tests/fixtures/VulkanScene.cpp`](file:///c:/SoftwareDev/DiamondDogs/tests/integration_tests/fixtures/VulkanScene.cpp)

In the constructor and in `onSwapchainRecreated()`:
```cpp
if (swapchain != nullptr)
{
    if (swapchain->SupportsVRR())
    {
        // Monitor supports VRR: configure ceiling governor
        frameLimiter.ConfigureVRR(swapchain->MaxRefreshRate(), 3.0);
    }
    else
    {
        // Fixed refresh rate display: lock to detected refresh rate
        frameLimiter.SetTargetFramerate(static_cast<double>(swapchain->RefreshRate()));
        frameLimiter.SetPacingMode(foundation::FramePacingMode::FixedCadence);
    }
    frameLimiter.Reset();
}
```

---

## 4. Verification & Testing

### Unit Test Additions
In [`test_frame_limiter.cpp`](file:///c:/SoftwareDev/DiamondDogs/tests/unit_tests/foundation/threading/test_frame_limiter.cpp):

1. **Unconstrained VRR Passthrough**:
   Configure VRR with ceiling 141 Hz ($7.09\text{ ms}$). Simulate a slow workload taking $10\text{ ms}$. Verify that `WaitNextFrame()` does not add any extra sleep duration:
   ```cpp
   limiter.ConfigureVRR(144.0, 3.0); // cap = 141 Hz (~7.09ms)
   limiter.WaitNextFrame();          // Initialize baseline
   std::this_thread::sleep_for(std::chrono::milliseconds(10));
   const auto before = std::chrono::steady_clock::now();
   limiter.WaitNextFrame();
   const auto waitTime = std::chrono::steady_clock::now() - before;
   EXPECT_LT(std::chrono::duration_cast<std::chrono::microseconds>(waitTime).count(), 500);
   ```

2. **VRR Ceiling Throttling**:
   Simulate an instantaneous workload ($0\text{ ms}$). Verify that consecutive calls to `WaitNextFrame()` are spaced at least $7.0\text{ ms}$ apart.

### Visual & Telementry Verification
1. Run `OceanFft.exe`.
2. Inspect the frame time in the ImGui telemetry overlay.
3. On a 144 Hz G-Sync/FreeSync display, frame times should fluctuate naturally with workload without tearing or VSync buffering spikes. Fast camera movements will remain fluid.
