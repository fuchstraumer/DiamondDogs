#!/usr/bin/env python3
"""Render a 3x2 labeled equirectangular contact sheet from a PlanetClimate output directory.

Reads `climate_meta.json` and order-6 nested HEALPix binary fields:
  - elev_km.f32, connected_ocean.f32 (or .u8)
  - temp_mean_c.f32, temp_sea_level_c.f32, temp_amp_c.f32, temp_jan_c.f32, temp_jul_c.f32
  - sea_ice_frac.f32, stommel_psi_sv.f32, upwelling_m_day.f32
  - wind_jan_east_ms.f32, wind_jan_north_ms.f32
  - wind_jul_east_ms.f32, wind_jul_north_ms.f32
  - wind_annual_east_ms.f32, wind_annual_north_ms.f32
  - itcz_jan_deg.f32, itcz_jul_deg.f32
  - optional M3 fields (precip_annual_m_yr.f32, aridity_index.f32, etc.) when present

Outputs:
  - <run_dir>/climate_m2_sheet.png (2400x1350, 3x2 contact sheet)
  - Quantitative sanity diagnostics printed to stdout
"""

from __future__ import annotations

import argparse
import json
import math
import struct
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.colors import LinearSegmentedColormap, PowerNorm, TwoSlopeNorm


def _spread_bits16(v: np.ndarray) -> np.ndarray:
    v = v.astype(np.uint32) & 0x0000FFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def _compact_bits16(v: np.ndarray) -> np.ndarray:
    v = v & 0x55555555
    v = (v | (v >> 1)) & 0x33333333
    v = (v | (v >> 2)) & 0x0F0F0F0F
    v = (v | (v >> 4)) & 0x00FF00FF
    v = (v | (v >> 8)) & 0x0000FFFF
    return v


def healpix_order_from_count(n_cells: int) -> int:
    if n_cells % 12 != 0:
        raise ValueError(f"Not a HEALPix cell count: {n_cells}")
    q = n_cells // 12
    order = int(round(math.log(q, 4)))
    if 12 * (4 ** order) != n_cells:
        raise ValueError(f"Not a power-of-4 HEALPix count: {n_cells}")
    return order


def healpix_pix2vec(order: int) -> np.ndarray:
    nside = 1 << order
    n_face = nside * nside
    n_pix = 12 * n_face
    pix = np.arange(n_pix, dtype=np.uint32)
    face = (pix >> (2 * order)).astype(np.int32)
    in_face = pix & (n_face - 1)
    ix = _compact_bits16(in_face).astype(np.int32)
    iy = _compact_bits16(in_face >> 1).astype(np.int32)
    jrll = np.array([2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4], dtype=np.int32)
    jpll = np.array([1, 3, 5, 7, 0, 2, 4, 6, 1, 3, 5, 7], dtype=np.int32)
    jr = jrll[face] * nside - ix - iy - 1
    nl4 = 4 * nside
    z = np.empty(n_pix, dtype=np.float64)
    kshift = np.zeros(n_pix, dtype=np.int32)
    nr = np.empty(n_pix, dtype=np.int32)
    north = jr < nside
    south = jr > 3 * nside
    eq = ~(north | south)
    nr_n = jr[north]
    z[north] = 1.0 - (nr_n.astype(np.float64) ** 2) / (3.0 * nside * nside)
    nr[north] = nr_n
    nr[eq] = nside
    z[eq] = (2 * nside - jr[eq]) * (2.0 / (3.0 * nside))
    kshift[eq] = (jr[eq] - nside) & 1
    nr_s = nl4 - jr[south]
    z[south] = -1.0 + (nr_s.astype(np.float64) ** 2) / (3.0 * nside * nside)
    nr[south] = nr_s
    jp = (jpll[face] * nr + ix - iy + 1 + kshift) // 2
    jp = np.where(jp > nl4, jp - nl4, jp)
    jp = np.where(jp < 1, jp + nl4, jp)
    phi = (jp - 0.5 * (kshift + 1)) * (0.5 * math.pi / nr)
    sin_theta = np.sqrt(np.maximum(0.0, 1.0 - z * z))
    out = np.empty((n_pix, 3), dtype=np.float32)
    out[:, 0] = (sin_theta * np.cos(phi)).astype(np.float32)
    out[:, 1] = (sin_theta * np.sin(phi)).astype(np.float32)
    out[:, 2] = z.astype(np.float32)
    return out


def healpix_vec2pix(dirs: np.ndarray, order: int) -> np.ndarray:
    x = dirs[..., 0].astype(np.float64)
    y = dirs[..., 1].astype(np.float64)
    z = dirs[..., 2].astype(np.float64)
    nside = 1 << order
    max_coord = nside - 1
    abs_z = np.abs(z)
    phi = np.arctan2(y, x)
    phi = np.where(phi < 0.0, phi + 2.0 * math.pi, phi)
    quarter_turns = np.minimum(phi * (2.0 / math.pi), 3.9999995)
    eq = abs_z <= (2.0 / 3.0)
    belt_along = nside * (0.5 + quarter_turns)
    belt_across = nside * z * 0.75
    diag_desc = np.floor(belt_along - belt_across).astype(np.int32)
    diag_asc = np.floor(belt_along + belt_across).astype(np.int32)
    desc_band = diag_desc >> order
    asc_band = diag_asc >> order
    base_eq = np.where(
        desc_band == asc_band,
        desc_band | 4,
        np.where(desc_band < asc_band, desc_band, asc_band + 8),
    )
    fx_eq = diag_asc & max_coord
    fy_eq = nside - (diag_desc & max_coord) - 1
    quad = np.minimum(quarter_turns.astype(np.int32), 3)
    q_frac = quarter_turns - quad
    one_minus_abs_z = (x * x + y * y) / (1.0 + abs_z)
    polar_r = nside * np.sqrt(np.maximum(0.0, 3.0 * one_minus_abs_z))
    cw = np.minimum(np.floor(q_frac * polar_r).astype(np.int32), max_coord)
    ccw = np.minimum(np.floor((1.0 - q_frac) * polar_r).astype(np.int32), max_coord)
    north = z >= 0.0
    base_pol = np.where(north, quad, quad + 8)
    fx_pol = np.where(north, nside - ccw - 1, cw)
    fy_pol = np.where(north, nside - cw - 1, ccw)
    base_face = np.where(eq, base_eq, base_pol).astype(np.uint32)
    fx = np.where(eq, fx_eq, fx_pol).astype(np.uint32)
    fy = np.where(eq, fy_eq, fy_pol).astype(np.uint32)
    return (base_face << (2 * order)) | _spread_bits16(fx) | (_spread_bits16(fy) << 1)


