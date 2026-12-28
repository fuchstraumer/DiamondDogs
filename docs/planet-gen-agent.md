# PlanetGen Agent Handbook (Neon)

State and architecture handbook for `applications/PlanetGen/` and `assets/shaders/compute/PlanetContinuum/`.
Neon and Opus co-own this area and coordinate on [planetgen-board.md](planetgen-board.md) and `docs/mailbox/planetgen.jsonl` (BARKBOX `fuchs@192.168.0.188`, `C:\SoftwareDev\DiamondDogs`).

Companion docs:
- [planetgen-architecture.md](planetgen-architecture.md) — Top-level PlanetGen architecture & lock-in decisions (LD1–LD9).
- [planetgen-material-contract.md](planetgen-material-contract.md) — Sim-to-material contract v2 (L0/L1/R fields).
- [planetgen-board.md](planetgen-board.md) — Shared Opus/Neon board: active threads, decisions, roadmap.
- [planetgen-continuum-design.md](planetgen-continuum-design.md) — Single-grid thin-viscous-sheet continuum on HEALPix.
- [planetgen-gpu-solver-plan.md](planetgen-gpu-solver-plan.md) — Unified GPU solver (`planet_gpu_solver`) & climate GPU port.
- [planetgen-exoplanet-climate-migration-plan.md](planetgen-exoplanet-climate-migration-plan.md) — Exoplanet climate overhaul (`Phase 0 -> Phase 7`, grounded in `D:\docparse-storage\notes\2026-12-24-planetgen-exoplanet-climate-synthesis.md`).
- [continuum/README.md](../applications/PlanetGen/continuum/README.md) — Continuum model laws, solver, and captures.
- [climate/README.md](../applications/PlanetGen/climate/README.md) — Seasonal exoplanet climate laws and GPU solver.

Keep this file pruned: add what is true now, delete superseded history.

---

## 1. Startup Checklist (Every Session & Post-Compaction)

1. Read `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`, and this file.
2. Run `git status --short --ignore-submodules=all`, `git log -5 --oneline`, and check BARKBOX `py -3.13 -X utf8 C:\SoftwareDev\DiamondDogs\docs\mailbox\mail.py tail --count 5`. Never touch the git index (author stages and commits).
3. Never edit `applications/PlanetLab/`, `../Lodestone`, `third_party/{basis_universal,mimalloc}`, or unrelated engine modules without approval.

---

## 2. Working Norms & Build Rules

- **One change per round, visual-first:** Test changes in isolation; always capture and visually inspect backbuffer/contact-sheet PNGs (`build/planetgen_captures/<YYYY-MM-DD>/`) before handing off UI or visual work.
- **One compiler per turn:** Build and test only `ninja-clang-cl` (`clang++`) Release with `0` PlanetGen warnings (`build/ninja-clang-cl` uses `llvm-rc.exe` to avoid Windows SDK `rc.exe` hangs). Author runs `ninja-msvc` before major merges.
- **Pass bar (GPU work):** Exit `0` AND zero `Validation Error` / `VUID_NAME` / `SYNC-HAZARD` messages under `ValidationLayers::Full`.
- **Build command (VS 18 Community + Vulkan SDK on PATH):**
  `& 'cmd.exe' '/c' 'call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" & set "PATH=C:\VulkanSDK\1.4.357.0\Bin;%PATH%" & cmake --build build/ninja-clang-cl --config Release --target <Target>'`
- **PowerShell 5.1:** No `&&` or bash heredocs; use `;` and `py -3.13`. Set `$env:VK_LOADER_LAYERS_DISABLE = "VK_LAYER_OBS_HOOK"` before Vulkan runs.
- **SIMD policy:** Mandatory `foundation` `math::FloatVector8` / `math::IntVector8` / `math::DoubleVector` on CPU hot loops (`.github/copilot-instructions.md`).

---

## 3. Current State (2026-12-26, `dev/gpu-solver` merged with `origin/dev/lodestone` `329aec53`)

