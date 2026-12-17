# HDR color pipe

## Status: step 4 part B next (2026-10-23, tenth session)

Part A and its README pass are committed (`5bcfc63a`). The two generated `.slang` files are untracked and ignored.
Lodestone C7, C8, C12 and C13 are adopted, so the "Waiting for Lodestone" list below is history. clang-cl still
fails in Lodestone: `src/compile/SymbolTable.cpp(128)` has a raw tab and a raw CR inside a string literal (`" <TAB><CR>"`),
and clang reads the CR as a line end. MSVC accepts it. The fix is the escapes `" \t\r"`, in the author's in-flight work.

The older status follows.

**Built and verified** (uncommitted unless `git status` says otherwise):
- Step 1: `tests/integration_tests/DisplayProbe` (read-only; `--platform` also prints PlatformSystem's view).
- Step 2: the capability fixes in `modules/PlatformSystem` (no display writes, SDR white in nits, DXGI first).
- Step 3: `modules/ColorPipe` (double CPU reference), `assets/shaders/common/Color/ddColor.slang`,
  `color_pipe_tests` and `ColorMathTest`. All pass on MSVC and clang-cl Debug.

**Every design question is answered** (see "Questions for the author"). Nothing blocks the design.

**Waiting for Lodestone:**
- **C13 (cross-module imports).** A module that imports `ddColor` from another folder cannot cook. This blocks step 4
  for any real consumer. `ColorMathTest/CMakeLists.txt` stages its files around it. Remove that staging when C13
  lands.
- **C8 (include paths)** also removes the generated-Slang-in-the-source-tree pattern (`ddColorGenerated.slang`,
  `OceanFftGenerated.slang`).

**Pick up here:**
1. Check `../Lodestone/docs/diamonddogs-requests.md` for C8 and C13. When C13 is done, remove the staging in
   `ColorMathTest/CMakeLists.txt`, cook `${COLOR_PIPE_SHADER_MODULE}` directly, and rerun `ColorMathTest` on both
   presets.
2. Step 4, the pipe skeleton. Opus designs it first. Then the port goes to Sonnet.
3. Step 5, metering: the author writes it, or she reviews it, after the walkthrough in this session's conversation.
   No agent writes metering code until she says so.
4. The math backport changes `ColorPipe`. `Vec3d` and `Mat3d` may move onto the new math, but only if it has double
   types. Check that before step 4.

**Small items left in PlatformSystem, for the author to decide:** `RetrievePlatformPrimaryDisplayInfo` returns an
arbitrary display when several are connected. `src/PlatformTypes.cpp` is not in the module's source list. clang-cl
warns about the unused `k_AdobeRgb` and `k_GuidDevinterfaceMonitor`.

## Goal

Shaders write scene-linear color, and they do nothing else. The color pipe owns everything from there to the
swapchain. It must feel like `ResourceContext`: the outside is simple, and the inside handles the complexity.

At creation the application states its preferences, as WebGPU's canvas configuration does. The pipe gets the best
match it can, and reports what it got:

```cpp
ColorPipeCreateInfo
{
    .PreferredOutput = DisplayOutput::Hdr,           // or Sdr
    .PreferredEncoding = DisplayEncoding::Hdr10Pq,   // or ScRgbLinear, SrgbNonlinear
    .Tonemapper = TonemapperKind::AgX,               // or KhronosNeutral
};
```

WebGPU's `toneMapping.mode` is only "standard" (clamp) or "extended" (pass values above 1). It selects no operator.
Our `Tonemapper` field adds the operator choice. That is our extension, not WebGPU behavior.

## The domains

The pipe is a domain transform pipe, the same shape as `SeaState`. Each stage is a pure function on the CPU side,
and each GPU stage has a CPU reference.

| # | Domain | Where | Notes |
|---|---|---|---|
| 0 | Input color: sRGB textures, sRGB UI picks, Kelvin, nits | material shaders, editor | Converted to AP1 at the point of use, through `ddColor` helpers. |
| 1 | Scene-linear AP1 | RGBA16F MSAA target, then the resolve | The working space. Shaders write here. |
| 2 | Exposed AP1 | final pass | Multiplied by 2^EV. The EV comes from a manual value or from auto-exposure. |
| 3 | Display-referred, in the tonemapper's own space | final pass | The tonemapper input space is a property of the tonemapper (see "Tonemappers"). |
| 4 | Display-linear, target primaries (Rec.709 or Rec.2020), in nits | final pass | Gamut mapping happens here. |
| 5 | UI composite | final pass | The UI is SDR, and it is composited at paper white. |
| 6 | Encoded | final pass, swapchain | sRGB OETF, PQ (ST 2084), or scRGB (1.0 = 80 nits). |

CPU side, after `SeaState`:
`ColorPipeSettings -> ResolveDisplayTarget(capabilities, swapchain) -> ResolveExposure -> BuildColorPipeParameters`.

`DisplayTarget` contains the values the curve needs: peak nits, paper white nits, black level nits, primaries, and
encoding. The SDR target is the same structure with peak = paper white.

## Feedback on the proposal

**AP1 as the working space: agreed.** Things to know:
- sRGB inputs (textures, UI color picks, the existing ocean constants) need a 3x3 to AP1. The `_SRGB` formats decode
  to linear Rec.709, so the matrix follows the sample.
- Light math in AP1 gives slightly different results than in Rec.709: multiplied albedos saturate differently. This
  is the accepted ACEScg behavior. It is a difference, not a defect.
- The luminance weights change. AP1 Y is (0.2722287, 0.6740818, 0.0536895), not the Rec.709 weights. Auto-exposure
  and any luminance math must take them from `ddColor`.

**Auto-exposure on `pyramid::MipGenerator`: agreed, with weighted metering.**
- A first pass writes a quarter-size rgba16f or rgba32f image: R = w * log2(Y), G = w. `Reduction::Average` reduces
  it to 1x1, and R / G is the weighted mean log luminance. The weight w gives center weighting, or it excludes the
  sky, with no change to the pyramid module.
- A one-thread pass adapts the EV over time (separate up and down rates) and writes it to a small buffer. The final
  pass reads that buffer. Nothing returns to the CPU, so there is no readback stall.
- A plain mean is fragile in the ocean scene: the sky and the sun glints are a large part of the frame. A histogram
  with percentile clipping is more robust. I propose the mean first, because it reuses the pyramid unchanged. A
  histogram can follow if the mean fails on real scenes.

**Exposure-balanced emitters (later, from the author's 343i "Intensity Balancing").** Effect lights (muzzle
flashes, shield pops, plasma) tuned in a dim scene disappear in sunlight, and the reverse is too bright. A per-light
balance k in [0, 1] cancels part of the exposure: written intensity = I * 2^(-k * EV). k = 0 is physical, and k = 1
keeps the light at a fixed screen brightness at any exposure. Material shaders read the EV from the adapt pass's
buffer through a `ddColor` helper. Only shaders that opt in pay for it, and they read the previous frame's EV, which
adaptation keeps smooth. The same helper serves a bloom threshold.

**The test shader: agreed.** Proposed content:
- a gray ramp in 1 EV steps around 18% gray (-10 to +10 EV);
- saturated AP1 and Rec.709 primaries swept up in exposure. This is the hue skew test ("blue goes purple"), and it is
  the case AgX exists to fix;
- a ColorChecker chart with published AP1 values;
- a blackbody sweep (1000 K to 12000 K);
- a nits ramp from paper white to the reported peak, for HDR displays;
- a split mode: one half is the HDR output, and the other half is the SDR output placed at paper white. This shows
  "looks the same on SDR and HDR" on one screen.

Agents cannot see an HDR display. For agents, the perceptual check is the SDR capture of this pattern, and the real
check is the numerical pipe below.

**The numerical pipe: agreed.** The validators rule applies: each check compares two independently derived answers.
- A CPU reference of every stage, in double: matrices, exposure, each tonemapper, gamut map, and each encode.
- A GPU test in the style of `OceanFftTest`: run the pipe on the test pattern and on random inputs, read back each
  stage, and compare to the CPU.
- Invariants that need no reference:
  - matrix round trips (sRGB -> AP1 -> sRGB) are identity within 1e-6;
  - PQ encode and decode round trip;
  - the tone curve is monotonic on the gray ramp;
  - achromatic input stays achromatic (chroma below a threshold);
  - 18% gray maps to the expected display value;
  - no NaN or Inf;
  - the output is in [0, peak];
  - hue drift is bounded on non-extreme inputs, measured in ICtCp or Oklab.
- FrameCapture's decoders get the same round-trip tests.

**One common Slang header: agreed.** `ddColor` (a module) contains input conversions, AP1 luminance, Kelvin to AP1,
and nits to scene units. Material shaders `import ddColor;` only when they take sRGB input. They never call a
tonemapper or an encode. The final pass is the only consumer of the tonemapper and encode code.
- Option: typed domains in Slang (`struct SceneLinearAP1 { float3 Value; }`), so a mix-up fails to compile. This is
  safer, but every shader then wraps its output. I recommend plain `float3` with the AP1 contract, and typed domains
  only inside the pipe's own code. This is question 9.
- `assets/shaders/common/ddTonemapping.slang` and `modules/PlatformSystem/src/Tonemapper.hpp` should be deleted,
  not fixed. Both have the Lottes math wrong:
  - the shader returns `ratio * color`, where the reference returns `tonemappedPeak * ratio`;
  - the C++ version never uses `tonemappedPeak`, and it uses `contrast` where the reference uses `saturation`.

**Tonemappers as an interface axis: agreed. This is a good fit.**
- `extern struct TONEMAPPER : ITonemapper` on the final pass gives one variant per operator. The pipe selects the
  variant through `rhi::ShaderLibrary` at runtime, so switching costs no recompile.
- Each implementation states its input primaries. The final pass converts AP1 to those primaries before the call:
  - Khronos PBR Neutral is defined on linear Rec.709;
  - AgX depends on your OCIO calibration (question 2).
- Two extra implementations cost little and help debugging:
  - `Passthrough` (clamp only);
  - `FalseColorEv`: exposure zones in false color. It shows what auto-exposure does.
- No AgX or Neutral code until you and I talk. Agreed, and this plan includes none.

**AgX source: `C:\SoftwareDev\AgX-S2O3-main` (Troy Sobotka; the sigmoid is Jed Smith's).** Read on 2026-10-22.
The UE5 fork with the author's AP1 changes is lost. The chain in `generate_config.py` is short:
1. Clamp negatives to 0 (`RangeTransform`).
2. The "compressed" inset matrix (`AgX_compressed_matrix`): it moves the sRGB primaries away from D65 by
   1 / (1 - 0.2), then converts sRGB into that wider space. It is a uniform inset with no rotation. Per-channel
   compressions exist and are all 0.
3. Log2 allocation from -10 EV to +6.5 EV around 0.18, normalized to [0, 1].
4. A per-channel 1D curve, `equation_full_curve`, with pivot x = 10 / 16.5 and y = 0.5, slope 2.0, and powers
   (3.0, 3.25). The script bakes it to a 4096-entry `.spi1d`, but it is an equation.
5. The output is treated as a 2.2-encoded sRGB display value. The BT.1886 view re-encodes 2.2 to 2.4. The Display P3
   view shows the same sRGB-gamut image on P3.

What this means for us:
- **Analytic, no OCIO and no 3D LUT.** Every step is a 3x3, a log2, or the closed-form curve. All of them run in
  the final pass directly. The inset matrix is a few lines of primaries math, so C++ can compute it at runtime.
  Then the inset, the EV range and the curve are live ImGui parameters. OCIO cannot give us that.
- **The Python becomes the oracle, not a build step.** It needs `colour-science` and `PyOpenColorIO`. We run it
  offline to write golden values for the CPU and GPU tests. This is an independent derivation, so the validators
  rule is satisfied.
- **Its basis is Rec.709.** The inset is built on sRGB primaries, and step 1 clamps negatives. AP1 input outside
  Rec.709 is therefore lost before the curve. To keep the wide gamut, build the inset on AP1 (or Rec.2020) primaries.
  A 20% inset of AP1 is still wider than Rec.709, so the look changes, and it needs your tuning.
- **It has no outset and no HDR.** The `HDR 1000` display entry has no transform behind it. The output never leaves
  Rec.709 gamut or the SDR range. For HDR we need two additions: a restore (outset) matrix after the curve, as in
  later AgX versions, and a curve whose top maps to peak / paper white.
- **License.** Neither repository has a license (GitHub `licenseInfo` is null for `AgX-S2O3` and
  `SB2383-Configuration-Generation`). With no license, all rights stay with the author. So we do not copy or vendor
  his code. We write our own implementation from the math, and we credit Sobotka and Jed Smith by name. Running his
  scripts locally as a test oracle is fine.

**SB2383 (`sobotka/SB2383-Configuration-Generation`, 2023), the base we use.** Read on 2026-10-22. It generalizes
S2O3:
- **The working space** (`working_space.py`, `create_workingspace`):
  1. Scale each source primary far out from white.
  2. Rotate it about white by a per-primary angle (default 4.5, -0.5, -2.0 degrees).
  3. Intersect the line back to white with the source gamut triangle.
  4. Inset each result toward white by a per-primary amount (default 0.15, 0.10, 0.10).
  5. Optionally, move the white point ("tinting").

  The source gamut is a parameter, `colourspace_in`, with BT.709 as the default. The wrapper `AgX_create_colourspace`
  does not pass it on, so Rec.2020 is a one-argument change there. In C++ this is 2D line math in xy, with no
  `shapely`.
- **The chain:** clamp negatives, then the working (inset) matrix, then log2 from -10 to +6.5 EV, then the sigmoid,
  then a 2.2 decode, then the inverse of a destination (outset) matrix, then a 2.2 encode.
  - The outset uses the same geometry as the inset, with its own amounts, and it runs in display-linear. That is
    our stage 4.
  - The final 2.2 encode is replaced by our encode stage.
  - This is probably the "stay out of linear until the ODT" shape you remember.
- **The sigmoid** (`sigmoid.py`, `calculate_sigmoid`) is a newer form of Jed Smith's curve:
  - a linear section through a pivot, with a slope (default 2.4);
  - a toe and a shoulder, each with a power (default 1.5) and an optional transition length;
  - toe and shoulder end points, `limits`, default (0, 0) and (1, 1).

  The pivot output is 0.18^(1/2.2), so mid gray lands at 18% of display white.
- **The HDR hook is `limits`.** Today the shoulder ends at (1, 1). For HDR, set the shoulder limit y to
  headroom^(1/2.2), where headroom = peak / paper white. The pivot stays put, so mid gray and the mid-tones are the same
  on SDR and HDR, and only the shoulder extends. That is the "looks the same on both" property. On this LG,
  headroom 1.72 gives a shoulder limit of y = 1.28.
- **The toe is where an OLED gains.** PQ has far more code values near black than a 2.2 encode. In HDR the toe limit
  can map the -10 EV floor to the panel's real black, and SDR keeps (0, 0). The DXGI minimum of 0.035 nits is not
  the panel's black (it is an OLED), so the black level needs the same override as the peak.
- **What becomes a live parameter:** per-primary rotation, inset and outset, tint, the EV range, the slope, the
  toe and shoulder powers and lengths, and the limits. All are in ImGui, and all are recomputed on the CPU, with no
  rebuild.
- **The oracle:** his scripts with `colourspace_in` set to Rec.2020, run locally with `colour-science`,
  `opencolorio`, `shapely` and `scipy`. They write golden matrices and curve samples for the tests.

**No mixed-precision color targets (author, 2026-10-22).** Every color target has the same precision in each
channel. `B10G11R11_UFLOAT` has 6 mantissa bits in R and G and 5 in B. After many low-opacity blends near zero, the
lost blue bit biases the result toward yellow (she debugged this on VFX particles). So:
- Scene, resolve and UI targets are RGBA16F or RGBA8 sRGB. They are never B10G11R11, and never E5B9G9R9 (one
  exponent shared by all channels, so the small channels of a saturated color lose precision).
- `A2B10G10R10` is allowed only as the swapchain encode target, because nothing blends into it. The UI composite
  happens in the final pass shader, not through hardware blending into the swapchain.
- Cost to measure: RGBA16F at 8x MSAA is 64 bytes per pixel, so about 236 MB at 2560x1440 and 530 MB at 3840x2160.

**The ImGui overlay changes with HDR.** Today ImGui draws straight into the swapchain image, in sRGB. On a PQ or
scRGB swapchain those colors are wrong.
- Proposal: ImGui draws into an RGBA8 sRGB UI target.
- The final pass composites the UI at paper white, then encodes.
- `ImGuiModule` changes its target only. It does not change its drawing.

**MSAA resolve of HDR values.** A box resolve of linear HDR gives aliased edges where very bright pixels meet dark
ones. The ocean's sun glints at 8x are that case. The known fix is a custom resolve (tonemap per sample, resolve,
inverse tonemap). Measure first. This is a later step, and I mention it now so that the 8x resolve does not surprise
us.

## Display probe results (2026-10-22, `tests/integration_tests/DisplayProbe`)

LG ULTRAGEAR+ on the RTX 4080, Windows HDR on:
- **Surface pairs:** `A2B10G10R10` + `HDR10_ST2084`, `R16G16B16A16_SFLOAT` + `EXTENDED_SRGB_LINEAR`, and the 8-bit
  and 10-bit `SRGB_NONLINEAR` pairs. There is no FP16 + PQ pair, so the top row of the score table never matches.
  `VK_EXT_swapchain_colorspace` and `VK_EXT_hdr_metadata` are both present.
- **DXGI `GetDesc1`:** color space 12 (`RGB_FULL_G2084_NONE_P2020`), 10 bits, 0.035 to 600 nits, full frame 600 nits.
  The primaries are close to P3 (R 0.676/0.323, G 0.256/0.685, B 0.146/0.055). The white point is 0.292/0.301, not
  D65.
- **DisplayConfig:** HDR active, not limited by policy. `SDRWhiteLevel` raw is 4350, which is 348 nits with
  1000 = 80 nits. That confirms the units bug: the current code stores 4350 as nits.
- **The panel is an OLED** (author). The reported 0.035 nit minimum and the 600 nit full frame peak are EDID values,
  not measurements: an OLED's black is near 0, and its full frame peak is lower than its small-window peak. So both
  values need a user override.
- **Headroom:** peak / paper white is 600 / 348 = 1.72, so 0.79 stops above SDR white. With the Windows SDR slider
  where it is, HDR highlights get less than one stop. The curve must be correct at this small headroom, and the
  paper white override matters.
- **The AMD iGPU** also enumerates, with SDR pairs only. Device selection must pick the 4080 for HDR.

## Display capabilities: two problems in the current code

1. **`PlatformDisplayInfo.cpp` writes display state during a query.** To find out whether HDR can be toggled, it
   calls `DisplayConfigSetDeviceInfo(SET_ADVANCED_COLOR_STATE)` with the current state (around line 410).
   - That is a system setting write inside a capability query. On some drivers a set with the same value still
     resets the mode (a black flash).
   - The application should never toggle Windows HDR, because that is the user's setting. `INFO_2` already reports
     `advancedColorLimitedByPolicy` for the read-only answer.
   - Proposal: remove the toggle probe and `hdrCanBeToggled`. This is question 7.
2. **`SDRWhiteLevel` units.** The code stores `SDRWhiteLevel` as nits. Microsoft documents the value as a multiplier
   where 1000 means 80 nits, so nits = value / 1000 * 80. The probe will show which is true on your machine.

**Calibration source order:**
1. The OS-calibrated values, which include the Windows HDR Calibration app: WinRT `AdvancedColorInfo`, or
   `IDXGIOutput6::GetDesc1`. Which of the two reflects the calibration app must be checked on your machine.
2. Then EDID. EDID peak values are often marketing numbers.
3. A user override.

Unix and macOS: the stubs return "SDR, sRGB, 80 nits". Today `Linux/PlatformDisplayInfo.cpp` exists; macOS gets an
empty stub. WebGPU is a later option. Its color model maps onto `DisplayTarget` with peak = paper white for
"standard" and peak > paper white for "extended".

`VK_EXT_hdr_metadata` has little effect on Windows in windowed mode, because DWM composites. We set it anyway.

**The swapchain score table** (`SwapchainImpl.cpp`) ranks `R16G16B16A16_SFLOAT` + `HDR10_ST2084` first. Windows
usually offers FP16 only with `EXTENDED_SRGB_LINEAR`, and 10-bit with `HDR10_ST2084`. The pipe must choose the
format and color space pair from its preferences, not from a fixed score table. The table can stay as the fallback
order.

## Capture

- PNG capture always runs the SDR encode, also when the display is HDR. This keeps agent captures deterministic and
  independent of the display.
- Optional: an EXR of scene-linear AP1 (stage 1) or of exposed AP1 (stage 2), for numerical checks. This needs an
  EXR writer, for example tinyexr, as a new `third_party` dependency. This is question 8.

## Steps

Each step lists who can do it. "Haiku" and "Sonnet" mean a subagent with a self-contained brief.

1. **Done (Haiku, 2026-10-22): display probe.** `DisplayProbe` reads Vulkan surface pairs, DXGI `GetDesc1` and
   DisplayConfig, and writes nothing. Results are above.
2. **Done (Sonnet, 2026-10-22): capability fixes.** The toggle probe is gone, SDR white reads 348 nits, DXGI is the
   preferred source with EDID as fallback, and `DisplayValueSource` records each value's origin.
   `DisplayProbe --platform` cross-checks PlatformSystem against the raw APIs.
   Still open: `RetrievePlatformPrimaryDisplayInfo` returns an arbitrary display when several are connected, and
   `src/PlatformTypes.cpp` is not in the module's source list. The original step text follows.
   **Capability fixes** (Sonnet, after question 7). Remove the toggle probe, fix the `SDRWhiteLevel` units, add the
   DXGI and WinRT source, and add the user override.
3. **Done (Sonnet, 2026-10-22): `ddColor` and the CPU reference.** `modules/ColorPipe`,
   `assets/shaders/common/Color/ddColor.slang` (matrices generated by `color_matrix_gen`), `color_pipe_tests`, and
   `ColorMathTest`. The GPU agrees with the CPU within about 2e-7 for the matrices, and within 5.3e-5 for PQ (float32
   conditioning). The Lodestone import limit is request C13. The test stages its files around that limit. The original
   step text follows.
   **`ddColor` and the CPU reference** (Sonnet). Matrices, AP1 luminance, PQ, sRGB, scRGB, Kelvin. Unit tests with
   the invariants above. No tonemapper yet.
4. **The pipe skeleton** (me, then Sonnet). `ColorPipe` with its create info, `DisplayTarget`, the RGBA16F target,
   the final pass with `Passthrough` and `FalseColorEv`, the UI target, and swapchain selection. OceanFft adopts it.
   Its fragment output contract becomes "AP1 scene-linear": you and I agree on that line first (question 1).
5. **Auto-exposure** (Sonnet). The metering pass, the pyramid reduction, and adaptation. GPU test against the CPU.
6. **Test pattern** (Sonnet). The shader and a `ColorPipeTest` executable with `--capture`.
7. **Tonemappers** (you and me first, then the port). Khronos PBR Neutral, then AgX with your OCIO script as a build
   step, in the same pattern as `ocean_fft_support.py`.
8. **Capture** (Sonnet). The SDR encode path for PNG, and EXR if you approve it.

## Step 4 design: the pipe skeleton (draft, 2026-10-22)

### What the code does today
- OceanFft renders at 8x MSAA into a color image of the swapchain's format, and resolves into the swapchain image.
  ImGui then draws into the swapchain image (`ImGuiModuleCreateInfo::ColorFormat` is the swapchain format).
- `OceanSurfaceFS` returns linear light that is already above 1 (the sun term is `x 8`), with alpha 0.9 over the
  seabed. The `_SRGB` swapchain does the encode in hardware. So today's shading output is linear Rec.709, which makes
  the move to AP1 one matrix at the output.
- PlatformSystem has no surface-format query. `Swapchain` exposes only the chosen `ImageFormat()` and `ColorSpace()`,
  and the score table picks the pair.

### Module layout
`modules/ColorPipe` gets two targets:
- `color_math`: today's double-precision CPU reference. It has no dependencies, so its tests stay fast and pure.
- `color_pipe`: the runtime pipe. It links `color_math`, `rhi_resources`, `rhi_system` and `platform_system`.

### The CPU stages (pure, unit-tested)
```cpp
namespace color
{
    enum class DisplayOutput : uint8_t { Invalid = 0, Sdr, Hdr };
    enum class DisplayEncoding : uint8_t { Invalid = 0, SrgbNonlinear, ScRgbLinear, Hdr10Pq };
    enum class TonemapperKind : uint8_t { Invalid = 0, Passthrough, FalseColorEv, KhronosNeutral, AgX };

    struct ColorPipePreferences { DisplayOutput Output; DisplayEncoding Encoding; TonemapperKind Tonemapper; };
    struct DisplayOverrides { std::optional<float> PeakNits; std::optional<float> BlackNits; std::optional<float> PaperWhiteNits; };
    struct SurfaceChoice { ImageFormat Format; ColorSpace Space; DisplayEncoding Encoding; };

    struct DisplayTarget
    {
        float PeakNits;        // SDR: equal to PaperWhiteNits
        float BlackNits;
        float PaperWhiteNits;
        Gamut Primaries;       // Rec709 for sRGB and scRGB, Rec2020 for PQ
        DisplayEncoding Encoding;
    };

    // picks the best available pair for the preferences; falls back toward SDR sRGB
    SurfaceChoice ChooseSurface(const ColorPipePreferences& preferences, std::span<const SurfaceFormatPair> available);
    // DisplayColorCapabilities + the chosen surface + overrides -> the numbers the curve uses
    DisplayTarget ResolveDisplayTarget(const DisplayColorCapabilities& capabilities, const SurfaceChoice& surface, const DisplayOverrides& overrides);
}
```
`ChooseSurface` gets a unit test that uses the LG's real list from the DisplayProbe results as test data.

### The GPU frame
1. **Scene pass** (the consumer's own): MSAA RGBA16F, resolved into the pipe's single-sample RGBA16F
   `SceneTarget`. Content: AP1 scene-linear.
2. **UI pass:** ImGui draws into the pipe's `UiTarget`, RGBA8 **UNORM** (not `_SRGB`), cleared to transparent.
   Dear ImGui's colors and its alpha blending assume sRGB-encoded values in a UNORM target. An `_SRGB` target would
   blend in linear light and change how the UI looks. The composite decodes the UI.
3. **Composite** (the pipe's final pass): a fullscreen triangle with a fragment shader that writes the swapchain
   image. It is a fragment pass, not compute, because swapchain images do not reliably support storage usage (an
   `_SRGB` format never does). Per pixel:
   1. AP1 x 2^EV;
   2. the tonemapper (the interface axis), which returns display-relative linear light in Rec.2020, where 1.0 is
      paper white and the maximum is PeakNits / PaperWhiteNits;
   3. Rec.2020 -> display primaries (Rec.709 for SDR and scRGB, with a clip for now; Rec.2020 for PQ);
   4. x PaperWhiteNits -> nits;
   5. the UI, decoded from sRGB and scaled to paper white, composited over the scene with its alpha;
   6. the encode axis: sRGB OETF (to a UNORM swapchain), nits / 80 (scRGB), or PQ.
4. **The EV** is a small GPU buffer that the composite reads. In step 4, the CPU writes it from a manual slider. In
   step 5, the adapt pass writes it. The composite does not change between the two.

### Permutations (Lodestone)
- `TONEMAPPER`: an interface axis, `extern struct TONEMAPPER : ITonemapper`, with `Passthrough` and `FalseColorEv`
  in step 4. Neutral and AgX come in step 7.
- `ENCODE`: an enum axis with three values.
- That is 2 x 3 variants in step 4 and 4 x 3 later. A change of tonemapper or encoding picks another variant at
  runtime, so nothing recompiles.

### The runtime object
```cpp
class ColorPipe
{
public:
    explicit ColorPipe(const ColorPipeCreateInfo& create_info);   // device, resources, library, swapchain, preferences, overrides
    [[nodiscard]] const DisplayTarget& Target() const noexcept;
    [[nodiscard]] ColorTargetView SceneTarget() const noexcept;    // the consumer resolves into it
    [[nodiscard]] ColorTargetView UiTarget() const noexcept;       // ImGui draws into it
    void SetExposureEv(float ev);
    void SetTonemapper(TonemapperKind kind);
    void SetOverrides(const DisplayOverrides& overrides);
    void RecordComposite(rhi::CommandBuffer& cmd, rhi::ImageViewHandle swapchain_view, rhi::GpuTimerBlock* timers);
    void OnSwapchainRecreated();
};
```
It also sets the HDR metadata from `DisplayTarget` through the swapchain.

### Changes outside ColorPipe
- **PlatformSystem:** a query of the surface's format and color space pairs before the swapchain exists, and a way
  to create the swapchain with an explicit pair. The score table stays as the fallback.
- **OceanFft:**
  - the MSAA target becomes RGBA16F and resolves into `SceneTarget`;
  - ImGui's `ColorFormat` becomes the UI target's format;
  - the frame calls `RecordComposite`;
  - the panel gains exposure, tonemapper and override controls.
- **The ocean shaders:** `OceanSurfaceFS` and `SeabedFS` multiply their final color by `Rec709ToAp1` (from
  `ddColor`). The clear color converts the same way. Nothing else in the shading changes. Its internals move to AP1
  later, by the author.

### The test: `ColorPipeTest` (headless)
- Fill `SceneTarget` with a known AP1 pattern (the gray ramp and the primaries sweep).
- Fill `UiTarget` with a known RGBA8 pattern.
- Run the composite into offscreen images of each encoding's format (not the swapchain).
- Read them back, and compare with a CPU reference of the whole composite, built on `color_math`. Tolerances come
  from the format: 8-bit sRGB, 10-bit PQ, FP16 scRGB.
- This is the numerical pipe from the plan, covering Passthrough and FalseColorEv now, and each tonemapper as it
  lands.

### Step 4 questions for the author

**Part A done (Sonnet, 2026-10-22, uncommitted):** `color_math` / `color_pipe`, `ChooseSurface`,
`ResolveDisplayTarget`, the PlatformSystem surface query and explicit-pair creation, `ColorComposite.slang`
(`TONEMAPPER` x `ENCODE` = 6 variants), `color::ColorPipe`, and `ColorPipeTest`. The worst error is 0.56 codes
(UNORM) and 1 half ulp (scRGB). The display parameters are push constants, and the EV buffer is filled in-queue.
Also fixed: `ToVkFormat` had no BGRA8 case. **Open for part B:** the windowed `TargetSwapchain` path and
`OnSwapchainRecreated` have not run yet, `FullscreenDrawState` duplicates OceanFft's `ShaderObjectState`, and the HDR
metadata uses container primaries (see the conversation). Part A cost 584k Sonnet tokens over 40 minutes.

**Answered (2026-10-22): the author accepted 4a-4e as written.** The port goes to Sonnet after the Lodestone
follow-up (C7, C8, C12, C13) lands, because both change `modules/ColorPipe/CMakeLists.txt`.

- **4a.** Two targets in `modules/ColorPipe` (`color_math` and `color_pipe`), or two modules?
- **4b.** The surface-format query and explicit-pair creation in PlatformSystem: may the port add them, or do you want
  to?
- **4c.** The UI target as RGBA8 UNORM holding sRGB-encoded values, to keep Dear ImGui's blending as it looks today?
- **4d.** The SDR swapchain as UNORM with the OETF in the shader, so that all three encodings are shader-side. The
  alternative is `_SRGB` with a hardware encode, which makes the SDR path a special case.
- **4e.** In step 4, the ocean shaders change only at their output (one `Rec709ToAp1`). Is that inside your line?

## Questions for the author

**2026-10-22: the author accepted every recommendation below** (1, 4, 5, 6, 8 with tinyexr, 9, 10). Steps 2 and 3
are done. Metering (step 5) waits for her: she wants to understand it before any agent writes it. The walkthrough
covered the log average, the w·log2(Y) / w weighting trick on the pyramid, adaptation with
`1 - exp(-dt * rate)`, and when a histogram is worth building.

1. **The ownership line.** Your ocean fragment shading writes AP1 scene-linear and has no encode. The sRGB constants
   in it convert through `ddColor`. Is that the line?
2. **Answered (2026-10-22): AgX form.** SB2383, analytic, with the inset and outset built on Rec.2020 primaries.
   AP1 stays the working space.
3. **Answered (2026-10-22): AgX on HDR.** The shoulder limit y = headroom^(1/2.2), the pivot fixed, and the toe
   limit from the black level in HDR. Open: Khronos Neutral has no HDR form (question 10).
4. **Paper white.** Is it the Windows SDR white level by default, with a slider to override it?
5. **UI.** Is ImGui in an sRGB UI target, composited at paper white, acceptable?
6. **Metering.** Weighted mean of log luminance first, and a histogram only if it fails?
7. **Answered (2026-10-22): toggle probe.** Remove it. The author is removing it herself.
8. **EXR.** Do you want an EXR capture, and is tinyexr acceptable as a dependency?
9. **Typed domains.** Plain `float3` in material shaders, with typed domains only inside the pipe?
10. **Khronos Neutral on HDR.** It has no HDR form. Proposal: SDR only at first, and on an HDR display it runs as
    SDR placed at paper white. A comparison tonemapper does not need its own HDR extension.
