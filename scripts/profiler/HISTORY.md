# Profiler Scripts: History, Baselines & Tool Quirks

Topic-indexed record of profiling noise baselines, worked optimization examples, and hardware/tool quirks extracted from `README.md`. Read [`README.md`](README.md) first for CLI usage and database schemas.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| PROF-GPU-01 | GPU Trace | Measured | Trace noise +/-1% shader share & +/-5% top stall; ~50% unattributed samples; validation slowed Mips 0.18 -> 0.87 ms; locked base clocks | `--mode gputrace`, `--validation=off`, `unattributed_samples` |
| PROF-GPU-02 | Shader Stalls | Worked Example | PlanetGen (2026-11-18): `OwnersCS` 89% LGSB on `LoadAlive`/`FibonacciNearest`; `NearestFrontPointCS` 32% WAIT chain broken by multi-accumulator unroll | `v_shader_stalls`, `v_line_stalls`, `LGSB`, `WAIT` |
| PROF-GPU-03 | Action Profile | Caveat | Early warp launch at `THDBAR` outnumbers small dispatches; Ada metric set 1 lacks L1TEX/LSU/bank-conflict/threads-per-warp metrics | `action_profile.py`, `THDBAR`, `--metric-set-id 1` |
| PROF-CPU-01 | AMD uProf | Measured | PlanetGenLoom (2026-12-04): cold shader compile 6.4 s vs warm 0.57 s; RelWithDebInfo `/JMC` took 3-10% samples -> use `Profile` config | `cpu_runner.py`, `--warmup-runs`, `Profile` |
| PROF-CPU-02 | AMD uProf | Caveat | Hyper-V limits uProf to timer sampling; stale `cpu.db` ignores `--time-filter`; `--help` hangs pipes; `PlanetGenLoom --preset=earth` overflows at ~12k steps | `AMDuProfCLI`, `--time-filter`, `UserInfo.dbVersion` |
| PROF-HW-01 | Intel VTune | Caveat | Background headless processes throttle clocks (3x slower lake bench without high priority); 36 MB vs 96 MB L3 mismatch vs desktop; Intel MCP drops pipeline columns | `vtune_collect.ps1`, `vtune_hw.py`, `cpu_hw_events` |

---

## GPU Profiling & Shader Stalls

### [PROF-GPU-01] Trace Noise, Unattributed Samples & Validation Distortion
- **Run-to-run noise:** Two `PlanetGenBench` GPU Traces taken minutes apart agreed within **~1 percentage point** on each shader's share and **~5 percentage points** on its top stall. Smaller deltas are noise.
- **Unattributed samples:** Roughly **50%** of shader profiler samples in `PlanetGenBench` belong to no shader (`unattributed_samples`), consistent with many short dispatches separated by barriers (unproven). Always read shader shares against all samples, not attributed samples only.
- **Validation distortion:** Vulkan validation layers drastically skew GPU times (Mips measured **0.87 ms** with validation on vs. **0.18 ms** off). `capture_runner.py` warns if `--validation=off` or `--validation=none` is missing.
- **Clocks:** GPU Trace locks clocks to base, so trace times are not directly comparable to unlocked `--mode submit` times.

### [PROF-GPU-02] Worked Shader Stall Diagnosis (PlanetGen, 2026-11-18)
- **`OwnersCS`:** LGSB 37%, NOTSEL 21%, WAIT 12%, SELECT 12%, MATHTH 11%. Hottest line: `Owners.slang:57` (`if (LoadAlive(flat) == 0u)`) at **89% LGSB**—a scattered gather indexed by `FibonacciNearest`. Half the shader waited on scattered loads; half was issue-bound on `atan2`/`log`/`pow`.
- **`NearestFrontPointCS`:** WAIT 32%, LGSB 29%, with WAIT concentrated on loop compare-and-update lines—a serial dependency chain on `best`, broken by unrolling with multiple independent accumulators.

### [PROF-GPU-03] Per-Action Attribution & Ada Metric Set Gaps
- **Early warp launch:** The GPU launches warps for subsequent dispatches early and parks them at their first barrier (`THDBAR`), where they count toward occupancy and can outnumber a tiny dispatch. `action_profile.py` picks the top shader excluding `THDBAR` samples, though very short actions may still attribute to `?` or a neighbor.
- **Metric-set gaps:** Ada metric set 1 (*Throughput Metrics*) omits L1TEX throughput, LSU, bank conflicts, load latency, and threads-per-warp (printed as `-` on RTX 40xx).

---

## CPU Profiling (AMD uProf 6.0)

### [PROF-CPU-01] Shader Cache Warmup & `/JMC` Distortion (2026-12-04)
- **Warm vs. cold starts (`PlanetGenLoom`, RelWithDebInfo, 2026-12-04):** Cold start finished `loom.create_pipelines` at **6.4 s** (**4.8 s** CPU in NVIDIA `nvgpucomp64.dll` on Loom's compile thread); warm start finished at **0.57 s**. Re-cooking the shader bundle always triggered a cold start even when the executable did not change. `--warmup-runs 1` defaults to warm profiling.
- **`RelWithDebInfo` `/JMC` overhead:** `_CheckForDebuggerJustMyCode` consumed **3–10%** of samples in `PlanetGenLoom`, and `/Ob1` curtailed inlining. Because `Release` strips PDBs, CPU profiling must use the **`Profile`** configuration (Release optimization + PDB, no `/JMC`, GPU timers and boot timings enabled).

### [PROF-CPU-02] AMD uProf 6.0 Operational Quirks
- **Hyper-V:** Desktop runs under Hyper-V ("Virtual Machine: Yes"), so only timer sampling works reliably; IBS and core PMU events are untested/unavailable.
- **Cached translation bug:** `AMDuProfCLI report` reuses an existing `cpu.db` and silently ignores a changed `--time-filter`. `cpu_runner.py` deletes `cpu.db`, `callstack.db`, and `report.csv` before re-reporting.
- **Pager hang:** `AMDuProfCLI <cmd> --help` pages directly to the console and waits for a keypress (not stdin), hanging piped runs.
- **Database version:** `cpu_store.py` checks `UserInfo.dbVersion` (2 for uProf 6.0) and warns on schema drift.
- **App bounds:** `PlanetGenLoom --preset=earth` overflows its sparse tile pool around 12,000 steps; cap CPU profile runs at **8,000 steps**.

---

## Hardware Counters (Intel VTune)

### [PROF-HW-01] Laptop VTune Priority, Cache Differences & MCP Caveat
- **Headless clock throttling:** Windows throttles windowless background processes to low clocks—the lake benchmark ran **3x slower** until `vtune_collect.ps1` launched executables at high priority pinned to performance cores. Verify `Average CPU Frequency` in output.
- **Desktop comparison:** Laptop L3 is 36 MB vs. desktop 96 MB, so cache metrics do not transfer directly, whereas branch mispredict and store-forwarding results do.
- **Single-process lock:** VTune locks a result directory to one process; copy the result directory to run two reports concurrently.
- **Intel MCP server (`vtune-profiler-ai-assistant`, 2026.8):** Works over SSH stdio without an API key, but its report summary drops pipeline columns (keeping only time and instructions), so `vtune_hw.py` parses raw exports directly.