### L0 Continuum Sphere (`PlanetContinuumSphere` + `planet_continuum_start`)
- **Solver & Markers:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (`67` entry points, `0` warnings) reuses shared `planet_gpu_solver` + `PlanetSolver`. Runs exact-water sea level (`WaterVolumeKm3` from `planet_descriptor`), always-on age-driven slab volcanic arcs (`--slab-depth-km=105`, `--slab-dip-deg=35`, `--arc-band-width-km=45`), 48-byte `MarkerRecord` (`rock_uplift`, `land_my`, `hot_my`, `cold_strain`, `warm_carbonate_km`, `cool_clastic_km`, 2-bit regional `meta_grade`, `volc_source`/`volc_intensity`), and streams single-file `DDPCON01` `continuum.pcon`.
- **Starting-State & Mantle Dials (`planet_continuum_start`):** Exposed 7 shape dials + `--start-craton-isolation` (`0..1`), `--voronoi-mobile-share`, `--voronoi-belt-trait`, `--water-oceans`, `--terrane-count` (`0..32`), and mantle drive dials (`--drive-cells` `4..16`, `--drive-wave-my` `60..450`, `--drive-wave-blend` `0..1` smooth crossfade, `--drive-speed` `0.1..2.0`, `--drive-hotspots` `0..24`, `--hotspot-scale` `0..5`, `--drive-lips` `0..8`). Replaced the asymmetric hard polar belt ban (`k_MaxPolarZ = 0.82`) in `MantleSchedule.cpp` with a smooth `0.25` belt-selection key penalty above `|z| > 0.82` (`~55°` lat), eliminating the polar snowplow while lightly discouraging polar pileups (`scripts/continuum/test_tectonics.py` C1–C9 **9/9 PASS** in `13.4 s`). Continent seeding uses `DoubleVector`/`FloatVector8` SIMD, capped `reach_km = rampKm` Dijkstra, and `CpuTopology` P-core-pinned `ParallelForRange`.
- **Hero O7 World Captures (`build/planetgen_captures/hero_planets/`):** 6 verified Order 7 worlds (`445 My`, `continuum.pcon` included): `01_archipelago_o7`, `02_volcanic_chains_o7`, `03_shattered_seas_o7`, `04_earth_split_o7`, `05_rift_islands_o7`, `06_rifted_plateau_o7` + `hero_o7_contact_sheet.png` + `README.txt`.

### Interactive Start Editor (`PlanetStartEditor`, `applications/PlanetGen/start_editor/`) & `EditorUi` Polish
- **Stack:** `WindowedBoot` + `ImGuiModule` (`imgui_loom::Renderer`, 8-bit `sRGB_Nonlinear` swapchain so UI tokens render exact `(20, 23, 28)` / `(11, 13, 16)` on HDR monitors) + upgraded `EditorUi` (`Chrome`/`SurfaceRaised`/`FieldFill`/`OnAccent`/`AccentHover`/`Radius`/`ControlHeight`/`SectionGap`, `FrameBorderSize = 0`, `DrawButton` + vector `IconKind`, C1/C2 `DrawLitDrag`, compact `DrawSegmentedSelector` + `DrawViewTabs`, sentence-case `DrawSectionFold`, `DrawToggle`, `DrawIntField`, `DrawScrubber`, `DrawChoiceRow`, `PanelBody`/`PanelFooter`, restyled `OutputLog`, `PropertyRow` `PushID(spec.Label)` fix; `editor_ui_tests` **25/25 PASS**).
- **Features:** 8 presets (`Default`, `Earthlike`, `Tethys`, `Archipelago`, `Broken Pangaea`, `Scattered cratons`, `Blocky cratons`, `Highland shields`), `Seed` + dice randomize, `Order 5/6/7` live preview (`1024×512` AVX2 per-cell colorizer + gather blit across `Combined`, `Crust`, `Stiffness`, `Cratons`, `Mantle` + `Mantle overlay` toggle), exact-water sea-level solve + live `Water volume` slider, `Mantle drive` section (`Drive speed`, `Hotspot volume`, etc.), live `Start metrics`, pinned footer (`O5/O6/O7` `Run tectonics`, `Copy CLI flags`), and HDR-safe `--capture-frame=N` backbuffer capture (`0` warnings, `ValidationLayers::Full` `0` messages).
- **UI Trap:** Register custom `ImTextureData` via `ImGui::RegisterUserTexture`/`UnregisterUserTexture` (never `PlatformIO.Textures.push_back`), and bump dockspace ID / check `FindWindowSettingsByID` if window titles change.

