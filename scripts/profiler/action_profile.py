"""Per-action GPU Trace report: real GPU time, hardware throughput and stall mix for every draw and dispatch of a trace.

The whole-trace shader profile (capture_runner, query_metrics) gives sample shares. A sample share is not a time:
it counts warp samples, so a pass with many resident warps looks heavier than its time, and a short serial pass
looks lighter. This tool reads the action ranges of the trace (each draw and each dispatch), so every number is per
action:

- the GPU time of the action (from the trace timeline; no debug labels needed);
- the shaders that ran: for a dispatch the compute shader, for a draw the top shader of each stage (amplification,
  mesh, vertex, pixel), with each stage's share of the action's samples;
- the throughput metrics of the range: SM issue, ALU/FMA/XU pipes, L1TEX, L2, VRAM, hit rates, occupancy of the
  action's own warp type, register-limited warp launches, the GPC clock;
- the stall mix of the top shader inside the range.

Use:
    python -m scripts.profiler.action_profile <trace.ngfx-gputrace> [--json out.json] [--top N]

Metric indices are looked up by name. Each column lists the names it accepts, because the Blackwell and Ada metric
sets name some metrics differently and lack others. A metric that the trace does not have prints "-".
"""

import argparse
import json
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Set, Tuple

from scripts.profiler.ngfx_mcp import NgfxMcpClient, NgfxMcpError, locate_ngfx_tool

DEVICE_INDEX = 0
QUEUE_INDEX = 0
HOTSPOT_LIMIT = 500
STAGE_SHARE_MIN_PCT = 1.0

# (column, [(metric name, sub-metric name), ...]). The first name that the trace has wins. Blackwell names come
# first, then the Ada "Throughput Metrics" names (metric set 1 on Ada has no L1TEX throughput, LSU, bank conflict
# or load latency metrics, so those columns print "-" there).
COMMON_METRICS: List[Tuple[str, List[Tuple[str, str]]]] = [
    ("MHz", [("GPC Frequency", "MHz")]),
    ("sm%", [("SM Throughput", "Throughput %")]),
    ("issue%", [("SM Issue Stage Throughput", "Throughput %")]),
    ("alu%", [("SM ALU Pipe Throughput", "Throughput %")]),
    ("fma%", [("SM FMA Pipe Throughput", "Throughput %")]),
    ("xu%", [("SM XU Pipe Throughput", "Throughput %")]),
    ("l1%", [("L1TEX Throughput", "Throughput %")]),
    ("lsu%", [("L1TEX LSU Data-Stage Throughput", "Throughput %")]),
    ("l2%", [("VidL2 Throughput", "Throughput %"), ("L2 Throughput", "Throughput %")]),
    ("vramGBs", [("VRAM Total Bandwidth", "GB/s")]),
    ("vram%", [("VRAM Total Bandwidth", "Throughput %"), ("VRAM Throughput", "Throughput %")]),
    ("l1hit", [("L1TEX Hit-Rate", "Ratio %")]),
    ("l2hit", [("VidL2 Sector Hit-Rate from L1TEX Reads", "Ratio %"), ("L2 Sector Hit-Rate", "Ratio %")]),
    ("thr/w", [("Active Threads Per Warp", "Threads/Warp")]),
    ("bankRd", [("SM Shared Bank Conflict Ratio for Reads", "Conflicts/request")]),
    ("bankAt", [("SM Shared Bank Conflict Ratio for Atomics", "Conflicts/request")]),
    ("ldLat", [("SM Inst. Latency per Local/Global Read", "Cycles")]),
]

# Columns whose metric depends on the action kind: a draw reads the pixel shader's metric, a dispatch the compute
# shader's. "regLim%" is the share of cycles where a warp could not launch for lack of registers.
KIND_METRICS: List[Tuple[str, Dict[str, List[Tuple[str, str]]]]] = [
    ("occ%", {
        "dispatch": [("Compute Shader Warps", "Occupancy %")],
        "draw": [("Pixel Shader Warps", "Occupancy %")],
    }),
    ("regLim%", {
        "dispatch": [("CS Warp Can't Launch - Register Limited", "Stalled %")],
        "draw": [("PS Warp Can't Launch - Register Limited", "Stalled %")],
    }),
]

# Columns printed in the table. Every other metric is still in the JSON report.
TABLE_COLUMNS: List[str] = ["MHz", "sm%", "issue%", "alu%", "fma%", "xu%", "l1%", "l2%", "vram%", "l1hit", "l2hit",
                            "occ%", "regLim%", "ldLat"]

STAGE_SHORT: Dict[str, str] = {
    "amplification": "as",
    "task": "as",
    "mesh": "ms",
    "vertex": "vs",
    "hull": "hs",
    "domain": "ds",
    "geometry": "gs",
    "pixel": "ps",
    "fragment": "ps",
    "compute": "cs",
}

MetricIndex = Optional[Tuple[int, int]]


