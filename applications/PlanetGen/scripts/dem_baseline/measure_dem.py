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


FLOW_DIRS: List[Tuple[int, int, str]] = [
    (0, 1, "E"),
    (-1, 1, "NE"),
    (-1, 0, "N"),
    (-1, -1, "NW"),
    (0, -1, "W"),
    (1, -1, "SW"),
    (1, 0, "S"),
    (1, 1, "SE"),
]
CARDINAL_DIRS = ("E", "N", "W", "S")
DIAGONAL_DIRS = ("NE", "NW", "SW", "SE")


def _detrend_plane(h: np.ndarray) -> np.ndarray:
    """Subtract least-squares 2D linear plane from height grid."""
    n_y, n_x = h.shape
    yy, xx = np.mgrid[0:n_y, 0:n_x]
    design = np.column_stack([xx.ravel(), yy.ravel(), np.ones(h.size, dtype=np.float64)])
    coeffs, _, _, _ = np.linalg.lstsq(design, h.ravel(), rcond=None)
    plane = (design @ coeffs).reshape(n_y, n_x)
    return h - plane


def compute_power_spectrum(h: np.ndarray, dx_m: float, n_bins: int = 24) -> Dict[str, Any]:
    """Compute 2D radially-averaged height power spectrum (Perron 2008)."""
    n_y, n_x = h.shape
    h_detrend = _detrend_plane(h)

    wy = np.hanning(n_y)
    wx = np.hanning(n_x)
    win = np.outer(wy, wx)
    win_energy = float(np.sum(win * win))

    spec = np.fft.fft2(h_detrend * win)
    psd_2d = (np.abs(spec) ** 2) * (dx_m * dx_m) / max(win_energy, 1e-12)

    fy = np.fft.fftfreq(n_y, d=dx_m)
    fx = np.fft.fftfreq(n_x, d=dx_m)
    k_rad = np.hypot(fy[:, None], fx[None, :])

    k_min = 1.0 / (min(n_y, n_x) * dx_m)
    k_max = 1.0 / (2.0 * dx_m)
    edges = np.geomspace(k_min, k_max, n_bins + 1)

    k_flat = k_rad.ravel()
    p_flat = psd_2d.ravel()

    k_km: List[float] = []
    psd_vals: List[float] = []
    bin_bounds: List[Tuple[float, float]] = []

    for i in range(n_bins):
        lo = edges[i]
        hi = edges[i + 1]
        if i == n_bins - 1:
            mask = (k_flat >= lo) & (k_flat <= hi)
        else:
            mask = (k_flat >= lo) & (k_flat < hi)
        if not np.any(mask):
            continue
        mean_p = float(np.mean(p_flat[mask]))
        if mean_p <= 0.0 or not math.isfinite(mean_p):
            continue
        k_center_km = math.sqrt(float(lo * hi)) * 1000.0
        k_km.append(k_center_km)
        psd_vals.append(mean_p)
        bin_bounds.append((float(lo), float(hi)))

    psd_beta: float | None = None
    spectral_peak_wl_km: float | None = None
    spectral_peak_prominence: float | None = None

    if len(k_km) >= 4:
        log_k = np.log10(np.asarray(k_km, dtype=np.float64))
        log_p = np.log10(np.asarray(psd_vals, dtype=np.float64))
        # Fit power-law slope over resolved range (exclude extreme Nyquist edge if >= 6 bins).
        fit_mask = np.ones(log_k.size, dtype=bool)
        if log_k.size >= 6:
            fit_mask[-1] = False
        coeffs = np.polyfit(log_k[fit_mask], log_p[fit_mask], 1)
        psd_beta = float(-coeffs[0])
        fit_log_p = coeffs[0] * log_k + coeffs[1]
        residuals = log_p - fit_log_p
        # Pick the maximum positive residual across resolved bins.
        peak_idx = int(np.argmax(residuals))
        max_res = float(residuals[peak_idx])
        spectral_peak_prominence = max_res
        if max_res > 0.25:
            lo, hi = bin_bounds[peak_idx]
            if peak_idx == len(k_km) - 1:
                pmask = (k_flat >= lo) & (k_flat <= hi) & (p_flat > 0.0)
            else:
                pmask = (k_flat >= lo) & (k_flat < hi) & (p_flat > 0.0)
            if np.any(pmask):
                weights = p_flat[pmask]
                k_peak_m = float(np.exp(np.sum(weights * np.log(k_flat[pmask])) / np.sum(weights)))
                spectral_peak_wl_km = float(1.0 / (k_peak_m * 1000.0))
            else:
                spectral_peak_wl_km = float(1.0 / k_km[peak_idx])

    return {
        "n_bins": int(n_bins),
        "psd_beta": psd_beta,
        "spectral_peak_wl_km": spectral_peak_wl_km,
        "spectral_peak_prominence": spectral_peak_prominence,
        "wavenumber_per_km": k_km,
        "psd_m4": psd_vals,
    }