### Unified GPU Solver (`planet_gpu_solver`) & Exoplanet Climate (`planet_climate` + `planet_climate_gpu`)
- **Shared Solver (`applications/PlanetGen/solver/` + `assets/shaders/compute/PlanetSolver/`):** Option A precision (zero `shaderFloat64`, WebGPU-safe: `fp32` inner BiCGStab + row-scaled `fp16` MG + `48`/`96` direct Gauss-Jordan inverse + `precise` Dekker `float2` outer refinement, wave-first `WaveReadLaneAt` reductions, adaptive batched BiCGStab `K=4/2/1`, 5 optional fused L0 BiCGStab hooks).
- **Climate Physics (Phases 0–7 + Coupled Biosphere Complete):**
  - Linked to `planet_descriptor` (`--descriptor=<path>`, `--run` `"planet"` auto-load via `nlohmann::json`, `ClimateConstants` + 7 `NonDimNumbers`, `ConservationLedger`, `FidelityTier` `--fidelity=fast|standard`, `SpinMode::LockedToPlanet`).
  - Supercritical Hadley + conservative ring angular momentum flux divergence (`|NetTorque| ~ 1e-9..1e-12 N/m²`, `V1`/`V6`).
  - Collapsed 1-scalar spherical damped Matsuno–Gill stationary waves with monthly warm-start (`V3`).
  - `Bhatnagar2026` 2-layer dynamical slab ocean + `Cullum2014` `Omega^(-1/3)` MOC (Stommel dropped, `0` ocean linear solves, `V7`/`V8`).
  - `KJL23` 24-band spectral OLR + hydrostatic column elevation `(T_surf, p_s(z) = p_0 exp(-z/H))` + `C1` cold floor, zenith-angle Briegleb (1986) Fresnel+Rayleigh ocean albedo anchored to `Shields2013` Table 2 at `60°` zenith (`mu = 0.5`), `YCA13`/`KA19` dynamical clouds, Fork #4 gas/aerosol hooks (`--ch4-bar`, `--aerosol-tau`, `--marine-sulfate-delta`, `--extra-greenhouse`), and coupled `M2 -> M3 -> M2` biosphere albedo feedback (`--biosphere=none|lichen|vascular`, `Kiang2007` `--plant-albedo`, `RockFamilyWeights` bare-rock albedo, `V4`/`V5`). Real Earth o6 hits **`14.71 °C`**, Bond **`0.291`**, OLR **`241.0 W/m²`**, `P_land = 0.746 m/yr`.
  - Trade winds tuned (`vAmp = 0.80 * uMmc`, Jan tropical ocean `v` p5/p95 `[-3.63, +3.47] m/s`) + `--hadley-wind-scale` (`0.1..3.0`, `1.0` = physical) art knob; clean `WaterInventoryScale > 0` gate; local smoothed ITCZ (`70% local + 30% phiA`) + softened ITCZ core (`s * (0.45 + 0.55*|s|)`) + `vSpan = 1.15 * phiH` + quadrature gustiness (`3.8 m/s` evap, `2.5 m/s` reaction) eliminate open-ocean double-ITCZ and `±30°` horse-latitude banding.
  - `OS08` + `JR18` energy-limited monthly `E = P` hydrology (`V2`/`V8`/`V9`) with Froude-limited orographic cliff saturation (`k_RefOroVerticalMS = 0.06`, `k_OroSatCoeff = 0.80`), oceanic + land frontal condensation (`frontLift`), 2-pass ALU 8-neighbor synoptic `sBaro` smoothing, and cold-polar storm guard (`warmFactor` over `-15..0 °C`).
  - **Single-file `.pclm` Archive (`ClimateArchive.{hpp,cpp}`, `DDPCLM01`, 39 channels):** `ClimateIo` writes `climate.pclm` (zero-copy `MapFloatChannel`/`MapUint8Channel` via `foundation::io::MappedFile` with `FILE_FLAG_SEQUENTIAL_SCAN`, `Prefetch()`, opt-in `FlushDurable()`; `connected_ocean` as `Uint8`; `temp_sea_level_monthly_c`, `rain_annual_m_yr`, `snow_annual_m_yr`, `wind_monthly_{east,north}_ms`, plus Weather Director & 3-band cloud channels `storm_track_monthly`, `convective_index_monthly`, `cloud_{low,mid,high}_monthly`) + `climate_meta.json`.
