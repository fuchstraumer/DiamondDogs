"""Compute comparable topographic and drainage metrics for height_m.npy grids.

Works on both real-Earth Copernicus DEM patches and synthetic PlanetErosionPatch
outputs. Outputs JSON and a concise Markdown summary table.
"""

from __future__ import annotations

import argparse
import json
import math
import os
from typing import Any, Dict, List, Tuple

import fastscapelib as fs
import numpy as np

LEVEL_DX = {0: 1000.0, 1: 250.0, 2: 125.0}
BANDS_M: List[Tuple[str, float, float]] = [
    ("250-500 m", 250.0, 500.0),
    ("1-4 km", 1000.0, 4000.0),
    ("4-16 km", 4000.0, 16000.0),
    ("16-64 km", 16000.0, 64000.0),
]


def bandpass_rms(h: np.ndarray, dx_m: float, wl_min_m: float, wl_max_m: float) -> float | None:
    """Compute RMS relief (m) inside wavelength band [wl_min_m, wl_max_m] via 2D FFT."""
    # Nyquist wavelength is 2 * dx_m; domain extent is N * dx_m.
    n_y, n_x = h.shape
    if wl_min_m < 2.0 * dx_m:
        return None
    if wl_max_m > max(n_y, n_x) * dx_m:
        return None

    h_detrend = h - np.mean(h)
    # Apply mild Tukey/Hann-style cosine taper at outer 5% to suppress periodic wrap ringing.
    wy = np.hanning(n_y)
    wx = np.hanning(n_x)
    win = np.outer(wy, wx)
    win_rms = math.sqrt(float(np.mean(win * win)))

    spec = np.fft.rfft2(h_detrend * win)
    fy = np.fft.fftfreq(n_y, d=dx_m)
    fx = np.fft.rfftfreq(n_x, d=dx_m)
    freq = np.hypot(fy[:, None], fx[None, :])

    f_low = 1.0 / wl_max_m
    f_high = 1.0 / wl_min_m
    mask = (freq >= f_low) & (freq <= f_high)
    if not np.any(mask):
        return None

    filtered = np.fft.irfft2(spec * mask, s=(n_y, n_x))
    return float(np.sqrt(np.mean(filtered * filtered)) / max(win_rms, 1e-9))


def compute_strahler_stats(receivers: np.ndarray, channel_mask_flat: np.ndarray) -> Dict[str, Any]:
    """Compute Strahler stream orders and mean bifurcation ratio on channel pixels."""
    n = receivers.size
    if not np.any(channel_mask_flat):
        return {"max_order": 0, "order_counts": {}, "bifurcation_ratio_mean": None}

    # Count in-degree within the channel network.
    valid_rec = (receivers >= 0) & (receivers < n)
    is_self = receivers == np.arange(n, dtype=receivers.dtype)
    active = channel_mask_flat & valid_rec & (~is_self)

    indeg = np.zeros(n, dtype=np.int32)
    dsts = receivers[active]
    dsts = dsts[channel_mask_flat[dsts]]
    np.add.at(indeg, dsts, 1)

    # Topological Kahn traversal on channel nodes only.
    queue = np.flatnonzero(channel_mask_flat & (indeg == 0)).tolist()
    order = np.zeros(n, dtype=np.int32)
    max_child_order = np.zeros(n, dtype=np.int32)
    count_max_order = np.zeros(n, dtype=np.int32)

    for node in queue:
        order[node] = 1

    head = 0
    while head < len(queue):
        u = queue[head]
        head += 1
        r = int(receivers[u])
        if r < 0 or r >= n or r == u or not channel_mask_flat[r]:
            continue
        ou = int(order[u])
        if ou > max_child_order[r]:
            max_child_order[r] = ou
            count_max_order[r] = 1
        elif ou == max_child_order[r]:
            count_max_order[r] += 1
        indeg[r] -= 1
        if indeg[r] == 0:
            if count_max_order[r] >= 2:
                order[r] = max_child_order[r] + 1
            else:
                order[r] = max(1, max_child_order[r])
            queue.append(r)

    ch_orders = order[channel_mask_flat]
    ch_orders = ch_orders[ch_orders > 0]
    if ch_orders.size == 0:
        return {"max_order": 0, "order_counts": {}, "bifurcation_ratio_mean": None}

    max_ord = int(ch_orders.max())
    counts: Dict[int, int] = {}
    for o in range(1, max_ord + 1):
        counts[o] = int(np.sum(ch_orders == o))

    ratios = []
    for o in range(1, max_ord):
        if counts[o + 1] > 0:
            ratios.append(counts[o] / counts[o + 1])
    rb = float(np.mean(ratios)) if ratios else None

    return {
        "max_order": max_ord,
        "order_counts": {str(k): v for k, v in counts.items()},
        "bifurcation_ratio_mean": rb,
    }