def compute_flow_direction_histogram(
    receivers: np.ndarray, shape: Tuple[int, int], land_flat: np.ndarray
) -> Dict[str, Any]:
    """Count non-sink land cells flowing into each of the 8 D8 directions."""
    n_y, n_x = shape
    n = n_y * n_x
    idx = np.arange(n, dtype=np.int64)
    valid = land_flat & (receivers >= 0) & (receivers < n) & (receivers != idx)

    src = idx[valid]
    dst = receivers[valid]
    dr = (dst // n_x) - (src // n_x)
    dc = (dst % n_x) - (src % n_x)

    counts: Dict[str, int] = {}
    total = int(src.size)
    for target_dr, target_dc, label in FLOW_DIRS:
        counts[label] = int(np.sum((dr == target_dr) & (dc == target_dc)))

    if total > 0:
        fracs = {label: float(counts[label] / total) for _, _, label in FLOW_DIRS}
    else:
        fracs = {label: 0.0 for _, _, label in FLOW_DIRS}

    cardinal_frac = float(sum(fracs[d] for d in CARDINAL_DIRS))
    diagonal_frac = float(sum(fracs[d] for d in DIAGONAL_DIRS))
    vals = list(fracs.values())
    min_f = min(vals)
    max_f = max(vals)
    anisotropy = float(max_f / min_f) if min_f > 0.0 else None

    return {
        "fractions": fracs,
        "cardinal_frac": cardinal_frac,
        "diagonal_frac": diagonal_frac,
        "anisotropy_max_over_min": anisotropy,
        "count": total,
    }


def compute_chi_and_lengths(
    receivers: np.ndarray,
    receivers_dist: np.ndarray,
    dfs_indices: np.ndarray,
    area_flat: np.ndarray,
    dx_m: float,
    theta_ref: float = 0.45,
    a0_m2: float = 1e6,
    h_flat: np.ndarray | None = None,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Compute chi integral, distance to outlet (m), max upstream flow length (m), and outlet_z (m)."""
    n = receivers.size
    chi = np.zeros(n, dtype=np.float64)
    dist_to_outlet = np.zeros(n, dtype=np.float64)
    max_upstream_len = np.zeros(n, dtype=np.float64)
    outlet_z = np.zeros(n, dtype=np.float64)
    min_area = dx_m * dx_m

    # Top-down pass (outlet -> headwater) for chi, distance to outlet, and basin outlet elevation.
    for u in dfs_indices:
        r = int(receivers[u])
        if r < 0 or r >= n or r == u:
            if h_flat is not None:
                outlet_z[u] = float(h_flat[u])
            continue
        d = float(receivers_dist[u])
        if d <= 0.0:
            d = dx_m
        a_u = max(float(area_flat[u]), min_area)
        a_r = max(float(area_flat[r]), min_area)
        chi[u] = chi[r] + 0.5 * ((a0_m2 / a_r) ** theta_ref + (a0_m2 / a_u) ** theta_ref) * d
        dist_to_outlet[u] = dist_to_outlet[r] + d
        if h_flat is not None:
            outlet_z[u] = outlet_z[r]

    # Bottom-up pass (headwater -> outlet) for max upstream flow length L_m.
    for u in reversed(dfs_indices):
        r = int(receivers[u])
        if r < 0 or r >= n or r == u:
            continue
        d = float(receivers_dist[u])
        if d <= 0.0:
            d = dx_m
        cand = max_upstream_len[u] + d
        if cand > max_upstream_len[r]:
            max_upstream_len[r] = cand

    return chi, dist_to_outlet, max_upstream_len, outlet_z


def compute_drainage(
    h: np.ndarray,
    dx_m: float,
    land: np.ndarray,
    channel_km2: float,
    theta_ref: float = 0.45,
) -> Dict[str, Any]:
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
    flint_ksn = None
    if int(channel.sum()) > 10:
        log_a = np.log10(area[channel])
        log_s = np.log10(slope[channel])
        p = np.polyfit(log_a, log_s, 1)
        theta = float(-p[0])
        flint_ksn = float(10.0 ** p[1])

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

    # Extract D8 graph topology for Strahler, chi, flow-direction, Hack's law, and width function.
    impl = fg.impl()
    receivers = np.asarray(impl.receivers[:, 0], dtype=np.int64)
    receivers_dist = np.asarray(impl.receivers_distance[:, 0], dtype=np.float64)
    dfs_indices = np.asarray(impl.dfs_indices, dtype=np.int64)
    land_flat = land.ravel()
    area_flat = area.ravel()
    h_flat = h.ravel()

    strahler = compute_strahler_stats(receivers, channel.ravel())
    flow_dir = compute_flow_direction_histogram(receivers, (h.shape[0], h.shape[1]), land_flat)

    a0_m2 = 1e6
    chi, dist_to_outlet, max_upstream_len, outlet_z = compute_chi_and_lengths(
        receivers, receivers_dist, dfs_indices, area_flat, dx_m,
        theta_ref=theta_ref, a0_m2=a0_m2, h_flat=h_flat,
    )

    chi_mask = land_flat & (area_flat >= channel_m2)
    ksn_m_09: float | None = None
    chi_r2: float | None = None
    if int(chi_mask.sum()) > 10:
        chi_vals = chi[chi_mask]
        z_vals = h_flat[chi_mask] - outlet_z[chi_mask]
        if float(np.std(chi_vals)) > 1e-9:
            coeffs = np.polyfit(chi_vals, z_vals, 1)
            ksn_m_09 = float(coeffs[0])
            z_pred = coeffs[0] * chi_vals + coeffs[1]
            ss_res = float(np.sum((z_vals - z_pred) ** 2))
            ss_tot = float(np.sum((z_vals - np.mean(z_vals)) ** 2))
            chi_r2 = float(1.0 - ss_res / ss_tot) if ss_tot > 1e-12 else None

    hack_exponent: float | None = None
    hack_coeff: float | None = None
    hack_mask = chi_mask & (max_upstream_len > 0.0)
    if int(hack_mask.sum()) > 10:
        log_a_h = np.log10(area_flat[hack_mask])
        log_l_h = np.log10(max_upstream_len[hack_mask])
        if float(np.std(log_a_h)) > 1e-9:
            hp = np.polyfit(log_a_h, log_l_h, 1)
            hack_exponent = float(hp[0])
            hack_coeff = float(10.0 ** hp[1])

    d_land = dist_to_outlet[land_flat]
    d_max = float(np.max(d_land)) if d_land.size else 0.0
    if d_land.size and d_max > 0.0:
        wf_counts, _ = np.histogram(d_land / d_max, bins=16, range=(0.0, 1.0))
        width_function_16 = [float(c / d_land.size) for c in wf_counts]
    else:
        width_function_16 = [0.0] * 16

    return {
        "channel_threshold_km2": channel_km2,
        "channel_fraction": float(channel.sum() / max(int(land.sum()), 1)),
        "drainage_density_km_per_km2": density_km_per_km2,
        "valley_spacing_km": valley_spacing_km,
        "flint_concavity_theta": theta,
        "flint_ksn": flint_ksn,
        "theta_ref": float(theta_ref),
        "a0_m2": float(a0_m2),
        "ksn_m_09": ksn_m_09,
        "chi_r2": chi_r2,
        "hack_exponent": hack_exponent,
        "hack_coeff": hack_coeff,
        "width_function_16": width_function_16,
        "flow_direction": flow_dir,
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
    theta_ref: float = 0.45,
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

    # 11-point hypsometric curve at relative cumulative area 0.0, 0.1, ..., 1.0.
    hyps_pcts = np.percentile(vals, np.linspace(100.0, 0.0, 11))
    hypsometric_curve = [float((v - h_min) / max(relief_m, 1e-9)) for v in hyps_pcts]

    gy, gx = np.gradient(h_f, dx_m)
    slope_grad = np.hypot(gx, gy)
    slope_deg = np.degrees(np.arctan(slope_grad))
    sl_vals = slope_grad[land]
    sd_vals = slope_deg[land]
    sl_pcts = np.percentile(sl_vals, [50, 90, 95, 99])
    sd_pcts = np.percentile(sd_vals, [50, 90, 95, 99])

    # 1-degree histogram mode and steep-slope fractions.
    slope_hist, slope_edges = np.histogram(sd_vals, bins=90, range=(0.0, 90.0))
    mode_idx = int(np.argmax(slope_hist))
    slope_mode_deg = float(0.5 * (slope_edges[mode_idx] + slope_edges[mode_idx + 1]))
    slope_gt_35_frac = float(np.mean(sd_vals > 35.0))
    slope_gt_40_frac = float(np.mean(sd_vals > 40.0))

    # Discrete 2D Laplacian curvature (m^-1).
    d2y = np.gradient(gy, dx_m, axis=0)
    d2x = np.gradient(gx, dx_m, axis=1)
    curv = d2x + d2y
    c_vals = curv[land]

    bandpass = {}
    for band_name, wl_min, wl_max in BANDS_M:
        bandpass[band_name] = bandpass_rms(h_f, dx_m, wl_min, wl_max)

    power_spectrum = compute_power_spectrum(h_f, dx_m, n_bins=24)

    if channel_km2 is None:
        channel_km2 = 4.0 if dx_m >= 500.0 else 1.0

    drainage = compute_drainage(h_f, dx_m, land, channel_km2=channel_km2, theta_ref=theta_ref)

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
        "hypsometric_curve": hypsometric_curve,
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
        "slope_mode_deg": slope_mode_deg,
        "slope_gt_35_frac": slope_gt_35_frac,
        "slope_gt_40_frac": slope_gt_40_frac,
        "curvature_per_m": {
            "mean": float(np.mean(c_vals)),
            "std": float(np.std(c_vals)),
            "abs_p95": float(np.percentile(np.abs(c_vals), 95)),
        },
        "bandpass_rms_m": bandpass,
        "power_spectrum": power_spectrum,
        "drainage": drainage,
    }


def _fmt(val: float | None, digits: int = 2) -> str:
    if val is None or not math.isfinite(val):
        return "-"
    return f"{val:.{digits}f}"


def to_markdown_table(records: List[Dict[str, Any]]) -> str:
    lines = [
        "| Region | Level | dx (m) | Relief (m) | HI | Slope p50/p95/p99 (deg) | Mode(deg) | Curv std (1e-3/m) | BP 250-500m | BP 1-4km | BP 4-16km | BP 16-64km | theta | ksn | chi_R2 | tau | Dd (km/km2) | Vsp (km) | Ord | Card% | Aniso | PSD_beta | Hack_h |",
        "| --- | :---: | ---: | ---: | ---: | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: | ---: | ---: | ---: | ---: |",
    ]
    for r in records:
        lvl = f"L{r['level']}" if r["level"] is not None else "-"
        sd = r["slope_deg"]
        bp = r["bandpass_rms_m"]
        dr = r["drainage"]
        ps = r.get("power_spectrum", {})
        fd = dr.get("flow_direction", {})
        card_pct = fd["cardinal_frac"] * 100.0 if fd.get("cardinal_frac") is not None else None
        lines.append(
            f"| {r['name']} | {lvl} | {r['dx_m']:.0f} | {r['relief_m']:.0f} | {r['hypsometric_integral']:.3f} | "
            f"{sd['p50']:.1f}/{sd['p95']:.1f}/{sd['p99']:.1f} | {_fmt(r.get('slope_mode_deg'), 1)} | "
            f"{r['curvature_per_m']['std']*1e3:.3f} | "
            f"{_fmt(bp['250-500 m'], 1)} | {_fmt(bp['1-4 km'], 1)} | {_fmt(bp['4-16 km'], 1)} | {_fmt(bp['16-64 km'], 1)} | "
            f"{_fmt(dr['flint_concavity_theta'], 2)} | {_fmt(dr.get('ksn_m_09'), 1)} | {_fmt(dr.get('chi_r2'), 2)} | "
            f"{_fmt(dr['area_exceedance_tau'], 2)} | {dr['drainage_density_km_per_km2']:.2f} | "
            f"{_fmt(dr['valley_spacing_km'], 2)} | {dr['strahler']['max_order']} | "
            f"{_fmt(card_pct, 1)} | {_fmt(fd.get('anisotropy_max_over_min'), 2)} | "
            f"{_fmt(ps.get('psd_beta'), 2)} | {_fmt(dr.get('hack_exponent'), 2)} |"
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
    parser.add_argument("--theta-ref", type=float, default=0.45, help="Reference concavity for chi integration (default: 0.45).")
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
                        theta_ref=args.theta_ref,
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
                    theta_ref=args.theta_ref,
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