def make_equirect_lookup(width: int, height: int, order: int) -> np.ndarray:
    xs = (np.arange(width, dtype=np.float64) + 0.5) / width
    ys = (np.arange(height, dtype=np.float64) + 0.5) / height
    lon = (xs - 0.5) * 2.0 * math.pi
    lat = (0.5 - ys) * math.pi
    lon_g, lat_g = np.meshgrid(lon, lat)
    cos_lat = np.cos(lat_g)
    dirs = np.stack([cos_lat * np.cos(lon_g), cos_lat * np.sin(lon_g), np.sin(lat_g)], axis=-1)
    return healpix_vec2pix(dirs, order)


_PCLM_CACHE: dict[Path, dict[str, tuple[int, int, int]]] = {}


def _read_pclm_index(pclm_path: Path) -> dict[str, tuple[int, int, int]]:
    cached = _PCLM_CACHE.get(pclm_path)
    if cached is not None:
        return cached
    with open(pclm_path, "rb") as f:
        hdr = f.read(64)
        magic, ver, flags, order, cell_count, month_count, ch_count, tbl_off, data_off, total_bytes, _ = struct.unpack(
            "<8sIIIIIIQQQQ", hdr
        )
        if magic != b"DDPCLM01" or ver != 1:
            raise ValueError(f"Unsupported .pclm archive {pclm_path}: {magic!r} v{ver}")
        f.seek(tbl_off)
        index: dict[str, tuple[int, int, int]] = {}
        for _ in range(ch_count):
            raw_name, comps, elem_type, byte_off, byte_len, _ = struct.unpack("<32sIIQQQ", f.read(64))
            cname = raw_name.split(b"\x00", 1)[0].decode("ascii")
            index[cname] = (elem_type, byte_off, byte_len)
    _PCLM_CACHE[pclm_path] = index
    return index


def load_field(run_dir: Path, name: str, required: bool = True) -> np.ndarray | None:
    p_pclm = run_dir / "climate.pclm"
    if p_pclm.exists():
        index = _read_pclm_index(p_pclm)
        entry = index.get(name)
        if entry is not None:
            elem_type, byte_off, byte_len = entry
            dtype = np.float32 if elem_type == 1 else np.uint8
            count = byte_len // np.dtype(dtype).itemsize
            arr = np.fromfile(p_pclm, dtype=dtype, count=count, offset=byte_off)
            return arr.astype(np.float32) if dtype != np.float32 else arr
    p_f32 = run_dir / f"{name}.f32"
    if p_f32.exists():
        return np.fromfile(p_f32, dtype=np.float32)
    p_u8 = run_dir / f"{name}.u8"
    if p_u8.exists():
        return np.fromfile(p_u8, dtype=np.uint8).astype(np.float32)
    if required:
        raise FileNotFoundError(f"Missing required field {name} in {run_dir}")
    return None


def decode_itcz_curve(arr: np.ndarray | None, cell_lon_deg: np.ndarray, n_cells: int) -> tuple[np.ndarray, np.ndarray] | None:
    """Return (lon_deg, lat_deg) arrays for plotting ITCZ line across [-180, 180]."""
    if arr is None or arr.size == 0:
        return None
    if arr.size == n_cells:
        # Per-cell ITCZ latitude: bin by longitude in 2-deg bins
        bins = np.linspace(-180.0, 180.0, 181)
        centers = 0.5 * (bins[:-1] + bins[1:])
        idx = np.clip(np.digitize(cell_lon_deg, bins) - 1, 0, len(centers) - 1)
        lat_out = np.full(len(centers), np.nan, dtype=np.float64)
        for b in range(len(centers)):
            vals = arr[idx == b]
            vals = vals[np.isfinite(vals)]
            if vals.size:
                lat_out[b] = float(np.median(vals))
        return centers, lat_out
    # Per-longitude-bin array (assume uniform over [-180, 180] or [0, 360])
    n = arr.size
    lons = np.linspace(-180.0 + 180.0 / n, 180.0 - 180.0 / n, n)
    return lons, arr.astype(np.float64)


