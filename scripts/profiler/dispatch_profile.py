"""Per-dispatch GPU Trace report: real GPU time, hardware throughput and stall mix for every dispatch of a trace.

The whole-trace shader profile (capture_runner, query_metrics) gives sample shares. A sample share is not a time:
it counts warp samples, so a pass with many resident warps looks heavier than its time, and a short serial pass
looks lighter. This tool reads the dispatch ranges of the trace ("actions"), so every number is per dispatch:

- the GPU time of the dispatch (from the trace timeline; no debug labels needed);
- the shader that ran (the top hotspot of the dispatch range);
- the throughput metrics of the range: SM issue, ALU/FMA/XU pipes, L1TEX, VidL2, VRAM bandwidth, hit rates,
  occupancy, register-limited occupancy, active threads per warp, shared-memory bank conflicts;
- the stall mix of that shader inside the range.

Use:
    python -m scripts.profiler.dispatch_profile <trace.ngfx-gputrace> [--json out.json] [--top N]

Metric indices are looked up by name, so a metric set that lacks one prints "-" for it.
"""

import argparse
import json
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from scripts.profiler.ngfx_mcp import NgfxMcpClient, NgfxMcpError, locate_ngfx_tool

DEVICE_INDEX = 0
QUEUE_INDEX = 0

# (column, metric name, sub-metric name). The names are the GPU Trace metric names of the Blackwell and Ada sets.
METRICS: List[Tuple[str, str, str]] = [
    ("sm%", "SM Throughput", "Throughput %"),
    ("issue%", "SM Issue Stage Throughput", "Throughput %"),
    ("alu%", "SM ALU Pipe Throughput", "Throughput %"),
    ("fma%", "SM FMA Pipe Throughput", "Throughput %"),
    ("xu%", "SM XU Pipe Throughput", "Throughput %"),
    ("l1%", "L1TEX Throughput", "Throughput %"),
    ("lsu%", "L1TEX LSU Data-Stage Throughput", "Throughput %"),
    ("l2%", "VidL2 Throughput", "Throughput %"),
    ("vramGBs", "VRAM Total Bandwidth", "GB/s"),
    ("vram%", "VRAM Total Bandwidth", "Throughput %"),
    ("l1hit", "L1TEX Hit-Rate", "Ratio %"),
    ("l2hit", "VidL2 Sector Hit-Rate from L1TEX Reads", "Ratio %"),
    ("occ%", "Compute Shader Warps", "Occupancy %"),
    ("regOcc%", "CS Register Allocation (Sync)", "Occupancy %"),
    ("thr/w", "Active Threads Per Warp", "Threads/Warp"),
    ("bankRd", "SM Shared Bank Conflict Ratio for Reads", "Conflicts/request"),
    ("bankAt", "SM Shared Bank Conflict Ratio for Atomics", "Conflicts/request"),
    ("ldLat", "SM Inst. Latency per Local/Global Read", "Cycles"),
    ("ctas", "Sync CTAs launched", "CTAs"),
]


def find_metric_indices(client: NgfxMcpClient, trace_id: str) -> Dict[str, Optional[Tuple[int, int]]]:
    """Return column -> (metric_index, sub_metric_index), or None when the trace has no such metric."""
    catalog = client.call("gpu_trace.get_metric_catalog", {"trace_id": trace_id, "query": "metrics", "limit": 5000})
    by_name: Dict[str, Dict[str, Any]] = {record.get("name"): record for record in catalog.get("records", [])}
    indices: Dict[str, Optional[Tuple[int, int]]] = {}

    for column, metric_name, sub_name in METRICS:
        record = by_name.get(metric_name)
        indices[column] = None

        if record is None:
            continue

        for sub_index, sub in enumerate(record.get("sub_metrics") or []):
            if sub.get("name") == sub_name:
                indices[column] = (record["metric_index"], sub.get("sub_metric_index", sub_index))

    return indices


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


