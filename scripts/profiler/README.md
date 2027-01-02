# DiamondDogs Profiler Scripts

Scripts for GPU benchmarking, Nsight Graphics GPU Trace + shader stall profiling (`ngfx-mcp`), AMD uProf CPU timer sampling, and Intel VTune hardware counter imports into SQLite. See [`HISTORY.md`](HISTORY.md) for run-to-run noise baselines, worked shader stall examples, and tool quirks.

## Quick Start: Shader Optimization Loop

1. Capture a GPU Trace with the Real-Time Shader Profiler enabled (headless apps require `--trace-start-submits`):
   ```powershell
   python -m scripts.profiler.capture_runner --exe <RelWithDebInfo>/PlanetGenBench.exe --mode gputrace --trace-start-submits 100 --trace-args "<app arguments>" --db profiler.db
   ```
2. Inspect top shaders and dominant stalls:
   ```powershell
   python -m scripts.profiler.query_metrics --stalls --db profiler.db
   ```
3. Inspect stalling source lines for a shader:
   ```powershell
   python -m scripts.profiler.query_metrics --hotspots --shader-name OwnersCS --limit 15 --db profiler.db
   ```
4. Apply changes using the [Stall Reason Guide](#stall-reason-guide), re-trace, and compare with `--compare-shaders <old> <new>` plus a benchmark run (`--mode submit` or app bench—sample shares are not times).

## Per-Action Trace Report (`action_profile.py`)

Reads each draw (`D`) and dispatch (`C`) range directly from a `.ngfx-gputrace` file without writing to SQLite:

```powershell
python -m scripts.profiler.action_profile <trace.ngfx-gputrace> --json report.json --top 40
```

Prints per-action GPU time (from the trace timeline; no debug labels required), top non-`THDBAR` shader, GPC clock, SM/ALU/FMA/XU/L1TEX/L2/VRAM throughput and hit rates, stage-matched warp occupancy, `regLim%`, top stalls, and per-stage sample shares under each draw. The JSON output adds VRAM GB/s, LSU, threads/warp, and bank conflicts. Accepts both Ada and Blackwell metric names (Ada metric set 1 omits L1TEX throughput, LSU, bank conflicts, load latency, and threads/warp, printing `-`; see `PROF-GPU-03`).

## GPU Capture Modes (`capture_runner.py` & `query_metrics.py`)

### Modes

| Mode | Flags & Behavior |
|---|---|
| `--mode submit` | Parses benchmark stdout table (`size`, `radix`, `wave`, `path`), storing per-(config, scope) median (`duration_ns`) and `p95_ns`. Leaves frame-time fields NULL. |
| `--mode present` | Captures frames with `ngfx-capture` (`--frames`, `--warmup > 1`) and replays with `ngfx-replay` (`--replay-loops >= 2`). Skips iteration 0; stores `ReplayFrameCpu` (`msFrameTime`, `cpu_submit_ms`, `cpu_finish_ms`) and `ReplayFrameGpu` (when `!= -1`). Captures are ~250 MB/frame—delete after ingest. |
| `--mode gputrace` | Runs Nsight Graphics GPU Trace (`--trace-start-frame 120` for windowed apps or `--trace-start-submits N` + `--trace-submit-count` for headless apps), locking GPU clocks to base (`PROF-GPU-01`). Ingests scope times, normalized counters, and shader stalls via `ngfx_mcp.py`. |
| `--gputrace-dir <dir>` | Ingests an existing GPU Trace export folder (containing `BASE/`) without re-running or recording code provenance. |
| `--ncu-rep <file>` | Imports a CUDA `.ncu-rep` file via `ncu_report` (`metrics`, `bottlenecks`). NCU does not profile Vulkan dispatches. |

### GPU Trace Shader Profiler Requirements

All three flags must be set (handled automatically by `capture_runner.py`, verified against `BASE/REPRO_INFO.xls`):
- `--real-time-shader-profiler`
- `--architecture` (default `Ada`)
- `--metric-set-id` supporting the shader profiler (Ada set `1` *Throughput Metrics*; set `0` disables it)

Pass `--validation=off` (OceanFft) or `--validation=none` (PlanetGenLoom) in `--trace-args`; validation distorts GPU timings (`PROF-GPU-01`). `--multi-pass-metrics` is off by default and untested with submit traces or the shader profiler.

### `ngfx_mcp.py` (Shader Profile Reader)

Launches `ngfx-mcp.exe --profile native --transport stdio` (Nsight Graphics 2026.4+) and calls `gpu_trace.open_trace`, `get_shader_catalog` (`stall_reason_types`, `shaders`), `get_shader_profile` (`performance`, `hotspots_shader`), and `close_trace`. Native profile requires `params._meta` with protocol version `2026-07-28`, client info, and capabilities on every call (no `initialize` handshake). Works with `VK_EXT_shader_object`.

### Query CLI & Python API

```powershell
python -m scripts.profiler.query_metrics --latest --db profiler.db
python -m scripts.profiler.query_metrics --run 2 --scopes --db profiler.db
python -m scripts.profiler.query_metrics --run 2 --stalls --db profiler.db
python -m scripts.profiler.query_metrics --run 2 --hotspots --shader-name NearestFrontPoint --limit 15 --db profiler.db
python -m scripts.profiler.query_metrics --compare 2 4 --db profiler.db
python -m scripts.profiler.query_metrics --compare-shaders 1 2 --db profiler.db
python -m scripts.profiler.query_metrics --run 5 --metrics --pass IFFT --db profiler.db
python -m scripts.profiler.query_metrics --run 4 --json --db profiler.db
```

```python
from scripts.profiler.query_metrics import BenchmarkDB

with BenchmarkDB("profiler.db") as db:
    comparison = db.compare_runs(run_id_a=1, run_id_b=2)
```

## CPU Profiles (AMD uProf 6.0: `cpu_runner.py`, `cpu_query.py`)

Uses 1 ms timer sampling (`AMDuProfCLI`, on PATH) with user-space FPO call stacks into `build/profiler_captures/cpu_profiles.db` plus Speedscope-compatible `.folded` files (`build/profiler_captures/cpu_folded/run_NNNN.folded`):

```powershell
python -m scripts.profiler.cpu_runner collect --exe build/ninja-msvc/applications/PlanetGen/Profile/PlanetGenLoom.exe --label baseline --work-units 8000 --steady-after loom.create_pipelines --warmup-runs 1 --keep-sessions 10 -- --preset=earth --steps=8000 --validation=none
python -m scripts.profiler.cpu_query --runs
python -m scripts.profiler.cpu_query --show 14
python -m scripts.profiler.cpu_query --compare 14 20
python -m scripts.profiler.cpu_query --trend loom.tick
```

- **Build configuration:** Always profile CPU with the **`Profile`** configuration (Release optimization + PDB, no `/JMC`; RelWithDebInfo's `/JMC` distorts samples—see `PROF-CPU-01`). Disable Vulkan validation (`--validation=none`).
- **Warm vs. cold starts:** `--warmup-runs 1` (default) warms the driver shader cache; `--warmup-runs 0` measures cold shader compilation (`PROF-CPU-01`).
- **Key options:** `--steady-after GROUP` (+ `--steady-margin-ms 500`) stores linked `whole` + `steady` runs; `--work-units N` estimates per-unit CPU over `--units-group` (default `loom.record_dispatch`); `--time-filter T1:T2` selects a manual second window; `--keep-sessions N` prunes raw sessions; `--groups <json>` selects watch groups (default `cpu_watch_groups.json`; match `rhi::` wrappers rather than unresolved `vk*` driver entry points); `ingest --report --session <dir>` imports uProf GUI sessions.
- **uProf GUI settings:** Application target in `Profile/` working dir, Time-based Sampling (1 ms), user-space call stacks depth 128 with FPO unwind, exe folder in symbol paths.
- **`cpu_profiles.db` tables:** `cpu_runs`, `cpu_threads`, `cpu_modules`, `cpu_functions` (top 300), `cpu_groups` (self/inclusive, ms/unit, `first_ms`, `last_ms`), `cpu_timeline` (250 ms buckets).

## Hardware Counters (Intel VTune: `vtune_collect.ps1`, `vtune_hw.py`)

Used on the Intel laptop where hardware counters work under Hyper-V (AMD desktop PMU counters are blocked under Hyper-V; see `PROF-HW-01`):

```powershell
scripts\profiler\vtune_collect.ps1 -Remote <user@host> -Folder <dir> -Label before -Exe app.exe -Arguments '...' -Environment 'NAME=value'
python -m scripts.profiler.vtune_hw import --reports build\profiler_captures\vtune\before --label before --binary app.exe
python -m scripts.profiler.vtune_hw show 34 --sort BR_MISP_RETIRED.ALL_BRANCHES
python -m scripts.profiler.vtune_hw compare 34 35
```

Stores raw event counts in `cpu_hw_events` per function and source line, computing ratios on query: `lost %` (bad-speculation issue slots), `miss %` (branch mispredict rate), `L1m/ki`, `v8/ki` (8-wide float ops/1k insn), `sc/ki` (scalar float ops/1k insn). Launches at high priority on P-cores to avoid background throttling. Trust function-level ratios; per-line percentages below ~2% of clocks are noisy.

## Stall Reason Guide

Stalls are charged to the **consuming instruction that waits**, not the producer. High `SELECT + NOTSEL` indicates issue/ALU-bound code; otherwise fix the single largest stall reason first (18 Ada hardware reasons; see `PROF-GPU-02` for worked examples):

| Short | Name | Warp Waits For | What to Try |
|---|---|---|---|
| `SELECT` | Selected | Ready; issued | High with `NOTSEL` = issue bound: fewer instructions, cheaper math. |
| `NOTSEL` | Not Selected | Ready; another warp issued | Same as `SELECT`; not a stall to fix. |
| `LGSB` | Long Scoreboard | L1TEX load (global, local, texture) | Coalesce loads, load earlier, unroll for MLP, raise occupancy, or cache in groupshared. |
| `SHRTSB` | Short Scoreboard | MIO (groupshared, SFU `sin`/`log`/`rcp`, conversions) | Cut bank conflicts, reduce SFU calls, interleave independent work. |
| `WAIT` | Wait | Fixed-latency dependency on prior instruction | Break chains: unroll with multiple independent accumulators, interleave work. |
| `MATHTH` | Math Pipe Throttle | Busy FMA/ALU/FP64/SFU pipe | Use cheaper ops, hoist invariants, precompute. |
| `MIOT` | MIO Throttle | Full MIO queue (shared/SFU/shuffle) | Fewer shared accesses/shuffles; use wider vector shared loads/stores. |
| `LGTHR` | LG Throttle | Full global/local LSU queue | Wider loads (`float4` vs 4x `float`); cut register spills to local memory. |
| `TEXTHR` | Texture Throttle | Full texture pipe queue | Fewer texture fetches or use gather ops. |
| `IMCMIS` | Constant Cache Miss | Immediate constant buffer miss | Keep constant indices warp-uniform. |
| `THDBAR` | Barrier | Other warps at `GroupMemoryBarrierWithGroupSync` | Fewer barriers, balance work between barriers, smaller groups. |
| `MEMBAR` | Memory Barrier | Memory fence completion | Fewer fences or narrower fence scope. |
| `BRANCH` | Branch Resolving | Branch target resolution | Fewer divergent branches; use select (`?:`) for short branches. |
| `DISPCH` | Dispatch Stall | Internal dispatch pipeline conflict | Usually negligible; ignore when small. |
| `NOINST` | No Instructions | Instruction cache miss | Reduce code size (less unrolling, fewer variants per dispatch). |
| `DRAIN` | Drain | Store drain at shader exit | Fewer or narrower stores at exit. |
| `SLEEP` | Sleeping | Sleep/yield instruction | Rare. |
| `MISC` | Miscellaneous | Other (often end-of-shader stores) | Inspect line; usually nothing to change. |

## Database Schema (`profiler.db`, `PRAGMA user_version = 5`)

`init_db` migrates older databases via `ALTER TABLE` and recreates views automatically; each ingest commits as one transaction. Submit and present runs record provenance (`git_commit`, `git_dirty`, `git_diff_hash`, `exe_hash`, `exe_mtime`, `shader_manifest_hash`, `shader_manifest_mtime`).

- **`runs`:** `run_id`, `timestamp`, `binary_name`, `binary_path`, `command_args`, `mode` (`submit`/`present`/`ncu`/`gputrace`), `gpu_clocks`, provenance fields, `gpu_name`, `driver_version`, `frame_count`, `avg_frame_time_ms`, `avg_fps`, `ticks_per_config`, `warmup_ticks`, `artifact_path`, `metric_set`, `shader_profiler`, `profiler_samples`, `unattributed_samples`.
- **`passes`:** `pass_id`, `run_id`, `pass_name`, `queue_family`, `iteration`, `duration_ns`, `p95_ns`, `config_size`, `config_radix`, `config_wave`, `config_path`, `cpu_submit_ms`, `cpu_finish_ms`.
- **`shaders`:** `shader_id`, `run_id`, `pass_id`, `stage`, `shader_name`, `entry_point`, `register_count`, `shared_mem_bytes`, `local_mem_bytes`, `subgroup_size`, `block_size`, `trace_shader_index`, `source_file`, `module_hash`, `sample_count`, `pct_of_samples`.
- **`shader_lines`:** `line_id`, `run_id`, `shader_id`, `hotspot_rank`, `file_name`, `line_number`, `function_scope`, `source_text`, `sample_count`, `pct_of_samples`.
- **`shader_stalls`:** `stall_id`, `run_id`, `shader_id`, `line_id`, `stall_short`, `stall_name`, `sample_count`, `pct_of_scope`.
- **`metrics`:** `metric_id`, `run_id`, `shader_id`, `pass_id`, `category`, `metric_name` (normalized), `raw_name`, `metric_value`, `unit`, `pct_of_peak`.
- **`bottlenecks`:** `bottleneck_id`, `run_id`, `shader_id`, `severity`, `category`, `summary`, `detail`, `recommendation` (NCU only).
- **Views:** `v_shader_stalls` and `v_line_stalls` (pre-joined shader/line stall breakdowns for direct SQL queries).

## Limitations & Tests

- No SASS lines (gated by Nsight); whole-trace shader profiles are not split by scope in `capture_runner` (use `action_profile.py` for per-action data).
- Scripts record metrics without automated bottleneck advice.
- Run unit tests from the repo root (`ncu_report` tests skip when NCU is absent; `ngfx-mcp` is verified manually via `--gputrace-dir`):
  ```powershell
  python -m unittest discover -s scripts/profiler -p "test_*.py" -v
  ```