def build_metric_lookup(client: NgfxMcpClient, trace_id: str) -> Dict[str, Tuple[int, int]]:
    """Return "metric name/sub-metric name" -> (metric_index, sub_metric_index) for every metric of the trace."""
    catalog = client.call("gpu_trace.get_metric_catalog", {"trace_id": trace_id, "query": "metrics", "limit": 5000})
    lookup: Dict[str, Tuple[int, int]] = {}

    for record in catalog.get("records", []):
        for sub_index, sub in enumerate(record.get("sub_metrics") or []):
            key = f"{record.get('name')}/{sub.get('name')}"
            lookup[key] = (record["metric_index"], sub.get("sub_metric_index", sub_index))

    return lookup


def first_present(lookup: Dict[str, Tuple[int, int]], candidates: List[Tuple[str, str]]) -> MetricIndex:
    for metric_name, sub_name in candidates:
        index = lookup.get(f"{metric_name}/{sub_name}")

        if index is not None:
            return index

    return None


def resolve_columns(lookup: Dict[str, Tuple[int, int]]) -> Dict[str, Dict[str, MetricIndex]]:
    """Return kind -> column -> metric index, for the kinds "dispatch" and "draw"."""
    columns: Dict[str, Dict[str, MetricIndex]] = {"dispatch": {}, "draw": {}}

    for kind in columns:
        for column, candidates in COMMON_METRICS:
            columns[kind][column] = first_present(lookup, candidates)

        for column, by_kind in KIND_METRICS:
            columns[kind][column] = first_present(lookup, by_kind[kind])

    return columns


def action_selector(action_index: int) -> Dict[str, Any]:
    return {"type": "queue_range", "device_index": DEVICE_INDEX, "queue_index": QUEUE_INDEX,
            "queue_range_kind": "actions", "queue_range_index": action_index}


def metric_value(client: NgfxMcpClient, trace_id: str, index: Tuple[int, int], selector: Dict[str, Any]) -> Optional[float]:
    try:
        reply = client.call("gpu_trace.get_metric_data", {"trace_id": trace_id, "query": "value",
                                                          "metric_index": index[0], "sub_metric_index": index[1],
                                                          "range_selector": selector})
    except NgfxMcpError:
        return None

    value = reply.get("value")

    if isinstance(value, dict):
        value = value.get("value")

    return float(value) if isinstance(value, (int, float)) else None


def running_samples(record: Dict[str, Any], barrier_types: Set[int]) -> int:
    """The samples of a record that do not wait at a barrier. The GPU launches the warps of the next dispatches early and
    holds them at their first instruction, with the stall reason of a barrier, until the action before them ends."""
    performance = record.get("performance") or {}
    waiting = sum(s.get("sample_count", 0) for s in performance.get("stall_reasons", []) if s["type_index"] in barrier_types)
    return performance.get("sample_count", 0) - waiting


def stage_shares(hotspots: List[Dict[str, Any]], shader_names: Dict[int, str],
                 shader_stages: Dict[int, str], barrier_types: Set[int]) -> List[Dict[str, Any]]:
    """Sum the running samples of each shader, then keep the top shader of each stage, largest share first."""
    samples_by_shader: Dict[int, int] = {}

    for record in hotspots:
        shader_index = record["shader_index"]
        samples = running_samples(record, barrier_types)
        samples_by_shader[shader_index] = samples_by_shader.get(shader_index, 0) + samples

    total = sum(samples_by_shader.values())
    top_by_stage: Dict[str, Tuple[int, int]] = {}

    for shader_index, samples in samples_by_shader.items():
        stage = shader_stages.get(shader_index, "unknown")
        best = top_by_stage.get(stage)

        if best is None or samples > best[1]:
            top_by_stage[stage] = (shader_index, samples)

    stages: List[Dict[str, Any]] = []

    for stage, (shader_index, samples) in top_by_stage.items():
        share = 100.0 * samples / total if total else 0.0
        stages.append({"stage": stage, "shader_index": shader_index,
                       "shader": shader_names.get(shader_index, f"shader{shader_index}"),
                       "samples": samples, "share_pct": round(share, 1)})

    stages.sort(key=lambda s: -s["samples"])
    return stages