def compute_drainage(h: np.ndarray, dx_m: float, land: np.ndarray, channel_km2: float) -> Dict[str, Any]:
    """Compute D8 flow accumulation with priority-flood sink resolution via fastscapelib."""
    shape = list(h.shape)
    grid = fs.RasterGrid(shape, [dx_m, dx_m], fs.RasterBoundaryStatus(fs.NodeStatus.FIXED_VALUE))
    fg = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.PFloodSinkResolver()])
    fg.update_routes(np.ascontiguousarray(h, dtype=np.float64))
    area = fg.accumulate(1.0)  # m^2

    gy, gx = np.gradient(h, dx_m)
    slope = np.hypot(gx, gy)
    channel_m2 = channel_km2 * 1e6
    channel = land & (area >= channel_m2) & (slope > 1e-6)

    theta = None
    if int(channel.sum()) > 10:
        log_a = np.log10(area[channel])
        log_s = np.log10(slope[channel])
        theta = float(-np.polyfit(log_a, log_s, 1)[0])

    a_sorted = np.sort(area[land])
    tau = None
    if a_sorted.size > 20:
        exceed = 1.0 - np.arange(a_sorted.size) / a_sorted.size
        fit_range = (a_sorted > 10.0 * dx_m * dx_m) & (a_sorted < a_sorted[-1] / 10.0) & (exceed > 0)
        if int(fit_range.sum()) > 10:
            tau = float(-np.polyfit(np.log10(a_sorted[fit_range]), np.log10(exceed[fit_range]), 1)[0])

    land_km2 = float(land.sum()) * dx_m * dx_m / 1e6
    density_km_per_km2 = float(channel.sum()) * dx_m / 1000.0 / max(land_km2, 1e-9)
    valley_spacing_km = float(1.0 / (2.0 * density_km_per_km2)) if density_km_per_km2 > 1e-6 else None

    # Extract D8 receivers for Strahler order statistics.
    receivers = np.asarray(fg.impl().receivers[:, 0], dtype=np.int64)
    strahler = compute_strahler_stats(receivers, channel.ravel())

    return {
        "channel_threshold_km2": channel_km2,
        "channel_fraction": float(channel.sum() / max(int(land.sum()), 1)),
        "drainage_density_km_per_km2": density_km_per_km2,
        "valley_spacing_km": valley_spacing_km,
        "flint_concavity_theta": theta,
        "area_exceedance_tau": tau,
        "max_area_km2": float(a_sorted[-1] / 1e6) if a_sorted.size else 0.0,
        "strahler": strahler,
    }


def measure_grid(
    h: np.ndarray,
    dx_m: float,
    name: str,
    level: int | None = None,
    channel_km2: float | None = None,
    ocean_threshold_m: float | None = None,
) -> Dict[str, Any]:
    h_f = np.asarray(h, dtype=np.float64)
    if ocean_threshold_m is not None:
        land = h_f > ocean_threshold_m
    else:
        land = np.ones(h_f.shape, dtype=bool)
    if not np.any(land):
        land = np.ones(h_f.shape, dtype=bool)

    vals = h_f[land]
    h_min = float(np.min(vals))
    h_max = float(np.max(vals))
    h_mean = float(np.mean(vals))
    h_std = float(np.std(vals))
    pcts = np.percentile(vals, [1, 5, 50, 95, 99])
    relief_m = h_max - h_min
    relief_p99_p01_m = float(pcts[4] - pcts[0])
    hypsometric_integral = float((h_mean - h_min) / max(relief_m, 1e-9))

    gy, gx = np.gradient(h_f, dx_m)
    slope_grad = np.hypot(gx, gy)
    slope_deg = np.degrees(np.arctan(slope_grad))
    sl_vals = slope_grad[land]
    sd_vals = slope_deg[land]
    sl_pcts = np.percentile(sl_vals, [50, 90, 95, 99])
    sd_pcts = np.percentile(sd_vals, [50, 90, 95, 99])

    # Discrete 2D Laplacian curvature (m^-1).
    d2y = np.gradient(gy, dx_m, axis=0)
    d2x = np.gradient(gx, dx_m, axis=1)
    curv = d2x + d2y
    c_vals = curv[land]

    bandpass = {}
    for band_name, wl_min, wl_max in BANDS_M:
        bandpass[band_name] = bandpass_rms(h_f, dx_m, wl_min, wl_max)

    if channel_km2 is None:
        channel_km2 = 4.0 if dx_m >= 500.0 else 1.0

    drainage = compute_drainage(h_f, dx_m, land, channel_km2=channel_km2)

    return {
        "name": name,
        "level": level,
        "shape": [int(h_f.shape[0]), int(h_f.shape[1])],
        "dx_m": float(dx_m),
        "extent_km": float(h_f.shape[0] * dx_m / 1000.0),
        "elevation_m": {
            "min": h_min,
            "p01": float(pcts[0]),
            "p05": float(pcts[1]),
            "p50": float(pcts[2]),
            "p95": float(pcts[3]),
            "p99": float(pcts[4]),
            "max": h_max,
            "mean": h_mean,
            "std": h_std,
        },
        "relief_m": relief_m,
        "relief_p99_p01_m": relief_p99_p01_m,
        "hypsometric_integral": hypsometric_integral,
        "slope_grad": {
            "p50": float(sl_pcts[0]),
            "p90": float(sl_pcts[1]),
            "p95": float(sl_pcts[2]),
            "p99": float(sl_pcts[3]),
        },
        "slope_deg": {
            "p50": float(sd_pcts[0]),
            "p90": float(sd_pcts[1]),
            "p95": float(sd_pcts[2]),
            "p99": float(sd_pcts[3]),
        },
        "curvature_per_m": {
            "mean": float(np.mean(c_vals)),
            "std": float(np.std(c_vals)),
            "abs_p95": float(np.percentile(np.abs(c_vals), 95)),
        },
        "bandpass_rms_m": bandpass,
        "drainage": drainage,
    }