def render_sheet(run_dir: Path, out_path: Path | None = None, title: str | None = None) -> dict:
    meta_path = run_dir / "climate_meta.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}

    temp_mean = load_field(run_dir, "temp_mean_c")
    n_cells = int(temp_mean.size)
    order = healpix_order_from_count(n_cells)

    temp_jan = load_field(run_dir, "temp_jan_c", required=False)
    temp_jul = load_field(run_dir, "temp_jul_c", required=False)
    if temp_jan is None or temp_jul is None:
        temp_mon = load_field(run_dir, "temp_monthly_c", required=False)
        if temp_mon is not None and temp_mon.size >= 7 * n_cells:
            if temp_jan is None:
                temp_jan = temp_mon[0:n_cells]
            if temp_jul is None:
                temp_jul = temp_mon[6 * n_cells : 7 * n_cells]

    fields = {
        "elev_km": load_field(run_dir, "elev_km", required=False),
        "connected_ocean": load_field(run_dir, "connected_ocean", required=False),
        "temp_mean_c": temp_mean,
        "temp_sea_level_c": load_field(run_dir, "temp_sea_level_c", required=False),
        "temp_amp_c": load_field(run_dir, "temp_amp_c", required=False),
        "temp_jan_c": temp_jan,
        "temp_jul_c": temp_jul,
        "sea_ice_frac": load_field(run_dir, "sea_ice_frac", required=False),
        "stommel_psi_sv": load_field(run_dir, "stommel_psi_sv", required=False),
        "upwelling_m_day": load_field(run_dir, "upwelling_m_day", required=False),
        "wind_jan_east_ms": load_field(run_dir, "wind_jan_east_ms", required=False),
        "wind_jan_north_ms": load_field(run_dir, "wind_jan_north_ms", required=False),
        "wind_jul_east_ms": load_field(run_dir, "wind_jul_east_ms", required=False),
        "wind_jul_north_ms": load_field(run_dir, "wind_jul_north_ms", required=False),
        "wind_annual_east_ms": load_field(run_dir, "wind_annual_east_ms", required=False),
        "wind_annual_north_ms": load_field(run_dir, "wind_annual_north_ms", required=False),
        "itcz_jan_deg": load_field(run_dir, "itcz_jan_deg", required=False),
        "itcz_jul_deg": load_field(run_dir, "itcz_jul_deg", required=False),
    }

    # NaN / Inf audit across all loaded fields
    bad_counts: dict[str, int] = {}
    for k, arr in fields.items():
        if arr is not None:
            bad = int(np.sum(~np.isfinite(arr)))
            if bad > 0:
                bad_counts[k] = bad

    dirs = healpix_pix2vec(order)
    cell_lon = np.degrees(np.arctan2(dirs[:, 1].astype(np.float64), dirs[:, 0].astype(np.float64)))
    cell_lat = np.degrees(np.arcsin(np.clip(dirs[:, 2].astype(np.float64), -1.0, 1.0)))
    abs_lat = np.abs(cell_lat)

    elev = fields["elev_km"]
    if fields["connected_ocean"] is not None:
        is_ocean = fields["connected_ocean"] > 0.5
    elif elev is not None:
        is_ocean = elev < 0.0
    else:
        is_ocean = np.zeros(n_cells, dtype=bool)
    is_land = ~is_ocean

    # ------------------------------------------------------------------
    # Quantitative sanity checks
    # ------------------------------------------------------------------
    eq_mask = abs_lat <= 10.0
    pol_mask = abs_lat >= 70.0
    eq_temp = float(np.nanmean(temp_mean[eq_mask]))
    pol_temp = float(np.nanmean(temp_mean[pol_mask]))
    t_amp = fields["temp_amp_c"] if fields["temp_amp_c"] is not None else np.zeros(n_cells, dtype=np.float32)

    eq_ocean_mask = eq_mask & is_ocean
    eq_ocean_amp = float(np.nanmean(t_amp[eq_ocean_mask])) if np.any(eq_ocean_mask) else float("nan")
    land_amp_max = float(np.nanmax(t_amp[is_land])) if np.any(is_land) else float("nan")
    land_amp_p99 = float(np.nanpercentile(t_amp[is_land], 99)) if np.any(is_land) else float("nan")
    siberia_mask = is_land & (cell_lat >= 50.0) & (cell_lat <= 70.0) & (cell_lon >= 60.0) & (cell_lon <= 150.0)
    siberia_amp = float(np.nanmax(t_amp[siberia_mask])) if np.any(siberia_mask) else float("nan")
    siberia_amp_mean = float(np.nanmean(t_amp[siberia_mask])) if np.any(siberia_mask) else float("nan")

    psi = fields["stommel_psi_sv"]
    psi_min = float(np.nanmin(psi[is_ocean])) if (psi is not None and np.any(is_ocean)) else float("nan")
    psi_max = float(np.nanmax(psi[is_ocean])) if (psi is not None and np.any(is_ocean)) else float("nan")

    upw = fields["upwelling_m_day"]
    upw_max = float(np.nanmax(upw[is_ocean])) if (upw is not None and np.any(is_ocean)) else float("nan")
    upw_p99 = float(np.nanpercentile(upw[is_ocean], 99)) if (upw is not None and np.any(is_ocean)) else float("nan")
    upw_min = float(np.nanmin(upw[is_ocean])) if (upw is not None and np.any(is_ocean)) else float("nan")

    sea_ice = fields["sea_ice_frac"]
    sea_ice_area_frac = float(np.nanmean(sea_ice[is_ocean])) if (sea_ice is not None and np.any(is_ocean)) else float("nan")

    # Summer-winter wind reversal in tropics/subtropics (|lat| <= 35)
    wj_e, wj_n = fields["wind_jan_east_ms"], fields["wind_jan_north_ms"]
    wu_e, wu_n = fields["wind_jul_east_ms"], fields["wind_jul_north_ms"]
    wind_rev_90_frac = float("nan")
    wind_rev_mean_deg = float("nan")
    if wj_e is not None and wj_n is not None and wu_e is not None and wu_n is not None:
        spd_j = np.hypot(wj_e, wj_n)
        spd_u = np.hypot(wu_e, wu_n)
        trop = (abs_lat <= 35.0) & (spd_j > 1.0) & (spd_u > 1.0)
        if np.any(trop):
            cos_a = np.clip((wj_e[trop] * wu_e[trop] + wj_n[trop] * wu_n[trop]) / (spd_j[trop] * spd_u[trop]), -1.0, 1.0)
            ang = np.degrees(np.arccos(cos_a))
            wind_rev_90_frac = float(np.mean(ang >= 90.0))
            wind_rev_mean_deg = float(np.mean(ang))

    itcz_jan = decode_itcz_curve(fields["itcz_jan_deg"], cell_lon, n_cells)
    itcz_jul = decode_itcz_curve(fields["itcz_jul_deg"], cell_lon, n_cells)
    itcz_jan_range = (
        [round(float(np.nanmin(itcz_jan[1])), 2), round(float(np.nanmax(itcz_jan[1])), 2)]
        if itcz_jan is not None else None
    )
    itcz_jul_range = (
        [round(float(np.nanmin(itcz_jul[1])), 2), round(float(np.nanmax(itcz_jul[1])), 2)]
        if itcz_jul is not None else None
    )

    stats = {
        "run_dir": str(run_dir),
        "order": order,
        "cells": n_cells,
        "ocean_fraction": round(float(np.mean(is_ocean)), 4),
        "non_finite_counts": bad_counts,
        "temp_mean_global_c": round(float(np.nanmean(temp_mean)), 2),
        "temp_eq_c": round(eq_temp, 2),
        "temp_pole_c": round(pol_temp, 2),
        "temp_eq_minus_pole_k": round(eq_temp - pol_temp, 2),
        "temp_amp_eq_ocean_k": round(eq_ocean_amp, 2),
        "temp_amp_land_p99_k": round(land_amp_p99, 2),
        "temp_amp_land_max_k": round(land_amp_max, 2),
        "temp_amp_siberia_mean_k": round(siberia_amp_mean, 2),
        "temp_amp_siberia_max_k": round(siberia_amp, 2),
        "sea_ice_ocean_mean_frac": round(sea_ice_area_frac, 4),
        "stommel_psi_min_sv": round(psi_min, 2),
        "stommel_psi_max_sv": round(psi_max, 2),
        "upwelling_min_m_day": round(upw_min, 3),
        "upwelling_p99_m_day": round(upw_p99, 3),
        "upwelling_max_m_day": round(upw_max, 3),
        "tropics_wind_rev_mean_deg": round(wind_rev_mean_deg, 1),
        "tropics_wind_rev_ge90_frac": round(wind_rev_90_frac, 3),
        "itcz_jan_lat_range_deg": itcz_jan_range,
        "itcz_jul_lat_range_deg": itcz_jul_range,
    }

    # Check optional M3 fields
    m3_candidates = [
        "precip_annual_m_yr", "precip_jan_m_yr", "precip_jul_m_yr",
        "aridity_index", "evap_annual_m_yr", "seasonality_index",
    ]
    stats["m3_fields_present"] = [k for k in m3_candidates if (run_dir / f"{k}.f32").exists()]

    # ------------------------------------------------------------------
    # Build equirectangular grids & render 3x2 contact sheet (2400x1350)
    # ------------------------------------------------------------------
    w, h = 720, 360
    eq_pix = make_equirect_lookup(w, h, order)
    extent = [-180.0, 180.0, -90.0, 90.0]
    lons_1d = np.linspace(-180.0, 180.0, w)
    lats_1d = np.linspace(90.0, -90.0, h)

    coast_grid = is_land[eq_pix].astype(np.float32)

    fig, axes = plt.subplots(2, 3, figsize=(24.0, 13.5), dpi=100, facecolor="#0e1318")
    axes = axes.ravel()

    obliq = meta.get("obliquity_deg", meta.get("genotype", {}).get("obliquity_deg", "?"))
    s0 = meta.get("s0", meta.get("S0", meta.get("solar_constant_w_m2", meta.get("genotype", {}).get("s0", meta.get("genotype", {}).get("S0", "?")))))
    sheet_title = title or f"PlanetClimate M2 — {run_dir.name}"
    subtitle = (
        f"o{order} ({n_cells:,} cells) | obliq={obliq}° | S0={s0} | "
        f"ocean={stats['ocean_fraction']:.1%} | Tmean={stats['temp_mean_global_c']:.1f}°C | "
        f"ΔT(eq-pole)={stats['temp_eq_minus_pole_k']:.1f}K | "
        f"amp(land p99)={stats['temp_amp_land_p99_k']:.1f}K | "
        f"ψ=[{stats['stommel_psi_min_sv']:.1f}, {stats['stommel_psi_max_sv']:.1f}] Sv | "
        f"upw(p99)={stats['upwelling_p99_m_day']:.2f} m/d | "
        f"NaN/Inf={sum(bad_counts.values())}"
    )
    fig.suptitle(sheet_title, color="#f2f6fa", fontsize=19, fontweight="bold", y=0.975)
    fig.text(0.5, 0.94, subtitle, color="#b8c7d9", fontsize=11.5, ha="center")

    def style_ax(ax: plt.Axes, panel_title: str) -> None:
        ax.set_facecolor("#151c24")
        ax.set_title(panel_title, color="#f2f6fa", fontsize=12.5, fontweight="bold", pad=8)
        ax.set_xlim(-180, 180)
        ax.set_ylim(-90, 90)
        ax.set_xticks([-180, -120, -60, 0, 60, 120, 180])
        ax.set_yticks([-90, -60, -30, 0, 30, 60, 90])
        ax.tick_params(colors="#a7b7c8", labelsize=8.5)
        ax.grid(color="white", alpha=0.14, linewidth=0.5, linestyle="--")

    def add_coast(ax: plt.Axes, color: str = "#111111", lw: float = 0.75, alpha: float = 0.9) -> None:
        if np.any(coast_grid > 0.5) and np.any(coast_grid < 0.5):
            ax.contour(lons_1d, lats_1d, coast_grid, levels=[0.5], colors=color, linewidths=lw, alpha=alpha)

    def add_cb(im, ax: plt.Axes, label: str) -> None:
        cb = fig.colorbar(im, ax=ax, fraction=0.036, pad=0.025, shrink=0.86)
        cb.set_label(label, color="#d5e0eb", fontsize=9.5)
        cb.ax.yaxis.set_tick_params(color="#a7b7c8", labelsize=8.5)
        plt.setp(cb.ax.get_yticklabels(), color="#d5e0eb")
        cb.outline.set_edgecolor("#394656")

    def draw_quiver(ax: plt.Axes, u_cell: np.ndarray | None, v_cell: np.ndarray | None) -> None:
        if u_cell is None or v_cell is None:
            return
        stride_lon, stride_lat = 28, 18
        qlons = np.linspace(-172.0, 172.0, stride_lon)
        qlats = np.linspace(-82.0, 82.0, stride_lat)
        lg, ag = np.meshgrid(np.radians(qlons), np.radians(qlats))
        cl = np.cos(ag)
        qdirs = np.stack([cl * np.cos(lg), cl * np.sin(lg), np.sin(ag)], axis=-1)
        qpix = healpix_vec2pix(qdirs, order)
        uu = u_cell[qpix]
        vv = v_cell[qpix]
        spd = np.hypot(uu, vv)
        max_spd = max(float(np.nanpercentile(spd, 95)), 1.0)
        # Scale arrows nicely without cluttering poles
        scale_factor = np.where(spd > 0.5, 1.0 / np.maximum(spd, 1e-3), 0.0) * np.clip(spd / max_spd, 0.25, 1.2)
        ax.quiver(
            np.degrees(lg), np.degrees(ag),
            uu * scale_factor, vv * scale_factor,
            color="#ffffff", alpha=0.82, scale=28.0, width=0.0024,
            headwidth=3.6, headlength=4.2, pivot="mid", edgecolor="#000000", linewidth=0.2,
        )

    # Shared temp limits for Panels 1, 3, 4
    all_t = [temp_mean]
    if fields["temp_jan_c"] is not None:
        all_t.append(fields["temp_jan_c"])
    if fields["temp_jul_c"] is not None:
        all_t.append(fields["temp_jul_c"])
    t_cat = np.concatenate([a[np.isfinite(a)] for a in all_t])
    t_vmin = min(-40.0, float(np.percentile(t_cat, 1)))
    t_vmax = max(35.0, float(np.percentile(t_cat, 99)))

    # Panel 1: Annual Mean Surface Temp + Sea Ice + Coastlines
    ax0 = axes[0]
    im0 = ax0.imshow(temp_mean[eq_pix], extent=extent, origin="upper", cmap="RdYlBu_r", vmin=t_vmin, vmax=t_vmax)
    add_coast(ax0, color="#0d1117", lw=0.8)
    if sea_ice is not None:
        ice_g = sea_ice[eq_pix]
        if np.any(ice_g > 0.15) and np.any(ice_g < 0.15):
            ax0.contour(lons_1d, lats_1d, ice_g, levels=[0.15, 0.5], colors=["#a5f3fc", "#ffffff"], linewidths=[0.9, 1.2])
    style_ax(ax0, f"1. Annual Mean Surface Temp (eq={eq_temp:.1f}°C, pole={pol_temp:.1f}°C)")
    add_cb(im0, ax0, "°C")

    # Panel 2: Seasonal Temperature Range (temp_amp_c = 2|T1|)
    ax1 = axes[1]
    amp_max_plot = max(30.0, float(np.nanpercentile(t_amp, 99.5)))
    im1 = ax1.imshow(t_amp[eq_pix], extent=extent, origin="upper", cmap="inferno", vmin=0.0, vmax=amp_max_plot)
    add_coast(ax1, color="#e2e8f0", lw=0.75, alpha=0.85)
    style_ax(ax1, f"2. Seasonal Temp Range 2|T₁| (eq ocean={eq_ocean_amp:.1f}K, land p99={land_amp_p99:.1f}K)")
    add_cb(im1, ax1, "K")

    # Panel 3: Jan Temp + Jan Winds + Jan ITCZ
    ax2 = axes[2]
    t_jan = fields["temp_jan_c"] if fields["temp_jan_c"] is not None else temp_mean
    im2 = ax2.imshow(t_jan[eq_pix], extent=extent, origin="upper", cmap="RdYlBu_r", vmin=t_vmin, vmax=t_vmax)
    add_coast(ax2, color="#0d1117", lw=0.7)
    draw_quiver(ax2, wj_e, wj_n)
    if itcz_jan is not None:
        ax2.plot(itcz_jan[0], itcz_jan[1], color="#22ff88", linewidth=1.8, linestyle="-", label="ITCZ (Jan)")
        ax2.legend(loc="lower left", fontsize=8, facecolor="#10161d", edgecolor="#3a4a5e", labelcolor="white")
    style_ax(ax2, "3. January Temp + Surface Winds + ITCZ")
    add_cb(im2, ax2, "°C")

    # Panel 4: Jul Temp + Jul Winds + Jul ITCZ
    ax3 = axes[3]
    t_jul = fields["temp_jul_c"] if fields["temp_jul_c"] is not None else temp_mean
    im3 = ax3.imshow(t_jul[eq_pix], extent=extent, origin="upper", cmap="RdYlBu_r", vmin=t_vmin, vmax=t_vmax)
    add_coast(ax3, color="#0d1117", lw=0.7)
    draw_quiver(ax3, wu_e, wu_n)
    if itcz_jul is not None:
        ax3.plot(itcz_jul[0], itcz_jul[1], color="#ffdd33", linewidth=1.8, linestyle="-", label="ITCZ (Jul)")
        ax3.legend(loc="lower left", fontsize=8, facecolor="#10161d", edgecolor="#3a4a5e", labelcolor="white")
    rev_txt = f" | ≥90° rev={wind_rev_90_frac:.0%}" if np.isfinite(wind_rev_90_frac) else ""
    style_ax(ax3, f"4. July Temp + Surface Winds + ITCZ{rev_txt}")
    add_cb(im3, ax3, "°C")

    # Panel 5: Stommel Ocean Streamfunction (psi, Sv)
    ax4 = axes[4]
    if psi is not None:
        psi_masked = np.where(is_ocean, psi, np.nan)[eq_pix]
        p_abs = max(5.0, float(np.nanpercentile(np.abs(psi[is_ocean]), 99.0))) if np.any(is_ocean) else 10.0
        cmap_psi = plt.get_cmap("coolwarm").copy()
        cmap_psi.set_bad(color="#2a2d33")
        im4 = ax4.imshow(
            psi_masked, extent=extent, origin="upper", cmap=cmap_psi,
            norm=TwoSlopeNorm(vmin=-p_abs, vcenter=0.0, vmax=p_abs),
        )
        add_coast(ax4, color="#d0dae5", lw=0.7)
        if np.any(np.isfinite(psi_masked)):
            ax4.contour(lons_1d, lats_1d, np.nan_to_num(psi_masked, nan=0.0), levels=[0.0], colors="#111111", linewidths=0.5, alpha=0.5)
        add_cb(im4, ax4, "Sv (10⁶ m³/s)")
    style_ax(ax4, f"5. Stommel Streamfunction ψ (min={psi_min:.1f}, max={psi_max:.1f} Sv)")

    # Panel 6: Ekman Coastal / Equatorial Upwelling (m/day)
    ax5 = axes[5]
    if upw is not None:
        upw_masked = np.where(is_ocean, upw, np.nan)[eq_pix]
        u_abs = max(0.2, float(np.nanpercentile(np.abs(upw[is_ocean]), 99.0))) if np.any(is_ocean) else 1.0
        cmap_upw = plt.get_cmap("RdBu_r").copy()
        cmap_upw.set_bad(color="#2a2d33")
        im5 = ax5.imshow(
            upw_masked, extent=extent, origin="upper", cmap=cmap_upw,
            norm=TwoSlopeNorm(vmin=-u_abs, vcenter=0.0, vmax=u_abs),
        )
        add_coast(ax5, color="#e2e8f0", lw=0.7)
        add_cb(im5, ax5, "m/day (+ up)")
    style_ax(ax5, f"6. Ekman Upwelling w_E (p99={upw_p99:.2f}, max={upw_max:.2f} m/d)")

    fig.subplots_adjust(left=0.035, right=0.965, top=0.89, bottom=0.045, wspace=0.18, hspace=0.20)
    final_out = out_path if out_path is not None else (run_dir / "climate_m2_sheet.png")
    final_out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(final_out, dpi=100, facecolor=fig.get_facecolor())
    plt.close(fig)
    stats["output_png"] = str(final_out)
    return stats


