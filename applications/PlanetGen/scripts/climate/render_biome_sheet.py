#!/usr/bin/env python3
"""Render a 2x2 global biome cohesion comparison sheet for M4.

Panels:
  1. Physical baseline (`gamma=1.0`, `k=0`) — Whittaker biomes
  2. Hybrid world (`k=3`, `gamma=0.25`) — compressed (T_eff, AI_eff) Whittaker biomes
  3. ES2 Steppes single-identity (`k=1`, `gamma=0.15`) — soft-RBF 5-facies palette
  4. Uncompressed micro-facies residuals preserved at `gamma=0.15`
     (rain-shadow anomaly + cold-coast upwelling fog + playa basins)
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
from matplotlib.colors import TwoSlopeNorm

from render_climate_sheet import healpix_order_from_count, make_equirect_lookup


def _load(run_dir: Path, names: list[str], required: bool = False) -> np.ndarray | None:
    for n in names:
        p = run_dir / n
        if p.exists():
            if p.suffix == ".u8":
                return np.fromfile(p, dtype=np.uint8).astype(np.float32)
            return np.fromfile(p, dtype=np.float32)
    if required:
        raise FileNotFoundError(f"None of {names} found in {run_dir}")
    return None


def _smoothstep(e0: float, e1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / max(e1 - e0, 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def render_whittaker(elev_km: np.ndarray, is_ocean: np.ndarray, t_c: np.ndarray, p_m_yr: np.ndarray) -> np.ndarray:
    n = elev_km.size
    rgb = np.zeros((n, 3), dtype=np.float32)

    depth = np.clip(-elev_km / 4.2, 0.0, 1.0)[:, None]
    ocean = (
        np.array([0.16, 0.42, 0.58], dtype=np.float32) * (1.0 - depth)
        + np.array([0.04, 0.11, 0.24], dtype=np.float32) * depth
    )
    rgb[is_ocean] = ocean[is_ocean]

    is_land = ~is_ocean
    t = t_c[is_land]
    p = p_m_yr[is_land]
    col = np.empty((t.size, 3), dtype=np.float32)
    col[:] = [0.64, 0.68, 0.34]                                            # Temperate grassland
    col[t < -4.0] = [0.89, 0.92, 0.95]                                     # Ice / polar
    col[(t >= -4.0) & (t < 3.0)] = [0.58, 0.62, 0.56]                      # Tundra
    col[(t >= 3.0) & (t < 10.0) & (p >= 0.35)] = [0.22, 0.40, 0.28]        # Boreal / Taiga
    col[(t >= 10.0) & (t < 20.0) & (p >= 0.55)] = [0.22, 0.49, 0.24]       # Temperate forest
    col[(t >= 20.0) & (p >= 0.90)] = [0.10, 0.40, 0.17]                    # Tropical rainforest
    col[(t >= 18.0) & (p >= 0.35) & (p < 0.90)] = [0.72, 0.64, 0.30]       # Savanna
    col[(t >= 10.0) & (p < 0.30)] = [0.84, 0.72, 0.48]                     # Hot desert
    col[(t >= 3.0) & (t < 10.0) & (p < 0.35)] = [0.70, 0.62, 0.46]         # Cold steppe
    rgb[is_land] = col
    return np.clip(rgb, 0.0, 1.0)


def render_steppes_facies(
    elev_km: np.ndarray,
    is_ocean: np.ndarray,
    t_eff: np.ndarray,
    p_eff: np.ndarray,
    rain_anom: np.ndarray | None,
    cold_coast: np.ndarray | None,
    playa: np.ndarray | None,
) -> np.ndarray:
    n = elev_km.size
    rgb = np.zeros((n, 3), dtype=np.float32)

    depth = np.clip(-elev_km / 4.2, 0.0, 1.0)[:, None]
    shelf = np.array([0.30, 0.47, 0.59], dtype=np.float32)
    deep = np.array([0.07, 0.14, 0.25], dtype=np.float32)
    rgb[is_ocean] = (shelf * (1.0 - depth) + deep * depth)[is_ocean]

    is_land = ~is_ocean
    h_norm = np.clip(np.maximum(elev_km, 0.0) / 4.0, 0.0, 1.0)
    m = np.clip(p_eff / 1.4, 0.0, 1.0)
    anom = np.clip(rain_anom, -1.2, 1.2) if rain_anom is not None else np.zeros(n, dtype=np.float32)
    cold = _smoothstep(1.0, -10.0, t_eff)

    # 5 ES2 Steppes facies soft-blended via RBFs
    w_grass = 0.75 + 1.25 * np.exp(-((m - 0.40) / 0.28) ** 2) * (1.0 - 0.80 * h_norm)
    w_badlands = 1.65 * _smoothstep(0.35, 0.08, m) + 0.65 * _smoothstep(-0.15, -0.75, anom)
    w_tors = 2.60 * _smoothstep(0.45, 0.80, h_norm)
    w_alluvial = 1.65 * _smoothstep(0.48, 0.82, m) + 0.60 * _smoothstep(0.15, 0.75, anom)
    w_playa = 2.80 * (playa > 0.5).astype(np.float32) if playa is not None else np.zeros(n, dtype=np.float32)
    w_sum = w_grass + w_badlands + w_tors + w_alluvial + w_playa + 1e-6

    c_grass = (
        np.array([0.65, 0.46, 0.19], dtype=np.float32) * (1.0 - m[:, None])
        + np.array([0.81, 0.67, 0.31], dtype=np.float32) * m[:, None]
    )
    c_badlands = np.array([0.69, 0.43, 0.24], dtype=np.float32)[None, :]
    peak_t = _smoothstep(0.55, 0.90, h_norm)[:, None]
    c_tors = (
        np.array([0.33, 0.36, 0.42], dtype=np.float32) * (1.0 - peak_t)
        + np.array([0.77, 0.79, 0.84], dtype=np.float32) * peak_t
    )
    c_alluvial = np.array([0.42, 0.50, 0.30], dtype=np.float32)[None, :]
    c_playa = np.array([0.86, 0.82, 0.73], dtype=np.float32)[None, :]

    land_rgb = (
        w_grass[:, None] * c_grass
        + w_badlands[:, None] * c_badlands
        + w_tors[:, None] * c_tors
        + w_alluvial[:, None] * c_alluvial
        + w_playa[:, None] * c_playa
    ) / w_sum[:, None]

    # Subtle cold-coast fog tint where upwelling meets land
    if cold_coast is not None:
        cc = (cold_coast > 0.5).astype(np.float32)[:, None]
        fog = np.array([0.62, 0.67, 0.68], dtype=np.float32)
        land_rgb = land_rgb * (1.0 - 0.55 * cc) + fog * (0.55 * cc)

    frost = np.array([0.82, 0.85, 0.89], dtype=np.float32)
    land_rgb = land_rgb * (1.0 - 0.42 * cold[:, None]) + frost * (0.42 * cold[:, None])
    rgb[is_land] = land_rgb[is_land]
    return np.clip(rgb, 0.0, 1.0)


def render_biome_sheet(phys_dir: Path, hybrid_dir: Path, steppes_dir: Path, out_path: Path) -> dict:
    elev = _load(phys_dir, ["elev_km.f32"], required=True)
    conn_o = _load(phys_dir, ["connected_ocean.f32", "connected_ocean.u8"], required=True)
    is_ocean = conn_o > 0.5
    is_land = ~is_ocean
    n_cells = elev.size
    order = healpix_order_from_count(n_cells)

    t_phys = _load(phys_dir, ["biome_temp_eff_c.f32", "temp_mean_c.f32"], required=True)
    p_phys = _load(phys_dir, ["biome_precip_eff_m_yr.f32", "precip_annual_m_yr.f32"], required=True)
    t_hyb = _load(hybrid_dir, ["biome_temp_eff_c.f32", "temp_mean_c.f32"], required=True)
    p_hyb = _load(hybrid_dir, ["biome_precip_eff_m_yr.f32", "precip_annual_m_yr.f32"], required=True)
    t_stp = _load(steppes_dir, ["biome_temp_eff_c.f32", "temp_mean_c.f32"], required=True)
    p_stp = _load(steppes_dir, ["biome_precip_eff_m_yr.f32", "precip_annual_m_yr.f32"], required=True)
    anom = _load(steppes_dir, ["biome_rain_anomaly_log.f32", "rain_anomaly_log.f32"])
    cold_coast = _load(steppes_dir, ["cold_coast_flag.f32", "cold_coast_flag.u8", "biome_cold_coast.f32", "biome_cold_coast.u8"])
    playa = _load(steppes_dir, ["playa_flag.f32", "playa_flag.u8", "biome_playa.f32", "biome_playa.u8"])

    w, h = 960, 480
    eq_pix = make_equirect_lookup(w, h, order)
    extent = [-180.0, 180.0, -90.0, 90.0]
    lons_1d = np.linspace(-180.0, 180.0, w)
    lats_1d = np.linspace(90.0, -90.0, h)
    coast_g = is_land[eq_pix].astype(np.float32)

    img_phys = render_whittaker(elev, is_ocean, t_phys, p_phys)
    img_hyb = render_whittaker(elev, is_ocean, t_hyb, p_hyb)
    img_stp = render_steppes_facies(elev, is_ocean, t_stp, p_stp, anom, cold_coast, playa)

    fig, axes = plt.subplots(2, 2, figsize=(22.0, 12.2), dpi=100, facecolor="#0e1318")
    axes = axes.ravel()

    fig.suptitle(
        "PlanetClimate M4 Biome Cohesion & Micro-Facies — s804129517 f85",
        color="#f2f6fa", fontsize=19, fontweight="bold", y=0.972,
    )
    fig.text(
        0.5, 0.938,
        f"P_land mean: phys={float(p_phys[is_land].mean()):.3f} | "
        f"hybrid3={float(p_hyb[is_land].mean()):.3f} | "
        f"steppes={float(p_stp[is_land].mean()):.3f} m/yr | "
        f"cold_coast={int(np.sum(cold_coast > 0.5)) if cold_coast is not None else 0} cells | "
        f"playa={int(np.sum(playa > 0.5)) if playa is not None else 0} cells",
        color="#b8c7d9", fontsize=11.5, ha="center",
    )

    def style_ax(ax: plt.Axes, title: str) -> None:
        ax.set_facecolor("#151c24")
        ax.set_title(title, color="#f2f6fa", fontsize=13, fontweight="bold", pad=8)
        ax.set_xlim(-180, 180)
        ax.set_ylim(-90, 90)
        ax.set_xticks([-180, -120, -60, 0, 60, 120, 180])
        ax.set_yticks([-90, -60, -30, 0, 30, 60, 90])
        ax.tick_params(colors="#a7b7c8", labelsize=8.5)
        ax.grid(color="white", alpha=0.12, linewidth=0.5, linestyle="--")

    def add_coast(ax: plt.Axes, color: str = "#111111", lw: float = 0.7) -> None:
        ax.contour(lons_1d, lats_1d, coast_g, levels=[0.5], colors=color, linewidths=lw, alpha=0.85)

    axes[0].imshow(img_phys[eq_pix], extent=extent, origin="upper")
    add_coast(axes[0])
    style_ax(axes[0], "1. Physical Baseline (k=0, γ=1.0) — Whittaker Biomes")

    axes[1].imshow(img_hyb[eq_pix], extent=extent, origin="upper")
    add_coast(axes[1])
    style_ax(axes[1], "2. Hybrid 3-Biome World (k=3, γ=0.25) — Compressed Whittaker")

    axes[2].imshow(img_stp[eq_pix], extent=extent, origin="upper")
    add_coast(axes[2])
    style_ax(axes[2], "3. ES2 Steppes Cohesion (k=1, γ=0.15) — 5-Facies Soft RBF")

    # Panel 4: Uncompressed micro-facies residuals
    if anom is not None:
        am = np.where(is_land, anom, np.nan)[eq_pix]
        a_abs = max(0.5, float(np.nanpercentile(np.abs(anom[is_land]), 98.5)))
        cmap_a = plt.get_cmap("BrBG").copy()
        cmap_a.set_bad(color="#1a2430")
        im3 = axes[3].imshow(
            am, extent=extent, origin="upper", cmap=cmap_a,
            norm=TwoSlopeNorm(vmin=-a_abs, vcenter=0.0, vmax=a_abs),
        )
        cb = fig.colorbar(im3, ax=axes[3], fraction=0.036, pad=0.025, shrink=0.86)
        cb.set_label("log(P / G[P])", color="#d5e0eb", fontsize=9.5)
        cb.ax.yaxis.set_tick_params(color="#a7b7c8", labelsize=8.5)
        plt.setp(cb.ax.get_yticklabels(), color="#d5e0eb")
    add_coast(axes[3], color="#d0dae5", lw=0.65)
    # Overlay cold-coast fog & playa dots
    dirs_lon = None
    if (cold_coast is not None and np.any(cold_coast > 0.5)) or (playa is not None and np.any(playa > 0.5)):
        from render_climate_sheet import healpix_pix2vec
        dvec = healpix_pix2vec(order)
        clon = np.degrees(np.arctan2(dvec[:, 1].astype(np.float64), dvec[:, 0].astype(np.float64)))
        clat = np.degrees(np.arcsin(np.clip(dvec[:, 2].astype(np.float64), -1.0, 1.0)))
        if cold_coast is not None and np.any(cold_coast > 0.5):
            cm = cold_coast > 0.5
            axes[3].scatter(clon[cm], clat[cm], s=6, c="#38bdf8", marker="o", alpha=0.85, label="Cold-coast fog (w_E>0.5)")
        if playa is not None and np.any(playa > 0.5):
            pm = playa > 0.5
            axes[3].scatter(clon[pm], clat[pm], s=10, c="#facc15", marker="^", alpha=0.95, label="Playa basin (AI<0.2)")
        axes[3].legend(loc="lower left", fontsize=8.5, facecolor="#10161d", edgecolor="#3a4a5e", labelcolor="white")
    style_ax(axes[3], "4. Uncompressed Micro-Facies Residuals (kept at γ=0.15)")

    fig.subplots_adjust(left=0.04, right=0.96, top=0.89, bottom=0.05, wspace=0.14, hspace=0.20)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_path, dpi=100, facecolor=fig.get_facecolor())
    plt.close(fig)

    stats = {
        "output_png": str(out_path),
        "p_land_mean_phys": round(float(p_phys[is_land].mean()), 4),
        "p_land_mean_hybrid3": round(float(p_hyb[is_land].mean()), 4),
        "p_land_mean_steppes": round(float(p_stp[is_land].mean()), 4),
        "cold_coast_cells": int(np.sum(cold_coast > 0.5)) if cold_coast is not None else 0,
        "playa_cells": int(np.sum(playa > 0.5)) if playa is not None else 0,
    }
    return stats


def main() -> None:
    parser = argparse.ArgumentParser(description="Render M4 global biome cohesion comparison sheet.")
    parser.add_argument("phys_dir", type=Path, help="Physical baseline dir (gamma=1.0)")
    parser.add_argument("hybrid_dir", type=Path, help="Hybrid 3-biome dir (k=3, gamma=0.25)")
    parser.add_argument("steppes_dir", type=Path, help="ES2 Steppes dir (k=1, gamma=0.15)")
    parser.add_argument("--out", type=Path, default=Path("build/planetgen_captures/2026-12-22/climate_m4_biomes_sheet.png"))
    args = parser.parse_args()
    stats = render_biome_sheet(args.phys_dir, args.hybrid_dir, args.steppes_dir, args.out)
    print(json.dumps(stats, indent=2))


if __name__ == "__main__":
    main()