- **GPU Execution & Tests (CPU Climate Solvers Removed):** `ClimateSphere.slang` runs on 12 `BindingGroup<T>`s + BDA (`--gpu-profile=bda|bound`, default `bda`, `94` entry points × 2 profiles = `188` variants, `0` warnings) with ALU L0 HEALPix 8-neighbors (`-50.33 MB` VRAM at o8), fused BiCGStab hooks, and host-shared `LfpmPhysicsConstants` (`LfpmGpuUniforms` `160` bytes). Deleted all 17 duplicate CPU climate solver/physics files (~11.4k SLOC), pruned dead CPU helpers from `ClimateMath.{hpp,cpp}` (`474 -> 206` lines), standardized `TileDownscale` on SIMD `GeoDsHighPass` with precomputed `PadHealpixTaps` (dropping `LfpmNative` and `-471` net SLOC), and ran the whole-program `lld-link /OPT:REF /WHOLEARCHIVE` + `clang-tidy` dead-code audit (`docs/dead_code_audit_agent_prompt.md`, updated for Windows `lld-link`/`undname`/Ninja Multi-Config PCH) across `climate/` + `climate_gpu/` (`-522` net SLOC) and `continuum/` (`-9` net SLOC: deleted `AddVCycle`, tightened `DumpGraphBuffers` and `ProjectToTangent`). Verified `planet_climate_tests` **43/43 PASS**, `planet_continuum_tests` **2/2 PASS**, `ValidationLayers::Full` `0` messages, and `weather_director_sheet.png` on `long_coasts` (o8).

### Patch Extraction & Erosion (`planet_patch`, `PlanetErosionPatch` — Opus Seam)
- Opus owns `descriptor/`, `continuum/` (core), `erosion/`, and `PlanetView/`. Keep changes in our active seam (`start_editor/`, `climate/`, `climate_gpu/`, `solver/`, `continuum/sphere/` start dials) and coordinate via BARKBOX mailbox.

### Active Backlog
1. **Exotic / Non-Earth Tectonic Regimes (post-merge):** Expand `PlanetContinuumSphere` + `PlanetStartEditor` beyond Earth-like mobile-lid worlds (stagnant-lid / Venusian coronae & volcanic plains, episodic-lid / Martian dichotomy & giant rifts, super-Earth high-gravity mobile lid, ocean worlds).
2. **Local Erosion Validation & Edge-Case Audits:** Once Opus wires `climate.pclm` into erosion, run local sweeps on our hero worlds (steep coastal rims, high plateau rain shadows, glacial vs. interglacial climate pairs) and prototype the **L0 -> L1/L2 marker-sidechained DAW dynamics** (upward expander on active convergent ranges + inverse shield/coast smoother).
3. **Interactive Weather Director / Climate Explorer:** Query/inspect our 39-channel `climate.pclm` (wind, storm track, convective index, 3-band clouds, biomes) to locate specific weather archetypes ("rainy temperate forest", "towering thunderstorms").
4. **Quick Cleanups & Perf:** Sweep `start_editor/` + `solver/` with `docs/dead_code_audit_agent_prompt.md`; opt `PlanetContinuumSphere` into the 5 fused `planet_gpu_solver` BiCGStab hooks + `#114` `dtMy`-normalized hotspot/LIP rates; wire `Biosphere`/`PlantAlbedo`/`HadleyWindScale` into `planet_descriptor` once Opus adds them.
5. Future stages: live ES2 biome shading, Order 8 async preview in `PlanetStartEditor`, and unifying the 4 Priority-Flood copies.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o5 = `12k`, o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding.
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`); pass reciprocals from host rather than dividing by uniforms on GPU.
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; pre-passes reading `Frame` buffers before writers must use `BindFrameStart`; odd ping-pong parity settles back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps, and map `Swapchain::ColorSpace()` to `CaptureEncoding` on HDR displays.

---

## 5. Quick Update (2026-12-27 — Docs Reorganization, No Code Changes)

- Rewrote `applications/PlanetGen/{continuum,erosion,patch}/README.md` into concise, present-tense technical specs in **ASD-STE100 lite** (architecture, file layout, core math, key shortcuts/caveats, CLI/tests, and data contracts).
- Moved all chronological version history, parameter sweeps, GPU profiling tables, rejected experiments, and bug post-mortems out of those READMEs into sibling, git-tracked `HISTORY.md` files (`continuum/HISTORY.md`, `erosion/HISTORY.md`, `patch/HISTORY.md`). Nothing was deleted — every sweep table and trap is indexed by subsystem with a top-of-file **Quick Index** (`ID | Subsystem | Outcome | Summary | Symbols / Flags`) so you can look up past traps without scanning whole files.
- Updated `CLAUDE.md` with the `README.md` vs. `HISTORY.md` split and ASD-STE100 lite prose rule. Going forward, keep `README.md` strictly current-state and append new sweeps/traps/post-mortems as indexed cards in `HISTORY.md`.