def read_dispatches(trace_path: Path, timeout_s: int) -> Dict[str, Any]:
    """Read every dispatch of the trace's first queue: time, shader, metrics and stall mix."""
    with NgfxMcpClient(locate_ngfx_tool("ngfx-mcp.exe"), timeout_s) as client:
        trace_id = client.call("gpu_trace.open_trace", {"path": str(trace_path)})["trace_id"]
        base = {"trace_id": trace_id, "device_index": DEVICE_INDEX}

        try:
            stall_reply = client.call("gpu_trace.get_shader_catalog", {**base, "query": "stall_reason_types", "limit": 500})
            stall_names = {r["type_index"]: r.get("short_name") or r.get("name") for r in stall_reply.get("records", [])}
            shader_reply = client.call("gpu_trace.get_shader_catalog", {**base, "query": "shaders", "limit": 5000})
            shader_names = {r["shader_index"]: r.get("name") for r in shader_reply.get("records", [])}
            actions = client.call("gpu_trace.get_timeline_events", {**base, "queue_index": QUEUE_INDEX,
                                                                    "query": "queue_ranges", "kind": "actions",
                                                                    "limit": 10000}).get("records", [])
            indices = find_metric_indices(client, trace_id)
            dispatches: List[Dict[str, Any]] = []

            for action in actions:
                if action.get("type") != "dispatch":
                    continue

                selector = action_selector(action["action_index"])
                entry: Dict[str, Any] = {
                    "action_index": action["action_index"],
                    "duration_us": action["time_range"]["duration_ns"] / 1000.0,
                    "shader": None,
                    "metrics": {},
                    "stalls": {},
                }

                # The top hotspot of the dispatch range names its shader; its performance record gives the stalls.
                hot = client.call("gpu_trace.get_shader_profile", {**base, "query": "hotspots_global",
                                                                   "range_selector": selector, "limit": 1})
                records = hot.get("records", [])

                if records:
                    shader_index = records[0]["shader_index"]
                    entry["shader"] = shader_names.get(shader_index, f"shader{shader_index}")
                    perf = client.call("gpu_trace.get_shader_profile", {**base, "query": "performance", "kind": "shader",
                                                                        "shader_index": shader_index,
                                                                        "range_selector": selector})
                    stall_list = (perf.get("performance") or {}).get("stall_reasons", [])
                    entry["samples"] = (perf.get("performance") or {}).get("sample_count", 0)
                    entry["stalls"] = {stall_names.get(s["type_index"], str(s["type_index"])): round(s["percent_of_scope"], 1)
                                       for s in stall_list}

                for column, index in indices.items():
                    entry["metrics"][column] = metric_value(client, trace_id, index, selector) if index else None

                dispatches.append(entry)
                print(f"\r{len(dispatches)}/{len(actions)} dispatches", end="", file=sys.stderr)

            print("", file=sys.stderr)
            return {"trace": str(trace_path), "dispatches": dispatches}
        finally:
            client.call("gpu_trace.close_trace", {"trace_id": trace_id})


def short_name(shader: Optional[str]) -> str:
    if not shader:
        return "?"

    return shader.split("_0x")[0]


def print_report(report: Dict[str, Any], top: int) -> None:
    dispatches = sorted(report["dispatches"], key=lambda d: -d["duration_us"])
    total_us = sum(d["duration_us"] for d in report["dispatches"])
    columns = [column for column, _, _ in METRICS]
    print(f"{len(report['dispatches'])} dispatches, {total_us / 1000.0:.3f} ms of GPU time")
    print(f"{'#':>3} {'shader':28s} {'us':>7} " + " ".join(f"{c:>7}" for c in columns) + "  top stalls")

    for entry in dispatches[:top]:
        cells = []

        for column in columns:
            value = entry["metrics"].get(column)
            cells.append(f"{value:7.1f}" if value is not None else f"{'-':>7}")

        stalls = sorted(entry["stalls"].items(), key=lambda kv: -kv[1])[:3]
        stall_text = " ".join(f"{name}:{pct:.0f}" for name, pct in stalls)
        print(f"{entry['action_index']:>3} {short_name(entry['shader']):28s} {entry['duration_us']:7.1f} " +
              " ".join(cells) + f"  {stall_text}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("trace", type=Path)
    parser.add_argument("--json", type=Path, default=None, help="Write the full report here")
    parser.add_argument("--top", type=int, default=40, help="Rows to print, longest dispatches first")
    parser.add_argument("--timeout-s", type=int, default=600)
    args = parser.parse_args()

    report = read_dispatches(args.trace, args.timeout_s)

    if args.json is not None:
        args.json.write_text(json.dumps(report, indent=1), encoding="utf-8")

    print_report(report, args.top)
    return 0


if __name__ == "__main__":
    sys.exit(main())