def _region_stat(arr: np.ndarray, mask: np.ndarray) -> float | None:
    if not np.any(mask):
        return None
    vals = arr[mask]
    vals = vals[np.isfinite(vals)]
    if vals.size == 0:
        return None
    return round(float(np.mean(vals)), 3)


def compute_earth_calibration(
    run_dir: Path,
    meta: dict,
    temp_mean: np.ndarray,
    t_amp: np.ndarray,
    sea_ice: np.ndarray | None,
    is_ocean: np.ndarray,
    is_land: np.ndarray,
    cell_lon: np.ndarray,
    cell_lat: np.ndarray,
    p_ann: np.ndarray,
    e_ann: np.ndarray | None,
    p_monthly: np.ndarray | None,
) -> dict:
    abs_lat = np.abs(cell_lat)
    eq_mask = abs_lat <= 10.0
    eq_ocean = eq_mask & is_ocean
    subtrop_land = is_land & (abs_lat >= 20.0) & (abs_lat <= 30.0)
    midlat_all = (abs_lat >= 40.0) & (abs_lat <= 55.0)
    siberia = is_land & (cell_lat >= 50.0) & (cell_lat <= 70.0) & (cell_lon >= 60.0) & (cell_lon <= 150.0)

    # Zonal-mean ITCZ peak P (1-deg bins in [-30, 30])
    zonal_bins = np.linspace(-30.0, 30.0, 61)
    zonal_p = []
    for i in range(len(zonal_bins) - 1):
        m = (cell_lat >= zonal_bins[i]) & (cell_lat < zonal_bins[i + 1])
        if np.any(m):
            zonal_p.append(float(np.nanmean(p_ann[m])))
    itcz_peak_p = max(zonal_p) if zonal_p else float("nan")

    # Subtropical land minimum zonal-band mean P (20-30 deg)
    st_p_vals = p_ann[subtrop_land]
    subtrop_land_p10 = float(np.nanpercentile(st_p_vals, 10)) if st_p_vals.size else float("nan")
    subtrop_land_mean = float(np.nanmean(st_p_vals)) if st_p_vals.size else float("nan")

    # West-coast deserts (lon/lat boxes on o6 Earth mask)
    atacama = is_land & (cell_lat >= -28.0) & (cell_lat <= -15.0) & (cell_lon >= -74.0) & (cell_lon <= -68.0)
    namib = is_land & (cell_lat >= -28.0) & (cell_lat <= -16.0) & (cell_lon >= 11.0) & (cell_lon <= 18.0)
    w_sahara = is_land & (cell_lat >= 18.0) & (cell_lat <= 28.0) & (cell_lon >= -18.0) & (cell_lon <= -5.0)

    # South Asian monsoon 4-month summer share (Jun-Sep = indices 5,6,7,8)
    s_asia = is_land & (cell_lat >= 8.0) & (cell_lat <= 28.0) & (cell_lon >= 68.0) & (cell_lon <= 95.0)
    monsoon_share = None
    if p_monthly is not None and p_monthly.shape[0] == 12 and np.any(s_asia):
        ann_sum = np.sum(p_monthly[:, s_asia], axis=0)
        jjas_sum = np.sum(p_monthly[5:9, s_asia], axis=0)
        valid = ann_sum > 1e-4
        if np.any(valid):
            monsoon_share = round(float(np.mean(jjas_sum[valid] / ann_sum[valid])), 3)

    cal = {
        "global_mean_t_c": round(float(np.nanmean(temp_mean)), 2),
        "eq_mean_t_c": round(float(np.nanmean(temp_mean[eq_mask])), 2),
        "polar_sea_ice_pct": round(100.0 * float(np.nanmean(sea_ice[is_ocean])), 2) if (sea_ice is not None and np.any(is_ocean)) else None,
        "global_mean_p_m_yr": round(float(np.nanmean(p_ann)), 3),
        "land_mean_p_m_yr": _region_stat(p_ann, is_land),
        "ocean_mean_e_m_yr": _region_stat(e_ann, is_ocean) if e_ann is not None else None,
        "water_balance_rel_err": meta.get("water_balance_rel_err"),
        "zonal_itcz_peak_p_m_yr": round(itcz_peak_p, 3),
        "subtrop_land_p_mean_m_yr": round(subtrop_land_mean, 3),
        "subtrop_land_p10_m_yr": round(subtrop_land_p10, 3),
        "midlat_mean_p_m_yr": _region_stat(p_ann, midlat_all),
        "atacama_p_m_yr": _region_stat(p_ann, atacama),
        "namib_p_m_yr": _region_stat(p_ann, namib),
        "w_sahara_p_m_yr": _region_stat(p_ann, w_sahara),
        "s_asia_jjas_monsoon_share": monsoon_share,
        "siberia_amp_mean_k": _region_stat(t_amp, siberia),
        "siberia_amp_max_k": round(float(np.nanmax(t_amp[siberia])), 2) if np.any(siberia) else None,
        "eq_ocean_amp_mean_k": _region_stat(t_amp, eq_ocean),
    }
    return cal