def _fmt(val: float | None, digits: int = 2) -> str:
    if val is None or not math.isfinite(val):
        return "-"
    return f"{val:.{digits}f}"


def to_markdown_table(records: List[Dict[str, Any]]) -> str:
    lines = [
        "| Region | Level | dx (m) | Relief (m) | HI | Slope p50/p95/p99 (deg) | Curv std (1e-3/m) | BP 250-500m | BP 1-4km | BP 4-16km | BP 16-64km | theta | tau | Dd (km/km2) | Vsp (km) | Ord |",
        "| --- | :---: | ---: | ---: | ---: | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |",
    ]
    for r in records:
        lvl = f"L{r['level']}" if r["level"] is not None else "-"
        sd = r["slope_deg"]
        bp = r["bandpass_rms_m"]
        dr = r["drainage"]
        lines.append(
            f"| {r['name']} | {lvl} | {r['dx_m']:.0f} | {r['relief_m']:.0f} | {r['hypsometric_integral']:.3f} | "
            f"{sd['p50']:.1f}/{sd['p95']:.1f}/{sd['p99']:.1f} | {r['curvature_per_m']['std']*1e3:.3f} | "
            f"{_fmt(bp['250-500 m'], 1)} | {_fmt(bp['1-4 km'], 1)} | {_fmt(bp['4-16 km'], 1)} | {_fmt(bp['16-64 km'], 1)} | "
            f"{_fmt(dr['flint_concavity_theta'], 2)} | {_fmt(dr['area_exceedance_tau'], 2)} | "
            f"{dr['drainage_density_km_per_km2']:.2f} | {_fmt(dr['valley_spacing_km'], 2)} | {dr['strahler']['max_order']} |"
        )
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description="Compute comparable DEM metrics for height_m.npy grids.")
    parser.add_argument("--json-out", default=None, help="Output JSON path.")
    parser.add_argument("--md-out", default=None, help="Output Markdown summary table path.")
    parser.add_argument("--levels", type=int, nargs="+", default=[0, 1, 2], help="Levels to measure for region directories.")
    parser.add_argument("--dx", type=float, default=None, help="Cell spacing (m) when passing standalone .npy files.")
    parser.add_argument("--channel-km2", type=float, default=None, help="Channel area threshold in km^2.")
    parser.add_argument("--ocean-threshold-m", type=float, default=None, help="Optional mask threshold; land > threshold.")
    parser.add_argument("inputs", nargs="+", help="Region directories (level_{0,1,2}/height_m.npy) or .npy files.")
    args = parser.parse_args()

    records: List[Dict[str, Any]] = []
    for inp in args.inputs:
        if os.path.isdir(inp):
            name = os.path.basename(os.path.normpath(inp))
            for lvl in args.levels:
                npy_path = os.path.join(inp, f"level_{lvl}", "height_m.npy")
                if not os.path.exists(npy_path):
                    continue
                h = np.load(npy_path)
                dx_m = args.dx if args.dx is not None else LEVEL_DX.get(lvl, 250.0)
                records.append(
                    measure_grid(
                        h, dx_m, name=name, level=lvl,
                        channel_km2=args.channel_km2,
                        ocean_threshold_m=args.ocean_threshold_m,
                    )
                )
        else:
            if args.dx is None:
                raise SystemExit("--dx is required when measuring a standalone .npy file.")
            h = np.load(inp)
            name = os.path.splitext(os.path.basename(inp))[0]
            records.append(
                measure_grid(
                    h, args.dx, name=name, level=None,
                    channel_km2=args.channel_km2,
                    ocean_threshold_m=args.ocean_threshold_m,
                )
            )

    md = to_markdown_table(records)
    print(md)

    if args.json_out:
        os.makedirs(os.path.dirname(os.path.abspath(args.json_out)), exist_ok=True)
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump({"records": records}, f, indent=2)
        print(f"Saved JSON -> {args.json_out}")

    if args.md_out:
        os.makedirs(os.path.dirname(os.path.abspath(args.md_out)), exist_ok=True)
        with open(args.md_out, "w", encoding="utf-8") as f:
            f.write(md)
        print(f"Saved Markdown -> {args.md_out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
