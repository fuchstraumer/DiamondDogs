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

## 3. Current State (2026-12-25, `dev/gpu-solver` merged with `origin/dev/lodestone`)

### L0 Continuum Sphere (`PlanetContinuumSphere` + `planet_continuum_start`)
- **Solver & Markers:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (`67` entry points, `0` warnings) reuses shared `planet_gpu_solver` + `PlanetSolver`. Runs exact-water sea level (`WaterVolumeKm3` from `planet_descriptor`), always-on age-driven slab volcanic arcs (`--slab-depth-km=105`, `--slab-dip-deg=35`, `--arc-band-width-km=45`), 48-byte `MarkerRecord` (`rock_uplift`, `land_my`, `hot_my`, `cold_strain`, `warm_carbonate_km`, `cool_clastic_km`, 2-bit regional `meta_grade`, `volc_source`/`volc_intensity`), and streams single-file `DDPCON01` `continuum.pcon`.
- **Starting-State Dials (`planet_continuum_start`):** Exposed 7 shape dials (`--start-macro-freq`, `--start-warp-amp`, `--start-warp-freq`, `--start-macro-weight`, `--start-detail-freq`, `--start-noise-gain`, `--start-coast-ramp-km`, `--start-thick-spread-km`, `--start-craton-outline`, `--voronoi-mobile-share`, `--voronoi-belt-trait`, `--water-oceans`) with bit-exact defaults (`scripts/continuum/test_tectonics.py` C1–C9 **9/9 PASS**).

### Interactive Start Editor (`PlanetStartEditor`, `applications/PlanetGen/start_editor/`)
- **Stack:** `WindowedBoot` + `ImGuiModule` (`imgui_loom::Renderer`) + `EditorUi` (`dd::ui`) + shared `planet_continuum_start` (`/arch:AVX2`).
- **Features:** 4 presets, `Seed` + `Random`, live `Order 5/6` `1024×512` equirectangular preview (`Combined`, `Crust`, `Stiffness`, `Cratons`), exact-water sea-level solve + live `Water Volume` (`0.05–2.00 oceans`, default `0.80`) slider, flooded continental shelf shading, live `Start Metrics` (`Dry Land %`, `Flooded Shelf %`, `Crust Share %`, `Sea Level`, `Coast Roughness`), `Copy CLI Flags`, async `ChildProcess` `Run Tectonics` (`Order 5/6`, `--capture-every-my=5`) with live `sheet_*.png` polling + timeline scrubber, and HDR-safe `--capture-frame=N` backbuffer capture.
- **UI Traps:** Register custom `ImTextureData` via `ImGui::RegisterUserTexture`/`UnregisterUserTexture` (never `PlatformIO.Textures.push_back`); wrap standalone `dd::ui::PropertyRow` calls in `ImGui::PushID`/`PopID` until `UiLayout.cpp:741` pushes `spec.Label`.

### Unified GPU Solver (`planet_gpu_solver`) & Exoplanet Climate (`planet_climate` + `planet_climate_gpu`)
- **Shared Solver (`applications/PlanetGen/solver/` + `assets/shaders/compute/PlanetSolver/`):** Option A precision (zero `shaderFloat64`, WebGPU-safe: `fp32` inner BiCGStab + row-scaled `fp16` MG + `48`/`96` direct Gauss-Jordan inverse + `precise` Dekker `float2` outer refinement, wave-first `WaveReadLaneAt` reductions, adaptive batched BiCGStab `K=4/2/1`, 5 optional fused L0 BiCGStab hooks).
- **Climate Physics (Phases 0–7 + Coupled Biosphere Complete):**
  - Linked to `planet_descriptor` (`--descriptor=<path>`, `--run` `"planet"` auto-load via `nlohmann::json`, `ClimateConstants` + 7 `NonDimNumbers`, `ConservationLedger`, `FidelityTier` `--fidelity=fast|standard`, `SpinMode::LockedToPlanet`).
  - Supercritical Hadley + conservative ring angular momentum flux divergence (`|NetTorque| ~ 1e-9..1e-12 N/m²`, `V1`/`V6`).
  - Collapsed 1-scalar spherical damped Matsuno–Gill stationary waves with monthly warm-start (`V3`).
  - `Bhatnagar2026` 2-layer dynamical slab ocean + `Cullum2014` `Omega^(-1/3)` MOC (Stommel dropped, `0` ocean linear solves, `V7`/`V8`).
  - `KJL23` 24-band spectral OLR + `C1` cold floor, `Shields2013` F/G/K/M albedos, `YCA13`/`KA19` dynamical clouds, Fork #4 gas/aerosol hooks (`--ch4-bar`, `--aerosol-tau`, `--marine-sulfate-delta`, `--extra-greenhouse`), and coupled `M2 -> M3 -> M2` biosphere albedo feedback (`--biosphere=none|lichen|vascular`, `Kiang2007` `--plant-albedo`, `RockFamilyWeights` bare-rock albedo, `V4`/`V5`).
  - `OS08` + `JR18` energy-limited monthly `E = P` hydrology (`V2`/`V8`/`V9`).
- **GPU Execution & Parity:** `ClimateSphere.slang` runs on 12 `BindingGroup<T>`s + BDA (`--gpu-profile=bda|bound`, default `bda`, `92` entry points × 2 profiles = `184` variants, `0` warnings) with ALU L0 HEALPix 8-neighbors (`-50.33 MB` VRAM at o8) and fused BiCGStab hooks. Verified `planet_climate_tests` **52/52 PASS**, `ValidationLayers::Full` `0` messages, CPU/GPU `T/P corr = 1.0000000`. Wall times (`two_island`, `--validation=none`, 2-pass coupled): `o6 fast` `~490 ms` (`57.8 ms` GPU), `o6 std` `~606 ms`, `o8 std` **`~5.68 s`** (`m2 1066 ms`, `m3 1220 ms`).

### Patch Extraction & Erosion (`planet_patch`, `PlanetErosionPatch` — Opus Seam)
- Opus owns `descriptor/`, `continuum/` (core), `erosion/`, and `PlanetView/`. Keep changes in our active seam (`start_editor/`, `climate/`, `climate_gpu/`, `solver/`, `continuum/sphere/` start dials) and coordinate via BARKBOX mailbox.

### Active Backlog
1. `PlanetStartEditor` UI polish + `EditorUi` improvements (awaiting Duet review).
2. Opt `PlanetContinuumSphere` into the 5 fused `planet_gpu_solver` BiCGStab hooks + `#114` `dtMy`-normalized hotspot/LIP rates before the next o8 continuum run.
3. Climate follow-ups from `#129`: replace `WaterInventoryScale` factor in `EvapPrefactor` with a clean `> 0` gate; optional Earth ocean/cloud albedo & tropical `vAmp` trade-wind tune; wire `Biosphere`/`PlantAlbedo` into `planet_descriptor` once Opus adds them.
4. Future stages: GPU `TileDownscale` + live ES2 biome shading, Dynamic Weather Director climatology deck, and unifying the 4 Priority-Flood copies.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o5 = `12k`, o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding.
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`); pass reciprocals from host rather than dividing by uniforms on GPU.
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; pre-passes reading `Frame` buffers before writers must use `BindFrameStart`; odd ping-pong parity settles back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps, and map `Swapchain::ColorSpace()` to `CaptureEncoding` on HDR displays.