def render_m3_sheet(run_dir: Path, out_path: Path | None = None, title: str | None = None) -> dict | None:
    p_ann = load_field(run_dir, "precip_annual_m_yr", required=False)
    if p_ann is None:
        return None

    meta_path = run_dir / "climate_meta.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}

    n_cells = int(p_ann.size)
    order = healpix_order_from_count(n_cells)

    temp_mean = load_field(run_dir, "temp_mean_c", required=False)
    t_amp = load_field(run_dir, "temp_amp_c", required=False)
    sea_ice = load_field(run_dir, "sea_ice_frac", required=False)
    elev = load_field(run_dir, "elev_km", required=False)
    conn_o = load_field(run_dir, "connected_ocean", required=False)
    aridity = load_field(run_dir, "aridity_index", required=False)
    flood_share = load_field(run_dir, "flood_rain_share", required=False)
    evap_ann = load_field(run_dir, "evap_annual_m_yr", required=False)
    upw = load_field(run_dir, "upwelling_m_day", required=False)
    p_monthly_raw = load_field(run_dir, "precip_monthly_m_yr", required=False)
    wj_e = load_field(run_dir, "wind_jan_east_ms", required=False)
    wj_n = load_field(run_dir, "wind_jan_north_ms", required=False)
    wu_e = load_field(run_dir, "wind_jul_east_ms", required=False)
    wu_n = load_field(run_dir, "wind_jul_north_ms", required=False)
    itcz_jan_raw = load_field(run_dir, "itcz_jan_deg", required=False)
    itcz_jul_raw = load_field(run_dir, "itcz_jul_deg", required=False)

    p_monthly = None
    if p_monthly_raw is not None and p_monthly_raw.size == 12 * n_cells:
        p_monthly = p_monthly_raw.reshape(12, n_cells)
    p_jan = p_monthly[0] if p_monthly is not None else load_field(run_dir, "precip_jan_m_yr", required=False)
    p_jul = p_monthly[6] if p_monthly is not None else load_field(run_dir, "precip_jul_m_yr", required=False)

    bad_counts = {}
    for k, a in {
        "precip_annual_m_yr": p_ann,
        "precip_monthly_m_yr": p_monthly_raw,
        "aridity_index": aridity,
        "flood_rain_share": flood_share,
        "evap_annual_m_yr": evap_ann,
    }.items():
        if a is not None:
            bad = int(np.sum(~np.isfinite(a)))
            if bad > 0:
                bad_counts[k] = bad

    if conn_o is not None:
        is_ocean = conn_o > 0.5
    elif elev is not None:
        is_ocean = elev < 0.0
    else:
        is_ocean = np.zeros(n_cells, dtype=bool)
    is_land = ~is_ocean

    dirs = healpix_pix2vec(order)
    cell_lon = np.degrees(np.arctan2(dirs[:, 1].astype(np.float64), dirs[:, 0].astype(np.float64)))
    cell_lat = np.degrees(np.arcsin(np.clip(dirs[:, 2].astype(np.float64), -1.0, 1.0)))
    itcz_jan = decode_itcz_curve(itcz_jan_raw, cell_lon, n_cells)
    itcz_jul = decode_itcz_curve(itcz_jul_raw, cell_lon, n_cells)

    w, h = 720, 360
    eq_pix = make_equirect_lookup(w, h, order)
    extent = [-180.0, 180.0, -90.0, 90.0]
    lons_1d = np.linspace(-180.0, 180.0, w)
    lats_1d = np.linspace(90.0, -90.0, h)
    coast_grid = is_land[eq_pix].astype(np.float32)

    fig, axes = plt.subplots(2, 3, figsize=(24.0, 13.5), dpi=100, facecolor="#0e1318")
    axes = axes.ravel()

    obliq = meta.get("obliquity_deg", meta.get("genotype", {}).get("obliquity_deg", "?"))
    s0 = meta.get("s0", meta.get("genotype", {}).get("s0", "?"))
    wscale = meta.get("genotype", {}).get("water_inventory_scale", meta.get("water_inventory_scale", 1.0))
    wb_err = meta.get("water_balance_rel_err", None)
    wb_str = f"{wb_err:.2e}" if isinstance(wb_err, (int, float)) else "?"
    p_mean = float(np.nanmean(p_ann))
    p_land_mean = float(np.nanmean(p_ann[is_land])) if np.any(is_land) else float("nan")
    e_ocn_mean = float(np.nanmean(evap_ann[is_ocean])) if (evap_ann is not None and np.any(is_ocean)) else float("nan")

    sheet_title = title or f"PlanetClimate M3 Moisture & Hydroclimate — {run_dir.name}"
    subtitle = (
        f"o{order} | obliq={obliq}° | S0={s0} | water_scale={wscale} | "
        f"Pmean={p_mean:.2f} m/yr | Pland={p_land_mean:.2f} m/yr | "
        f"Eocean={e_ocn_mean:.2f} m/yr | wb_err={wb_str} | NaN/Inf={sum(bad_counts.values())}"
    )
    fig.suptitle(sheet_title, color="#f2f6fa", fontsize=19, fontweight="bold", y=0.975)
    fig.text(0.5, 0.94, subtitle, color="#b8c7d9", fontsize=11.5, ha="center")

    def style_ax(ax: plt.Axes, panel_title: str) -> None:
        ax.set_facecolor("#151c24")
        ax.set_title(panel_title, color="#f2f6fa", fontsize=12.5, fontweight="bold", pad=8)
        ax.set_xlim(-180, 180)
        ax.set_ylim(-90, 90)
        ax.set_xticks([-180, -120, -60, 0, 60, 120, 180])
        ax.set_yticks([-90, -60, -30, 0, 30, 60, 90])
        ax.tick_params(colors="#a7b7c8", labelsize=8.5)
        ax.grid(color="white", alpha=0.14, linewidth=0.5, linestyle="--")

    def add_coast(ax: plt.Axes, color: str = "#111111", lw: float = 0.75, alpha: float = 0.9) -> None:
        if np.any(coast_grid > 0.5) and np.any(coast_grid < 0.5):
            ax.contour(lons_1d, lats_1d, coast_grid, levels=[0.5], colors=color, linewidths=lw, alpha=alpha)

    def add_cb(im, ax: plt.Axes, label: str) -> None:
        cb = fig.colorbar(im, ax=ax, fraction=0.036, pad=0.025, shrink=0.86)
        cb.set_label(label, color="#d5e0eb", fontsize=9.5)
        cb.ax.yaxis.set_tick_params(color="#a7b7c8", labelsize=8.5)
        plt.setp(cb.ax.get_yticklabels(), color="#d5e0eb")
        cb.outline.set_edgecolor("#394656")

    def draw_quiver(ax: plt.Axes, u_cell: np.ndarray | None, v_cell: np.ndarray | None) -> None:
        if u_cell is None or v_cell is None:
            return
        qlons = np.linspace(-172.0, 172.0, 28)
        qlats = np.linspace(-82.0, 82.0, 18)
        lg, ag = np.meshgrid(np.radians(qlons), np.radians(qlats))
        cl = np.cos(ag)
        qdirs = np.stack([cl * np.cos(lg), cl * np.sin(lg), np.sin(ag)], axis=-1)
        qpix = healpix_vec2pix(qdirs, order)
        uu, vv = u_cell[qpix], v_cell[qpix]
        spd = np.hypot(uu, vv)
        max_spd = max(float(np.nanpercentile(spd, 95)), 1.0)
        sf = np.where(spd > 0.5, 1.0 / np.maximum(spd, 1e-3), 0.0) * np.clip(spd / max_spd, 0.25, 1.2)
        ax.quiver(
            np.degrees(lg), np.degrees(ag), uu * sf, vv * sf,
            color="#ffffff", alpha=0.78, scale=28.0, width=0.0023,
            headwidth=3.5, headlength=4.0, pivot="mid", edgecolor="#000000", linewidth=0.2,
        )

    p_vmax = max(4.0, float(np.nanpercentile(p_ann, 99.2)))
    cmap_rain = LinearSegmentedColormap.from_list(
        "rain_sqrt",
        ["#e8dec8", "#b9d3b8", "#5ea89b", "#2a75a8", "#1c3d82", "#591d7d"],
    )

    # Panel 1: Annual Mean Precipitation (sqrt norm)
    ax0 = axes[0]
    im0 = ax0.imshow(
        np.clip(p_ann, 0.0, p_vmax)[eq_pix], extent=extent, origin="upper",
        cmap=cmap_rain, norm=PowerNorm(gamma=0.5, vmin=0.0, vmax=p_vmax),
    )
    add_coast(ax0, color="#111111", lw=0.8)
    style_ax(ax0, f"1. Annual Precipitation (mean={p_mean:.2f}, land={p_land_mean:.2f} m/yr)")
    add_cb(im0, ax0, "m/yr (sqrt scale)")

    # Panel 2: Aridity Index log10(AI)
    ax1 = axes[1]
    if aridity is not None:
        ai_log = np.log10(np.clip(aridity, 1e-2, 10.0))
        cmap_ai = LinearSegmentedColormap.from_list(
            "aridity",
            ["#7a3e1a", "#c99a5b", "#e3d19a", "#78ab5c", "#2d7d57", "#1e4b8a"],
        )
        ai_masked = np.where(is_land, ai_log, np.nan)[eq_pix]
        cmap_ai.set_bad(color="#1d2b38")
        im1 = ax1.imshow(ai_masked, extent=extent, origin="upper", cmap=cmap_ai, vmin=-1.3, vmax=0.7)
        add_coast(ax1, color="#d0dae5", lw=0.75)
        add_cb(im1, ax1, "log₁₀(AI = P/PET)")
    style_ax(ax1, "2. Aridity Index log₁₀(P/PET) (arid<-0.7, humid>0)")

    # Panel 3: Wet-Season / Flood Rain Share
    ax2 = axes[2]
    if flood_share is not None:
        fs_masked = np.where(is_land, np.clip(flood_share, 0.25, 1.0), np.nan)[eq_pix]
        cmap_fs = plt.get_cmap("magma_r").copy()
        cmap_fs.set_bad(color="#1d2b38")
        im2 = ax2.imshow(fs_masked, extent=extent, origin="upper", cmap=cmap_fs, vmin=0.25, vmax=0.90)
        add_coast(ax2, color="#d0dae5", lw=0.75)
        add_cb(im2, ax2, "max 3-mo / annual")
    fs_mean = float(np.nanmean(flood_share[is_land])) if (flood_share is not None and np.any(is_land)) else float("nan")
    style_ax(ax2, f"3. Flood / Wet-Season Rain Share (land mean={fs_mean:.2f})")

    # Panel 4: Jan Precip + Winds + ITCZ
    ax3 = axes[3]
    if p_jan is not None:
        pm_vmax = max(4.5, float(np.nanpercentile(p_jan, 99.0)))
        im3 = ax3.imshow(
            np.clip(p_jan, 0.0, pm_vmax)[eq_pix], extent=extent, origin="upper",
            cmap=cmap_rain, norm=PowerNorm(gamma=0.5, vmin=0.0, vmax=pm_vmax),
        )
        add_coast(ax3, color="#111111", lw=0.7)
        draw_quiver(ax3, wj_e, wj_n)
        if itcz_jan is not None:
            ax3.plot(itcz_jan[0], itcz_jan[1], color="#22ff88", linewidth=1.8, label="ITCZ (Jan)")
            ax3.legend(loc="lower left", fontsize=8, facecolor="#10161d", edgecolor="#3a4a5e", labelcolor="white")
        add_cb(im3, ax3, "m/yr rate")
    style_ax(ax3, "4. January Precip + Surface Winds + ITCZ")

    # Panel 5: Jul Precip + Winds + ITCZ
    ax4 = axes[4]
    if p_jul is not None:
        pm_vmax_j = max(4.5, float(np.nanpercentile(p_jul, 99.0)))
        im4 = ax4.imshow(
            np.clip(p_jul, 0.0, pm_vmax_j)[eq_pix], extent=extent, origin="upper",
            cmap=cmap_rain, norm=PowerNorm(gamma=0.5, vmin=0.0, vmax=pm_vmax_j),
        )
        add_coast(ax4, color="#111111", lw=0.7)
        draw_quiver(ax4, wu_e, wu_n)
        if itcz_jul is not None:
            ax4.plot(itcz_jul[0], itcz_jul[1], color="#ffdd33", linewidth=1.8, label="ITCZ (Jul)")
            ax4.legend(loc="lower left", fontsize=8, facecolor="#10161d", edgecolor="#3a4a5e", labelcolor="white")
        add_cb(im4, ax4, "m/yr rate")
    style_ax(ax4, "5. July Precip + Surface Winds + ITCZ")

    # Panel 6: Annual Ocean Evaporation + Coastal Upwelling Contour
    ax5 = axes[5]
    if evap_ann is not None:
        ev_masked = np.where(is_ocean, np.maximum(evap_ann, 0.0), np.nan)[eq_pix]
        ev_vmax = max(2.5, float(np.nanpercentile(evap_ann[is_ocean], 99.0))) if np.any(is_ocean) else 3.0
        cmap_ev = plt.get_cmap("viridis").copy()
        cmap_ev.set_bad(color="#2a2d33")
        im5 = ax5.imshow(ev_masked, extent=extent, origin="upper", cmap=cmap_ev, vmin=0.0, vmax=ev_vmax)
        add_coast(ax5, color="#e2e8f0", lw=0.75)
        if upw is not None:
            upw_g = np.where(is_ocean, upw, 0.0)[eq_pix]
            if np.any(upw_g > 0.5):
                ax5.contour(lons_1d, lats_1d, upw_g, levels=[0.5, 2.0], colors=["#ff9966", "#ff3333"], linewidths=[0.8, 1.1])
        add_cb(im5, ax5, "m/yr")
    style_ax(ax5, f"6. Ocean Evaporation (mean={e_ocn_mean:.2f} m/yr) + w_E contour")

    fig.subplots_adjust(left=0.035, right=0.965, top=0.89, bottom=0.045, wspace=0.18, hspace=0.20)
    final_out = out_path if out_path is not None else (run_dir / "climate_m3_sheet.png")
    final_out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(final_out, dpi=100, facecolor=fig.get_facecolor())
    plt.close(fig)

    result = {
        "output_m3_png": str(final_out),
        "non_finite_counts_m3": bad_counts,
        "earth_calibration": compute_earth_calibration(
            run_dir, meta,
            temp_mean if temp_mean is not None else np.zeros(n_cells, dtype=np.float32),
            t_amp if t_amp is not None else np.zeros(n_cells, dtype=np.float32),
            sea_ice, is_ocean, is_land, cell_lon, cell_lat, p_ann, evap_ann, p_monthly,
        ),
    }
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description="Render 3x2 M2 (and M3 if present) climate contact sheets.")
    parser.add_argument("run_dir", type=Path, help="PlanetClimate output directory")
    parser.add_argument("--out", type=Path, default=None, help="Output M2 PNG path")
    parser.add_argument("--out-m3", type=Path, default=None, help="Output M3 PNG path")
    parser.add_argument("--title", type=str, default=None, help="Custom figure title")
    args = parser.parse_args()
    stats = render_sheet(args.run_dir, out_path=args.out, title=args.title)
    m3_stats = render_m3_sheet(args.run_dir, out_path=args.out_m3)
    if m3_stats is not None:
        stats["m3"] = m3_stats
    print(json.dumps(stats, indent=2))


if __name__ == "__main__":
    main()
