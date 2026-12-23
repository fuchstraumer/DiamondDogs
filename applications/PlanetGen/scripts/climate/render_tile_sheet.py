#!/usr/bin/env python3
"""Render a 2x3 comparison contact sheet for M4 fine-tile climate downscaling.

Compares an LFPM tile directory (`climate_m4_cand1_lfpm`) and a GeoDS tile directory
(`climate_m4_cand1_geods`):
  Row 1: Fine terrain hillshade | Coarse L0 precip | Fine LFPM precip
  Row 2: Fine GeoDS precip      | LFPM rain-shadow anomaly | Fine surface temp + flood stats

Outputs:
  - climate_m4_tile_sheet.png (2400x1350)
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.colors import LinearSegmentedColormap, PowerNorm, TwoSlopeNorm


def _load_first(run_dir: Path, names: list[str], required: bool = False) -> np.ndarray | None:
    for n in names:
        p = run_dir / n
        if p.exists():
            if p.suffix == ".u8":
                return np.fromfile(p, dtype=np.uint8).astype(np.float32)
            return np.fromfile(p, dtype=np.float32)
    if required:
        raise FileNotFoundError(f"None of {names} found in {run_dir}")
    return None


def _reshape_tile(arr: np.ndarray | None, w: int, h: int) -> np.ndarray | None:
    if arr is None:
        return None
    if arr.size == w * h:
        return arr.reshape(h, w)
    s = int(round(math.sqrt(arr.size)))
    if s * s == arr.size:
        return arr.reshape(s, s)
    return None


def _compute_hillshade(elev_m: np.ndarray, dx_m: float) -> np.ndarray:
    gy, gx = np.gradient(elev_m.astype(np.float64), dx_m)
    # NW illumination, mild vertical exaggeration
    exag = 3.0
    nx = -gx * exag
    ny = gy * exag
    nz = np.ones_like(nx)
    nlen = np.sqrt(nx * nx + ny * ny + nz * nz) + 1e-12
    lx, ly, lz = -0.55, 0.55, 0.63
    ll = math.sqrt(lx * lx + ly * ly + lz * lz)
    ndotl = (nx * lx + ny * ly + nz * lz) / (nlen * ll)
    return np.clip(ndotl, 0.15, 1.0).astype(np.float32)


def render_tile_sheet(lfpm_dir: Path, geods_dir: Path, out_path: Path) -> dict:
    meta_l = json.loads((lfpm_dir / "tile_meta.json").read_text(encoding="utf-8")) if (lfpm_dir / "tile_meta.json").exists() else {}
    meta_g = json.loads((geods_dir / "tile_meta.json").read_text(encoding="utf-8")) if (geods_dir / "tile_meta.json").exists() else {}

    w = int(meta_l.get("width", meta_l.get("grid_width", 256)))
    h = int(meta_l.get("height", meta_l.get("grid_height", 256)))
    dx_m = float(meta_l.get("dx_m", meta_l.get("cell_size_m", 3000.0)))
    size_km = dx_m * w / 1000.0

    elev_m = _reshape_tile(_load_first(lfpm_dir, ["tile_elev_m.f32", "elev_m.f32"], required=True), w, h)
    p_coarse = _reshape_tile(_load_first(lfpm_dir, ["tile_precip_coarse_m_yr.f32", "precip_coarse_m_yr.f32"], required=True), w, h)
    p_lfpm = _reshape_tile(_load_first(lfpm_dir, ["tile_precip_m_yr.f32", "precip_m_yr.f32"], required=True), w, h)
    p_geods = _reshape_tile(_load_first(geods_dir, ["tile_precip_m_yr.f32", "precip_m_yr.f32"], required=True), w, h)
    anom_l = _reshape_tile(_load_first(lfpm_dir, ["tile_rain_anomaly_log.f32", "tile_rain_anomaly.f32", "rain_anomaly_log.f32"]), w, h)
    t_fine = _reshape_tile(_load_first(lfpm_dir, ["tile_temp_c.f32", "temp_mean_c.f32", "temp_c.f32"]), w, h)
    flood_l = _reshape_tile(_load_first(lfpm_dir, ["tile_flood_rain_share.f32", "flood_rain_share.f32"]), w, h)

    if anom_l is None:
        anom_l = np.log(np.maximum(p_lfpm, 1e-4)) - np.log(np.maximum(p_coarse, 1e-4))

    bad_counts = {}
    for k, a in {
        "elev_m": elev_m, "p_coarse": p_coarse, "p_lfpm": p_lfpm,
        "p_geods": p_geods, "anom_lfpm": anom_l, "temp_c": t_fine,
    }.items():
        if a is not None:
            b = int(np.sum(~np.isfinite(a)))
            if b > 0:
                bad_counts[k] = b

    extent = [0.0, size_km, 0.0, size_km]
    p_max = max(
        0.25,
        1.25 * float(np.nanpercentile(np.concatenate([p_coarse.ravel(), p_lfpm.ravel(), p_geods.ravel()]), 99.0)),
    )
    cmap_rain = LinearSegmentedColormap.from_list(
        "tile_rain",
        ["#e8dec8", "#b9d3b8", "#5ea89b", "#2a75a8", "#1c3d82", "#591d7d"],
    )

    fig, axes = plt.subplots(2, 3, figsize=(24.0, 13.5), dpi=100, facecolor="#0e1318")
    axes = axes.ravel()

    mean_c = float(np.nanmean(p_coarse))
    mean_l = float(np.nanmean(p_lfpm))
    mean_g = float(np.nanmean(p_geods))
    fl_meta = meta_l.get("flood_share_mean", None)
    if flood_l is not None:
        fl_str = f"flood_share={float(np.nanmean(flood_l)):.2f}"
    elif isinstance(fl_meta, (int, float)):
        fl_str = f"flood_share={fl_meta:.2f}"
    else:
        fl_str = "flood_share=?"
    fig.suptitle(
        f"PlanetClimate M4 Fine-Tile Downscaling — {w}×{h} ({size_km:.0f} km, dx={dx_m/1000:.2f} km)",
        color="#f2f6fa", fontsize=19, fontweight="bold", y=0.975,
    )
    fig.text(
        0.5, 0.94,
        f"coarse_mean={mean_c:.3f} | lfpm_mean={mean_l:.3f} ({mean_l/max(mean_c,1e-6):.2f}x) | "
        f"geods_mean={mean_g:.3f} ({mean_g/max(mean_c,1e-6):.2f}x) | {fl_str} | NaN/Inf={sum(bad_counts.values())}",
        color="#b8c7d9", fontsize=11.5, ha="center",
    )

    def style_ax(ax: plt.Axes, title: str) -> None:
        ax.set_facecolor("#151c24")
        ax.set_title(title, color="#f2f6fa", fontsize=12.5, fontweight="bold", pad=8)
        ax.set_xlabel("km", color="#a7b7c8", fontsize=9)
        ax.set_ylabel("km", color="#a7b7c8", fontsize=9)
        ax.tick_params(colors="#a7b7c8", labelsize=8.5)

    def add_cb(im, ax: plt.Axes, label: str) -> None:
        cb = fig.colorbar(im, ax=ax, fraction=0.042, pad=0.025, shrink=0.88)
        cb.set_label(label, color="#d5e0eb", fontsize=9.5)
        cb.ax.yaxis.set_tick_params(color="#a7b7c8", labelsize=8.5)
        plt.setp(cb.ax.get_yticklabels(), color="#d5e0eb")
        cb.outline.set_edgecolor("#394656")

    # Panel 1: Fine terrain hillshade
    hs = _compute_hillshade(elev_m, dx_m)
    e_norm = np.clip((elev_m - np.nanmin(elev_m)) / max(float(np.nanmax(elev_m) - np.nanmin(elev_m)), 1.0), 0.0, 1.0)
    terr_rgb = plt.get_cmap("terrain")(e_norm)[..., :3]
    shaded = np.clip(terr_rgb * (0.45 + 0.65 * hs[..., None]), 0.0, 1.0)
    # Show sea level contour where ocean exists
    axes[0].imshow(shaded, extent=extent, origin="lower")
    if np.any(elev_m < 0.0) and np.any(elev_m >= 0.0):
        axes[0].contour(
            np.linspace(0, size_km, w), np.linspace(0, size_km, h),
            (elev_m >= 0.0).astype(float), levels=[0.5], colors="#111111", linewidths=0.8,
        )
    style_ax(axes[0], f"1. Fine Terrain Hillshade ([{elev_m.min():.0f}, {elev_m.max():.0f}] m)")

    # Panel 2: Coarse L0 precip
    im1 = axes[1].imshow(
        np.clip(p_coarse, 0.0, p_max), extent=extent, origin="lower",
        cmap=cmap_rain, norm=PowerNorm(gamma=0.6, vmin=0.0, vmax=p_max),
    )
    add_cb(im1, axes[1], "m/yr")
    style_ax(axes[1], f"2. Coarse L0 Precip (mean={mean_c:.3f} m/yr)")

    # Panel 3: Fine LFPM precip
    im2 = axes[2].imshow(
        np.clip(p_lfpm, 0.0, p_max), extent=extent, origin="lower",
        cmap=cmap_rain, norm=PowerNorm(gamma=0.6, vmin=0.0, vmax=p_max),
    )
    add_cb(im2, axes[2], "m/yr")
    style_ax(axes[2], f"3. Fine LFPM Precip (mean={mean_l:.3f} m/yr, max={p_lfpm.max():.2f})")

    # Panel 4: Fine GeoDS precip
    im3 = axes[3].imshow(
        np.clip(p_geods, 0.0, p_max), extent=extent, origin="lower",
        cmap=cmap_rain, norm=PowerNorm(gamma=0.6, vmin=0.0, vmax=p_max),
    )
    add_cb(im3, axes[3], "m/yr")
    style_ax(axes[3], f"4. Fine GeoDS High-Pass Precip (mean={mean_g:.3f}, max={p_geods.max():.2f})")

    # Panel 5: LFPM rain-shadow anomaly log(P_fine / G[P_fine])
    a_abs = max(0.35, float(np.nanpercentile(np.abs(anom_l), 99.0)))
    im4 = axes[4].imshow(
        anom_l, extent=extent, origin="lower", cmap="BrBG",
        norm=TwoSlopeNorm(vmin=-a_abs, vcenter=0.0, vmax=a_abs),
    )
    add_cb(im4, axes[4], "log(P_fine / G[P])")
    style_ax(axes[4], f"5. LFPM Rain-Shadow Anomaly ([{anom_l.min():.2f}, {anom_l.max():.2f}])")

    # Panel 6: Fine surface temp + flood share stats overlay
    if t_fine is not None:
        im5 = axes[5].imshow(t_fine, extent=extent, origin="lower", cmap="RdYlBu_r")
        add_cb(im5, axes[5], "°C")
        t_title = f"6. Fine Surface Temp ([{t_fine.min():.1f}, {t_fine.max():.1f}] °C)"
    else:
        im5 = axes[5].imshow(flood_l if flood_l is not None else np.zeros((h, w)), extent=extent, origin="lower", cmap="magma_r", vmin=0.25, vmax=0.9)
        add_cb(im5, axes[5], "max season / annual")
        t_title = "6. Fine Flood Rain Share"
    if flood_l is not None:
        axes[5].text(
            0.03, 0.94,
            f"Flood Share\nmean: {float(np.nanmean(flood_l)):.2f}\nmax:  {float(np.nanmax(flood_l)):.2f}",
            transform=axes[5].transAxes, color="white", fontsize=9.5, va="top",
            bbox={"boxstyle": "round,pad=0.35", "facecolor": "#0e1318cc", "edgecolor": "#4a5a6e"},
        )
    elif isinstance(fl_meta, (int, float)):
        axes[5].text(
            0.03, 0.94,
            f"Flood Share\nmean: {fl_meta:.2f}",
            transform=axes[5].transAxes, color="white", fontsize=9.5, va="top",
            bbox={"boxstyle": "round,pad=0.35", "facecolor": "#0e1318cc", "edgecolor": "#4a5a6e"},
        )
    style_ax(axes[5], t_title)

    fig.subplots_adjust(left=0.04, right=0.96, top=0.89, bottom=0.05, wspace=0.20, hspace=0.22)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_path, dpi=100, facecolor=fig.get_facecolor())
    plt.close(fig)

    stats = {
        "output_png": str(out_path),
        "grid": [w, h],
        "size_km": round(size_km, 2),
        "non_finite_counts": bad_counts,
        "elev_min_m": round(float(elev_m.min()), 1),
        "elev_max_m": round(float(elev_m.max()), 1),
        "precip_coarse_mean": round(mean_c, 4),
        "precip_lfpm_mean": round(mean_l, 4),
        "precip_lfpm_ratio": round(mean_l / max(mean_c, 1e-6), 4),
        "precip_geods_mean": round(mean_g, 4),
        "precip_geods_ratio": round(mean_g / max(mean_c, 1e-6), 4),
        "lfpm_anomaly_range": [round(float(anom_l.min()), 3), round(float(anom_l.max()), 3)],
        "temp_fine_range_c": [round(float(t_fine.min()), 2), round(float(t_fine.max()), 2)] if t_fine is not None else None,
        "flood_share_mean": round(float(np.nanmean(flood_l)), 3) if flood_l is not None else None,
    }
    return stats


def main() -> None:
    parser = argparse.ArgumentParser(description="Render M4 fine-tile downscaling comparison sheet.")
    parser.add_argument("lfpm_dir", type=Path, help="LFPM tile output dir")
    parser.add_argument("geods_dir", type=Path, help="GeoDS tile output dir")
    parser.add_argument("--out", type=Path, default=Path("build/planetgen_captures/2026-12-22/climate_m4_tile_sheet.png"))
    args = parser.parse_args()
    stats = render_tile_sheet(args.lfpm_dir, args.geods_dir, args.out)
    print(json.dumps(stats, indent=2))


if __name__ == "__main__":
    main()