def read_actions(trace_path: Path, timeout_s: int) -> Dict[str, Any]:
    """Read every draw and dispatch of the trace's first queue: time, shaders, metrics and stall mix."""
    with NgfxMcpClient(locate_ngfx_tool("ngfx-mcp.exe"), timeout_s) as client:
        trace_id = client.call("gpu_trace.open_trace", {"path": str(trace_path)})["trace_id"]
        base = {"trace_id": trace_id, "device_index": DEVICE_INDEX}

        try:
            stall_reply = client.call("gpu_trace.get_shader_catalog", {**base, "query": "stall_reason_types", "limit": 500})
            stall_names = {r["type_index"]: r.get("short_name") or r.get("name") for r in stall_reply.get("records", [])}
            barrier_types = {index for index, name in stall_names.items() if name == "THDBAR"}
            shader_reply = client.call("gpu_trace.get_shader_catalog", {**base, "query": "shaders", "limit": 5000})
            shader_records = shader_reply.get("records", [])
            shader_names = {r["shader_index"]: r.get("name") for r in shader_records}
            shader_stages = {r["shader_index"]: r.get("type") or "unknown" for r in shader_records}
            actions = client.call("gpu_trace.get_timeline_events", {**base, "queue_index": QUEUE_INDEX,
                                                                    "query": "queue_ranges", "kind": "actions",
                                                                    "limit": 10000}).get("records", [])
            columns = resolve_columns(build_metric_lookup(client, trace_id))
            entries: List[Dict[str, Any]] = []

            for action in actions:
                kind = action.get("type")

                if kind not in columns:
                    continue

                selector = action_selector(action["action_index"])
                entry: Dict[str, Any] = {
                    "action_index": action["action_index"],
                    "kind": kind,
                    "call": action.get("name"),
                    "start_us": action["time_range"]["start_ns"] / 1000.0,
                    "duration_us": action["time_range"]["duration_ns"] / 1000.0,
                    "shader": None,
                    "stages": [],
                    "metrics": {},
                    "stalls": {},
                }

                hot = client.call("gpu_trace.get_shader_profile", {**base, "query": "hotspots_global",
                                                                   "range_selector": selector, "limit": HOTSPOT_LIMIT})
                stages = stage_shares(hot.get("records", []), shader_names, shader_stages, barrier_types)
                entry["stages"] = stages

                if stages:
                    top = stages[0]
                    entry["shader"] = top["shader"]
                    perf = client.call("gpu_trace.get_shader_profile", {**base, "query": "performance", "kind": "shader",
                                                                        "shader_index": top["shader_index"],
                                                                        "range_selector": selector})
                    performance = perf.get("performance") or {}
                    entry["samples"] = performance.get("sample_count", 0)
                    entry["stalls"] = {stall_names.get(s["type_index"], str(s["type_index"])): round(s["percent_of_scope"], 1)
                                       for s in performance.get("stall_reasons", [])}

                for column, index in columns[kind].items():
                    entry["metrics"][column] = metric_value(client, trace_id, index, selector) if index else None

                entries.append(entry)
                print(f"\r{len(entries)}/{len(actions)} actions", end="", file=sys.stderr)

            print("", file=sys.stderr)
            return {"trace": str(trace_path), "actions": entries}
        finally:
            client.call("gpu_trace.close_trace", {"trace_id": trace_id})


def short_name(shader: Optional[str]) -> str:
    if not shader:
        return "?"

    return shader.split("_0x")[0]


def stage_text(entry: Dict[str, Any]) -> str:
    """Return the stage shares of a draw, for example "ps 78 ms 20 as 2"."""
    parts = []

    for stage in entry["stages"]:
        if stage["share_pct"] < STAGE_SHARE_MIN_PCT:
            continue

        parts.append(f"{STAGE_SHORT.get(stage['stage'], stage['stage'])} {stage['share_pct']:.0f}")

    return " ".join(parts)


def print_report(report: Dict[str, Any], top: int) -> None:
    entries = sorted(report["actions"], key=lambda e: -e["duration_us"])
    total_us = sum(e["duration_us"] for e in report["actions"])
    draw_count = sum(1 for e in report["actions"] if e["kind"] == "draw")
    print(f"{len(report['actions'])} actions ({draw_count} draws), {total_us / 1000.0:.3f} ms of GPU time")
    print(f"{'#':>3} {'k':1s} {'shader':28s} {'us':>7} " + " ".join(f"{c:>7}" for c in TABLE_COLUMNS) + "  top stalls")

    for entry in entries[:top]:
        cells = []

        for column in TABLE_COLUMNS:
            value = entry["metrics"].get(column)
            cells.append(f"{value:7.1f}" if value is not None else f"{'-':>7}")

        stalls = sorted(entry["stalls"].items(), key=lambda kv: -kv[1])[:3]
        stall_text = " ".join(f"{name}:{pct:.0f}" for name, pct in stalls)
        kind_mark = "D" if entry["kind"] == "draw" else "C"
        print(f"{entry['action_index']:>3} {kind_mark:1s} {short_name(entry['shader']):28s} {entry['duration_us']:7.1f} " +
              " ".join(cells) + f"  {stall_text}")

        if entry["kind"] == "draw" and entry["stages"]:
            names = ", ".join(f"{STAGE_SHORT.get(s['stage'], s['stage'])}={short_name(s['shader'])}"
                              for s in entry["stages"] if s["share_pct"] >= STAGE_SHARE_MIN_PCT)
            print(f"{'':>5} {entry.get('call') or ''}: samples {stage_text(entry)} ({names})")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("trace", type=Path)
    parser.add_argument("--json", type=Path, default=None, help="Write the full report here")
    parser.add_argument("--top", type=int, default=40, help="Rows to print, longest actions first")
    parser.add_argument("--timeout-s", type=int, default=600)
    args = parser.parse_args()

    report = read_actions(args.trace, args.timeout_s)

    if args.json is not None:
        args.json.write_text(json.dumps(report, indent=1), encoding="utf-8")

    print_report(report, args.top)
    return 0


if __name__ == "__main__":
    sys.exit(main())
