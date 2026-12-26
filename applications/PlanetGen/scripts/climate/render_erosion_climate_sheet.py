#!/usr/bin/env python3
"""Render a 2x2 erosion-focused climate sheet (temperature, rain, snow, ice) from a climate.pclm run.

Also computes quantitative diagnostics for high plateaus (> 3 km) and polar land (|lat| > 60 deg).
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

from render_climate_sheet import (
    healpix_order_from_count,
    healpix_pix2vec,
    load_field,
    make_equirect_lookup,
)


def _temp_cmap() -> LinearSegmentedColormap:
    return LinearSegmentedColormap.from_list(
        "temp_div",
        [
            (0.00, "#102050"),
            (0.22, "#2b6cb0"),
            (0.42, "#90cdf4"),
            (0.50, "#f7fafc"),
            (0.62, "#f6e05e"),
            (0.80, "#dd6b20"),
            (1.00, "#742a2a"),
        ],
    )


def _rain_cmap() -> LinearSegmentedColormap:
    return LinearSegmentedColormap.from_list(
        "rain_seq",
        [
            (0.00, "#f5ecd7"),
            (0.15, "#d9d09c"),
            (0.35, "#74c476"),
            (0.60, "#238b45"),
            (0.82, "#0868ac"),
            (1.00, "#08306b"),
        ],
    )


def _snow_cmap() -> LinearSegmentedColormap:
    return LinearSegmentedColormap.from_list(
        "snow_seq",
        [
            (0.00, "#1e242b"),
            (0.15, "#3b4c63"),
            (0.40, "#6baed6"),
            (0.70, "#bdd7e7"),
            (1.00, "#ffffff"),
        ],
    )


def _ice_cmap() -> LinearSegmentedColormap:
    return LinearSegmentedColormap.from_list(
        "ice_seq",
        [
            (0.00, "#142230"),
            (0.20, "#274766"),
            (0.50, "#6baed6"),
            (0.80, "#c6dbef"),
            (1.00, "#ffffff"),
        ],
    )


def analyze_and_render(run_dir: Path, out_png: Path, title: str) -> dict:
    meta_path = run_dir / "climate_meta.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}

    temp_mean = load_field(run_dir, "temp_mean_c")
    elev_km = load_field(run_dir, "elev_km")
    ocean_f = load_field(run_dir, "connected_ocean")
    precip = load_field(run_dir, "precip_annual_m_yr")
    rain = load_field(run_dir, "rain_annual_m_yr")
    snow = load_field(run_dir, "snow_annual_m_yr")
    sea_ice = load_field(run_dir, "sea_ice_frac")
    wind_jan_v = load_field(run_dir, "wind_jan_north_ms", required=False)
    wind_jul_v = load_field(run_dir, "wind_jul_north_ms", required=False)
    temp_monthly = load_field(run_dir, "temp_monthly_c", required=False)

    n_cells = int(temp_mean.size)
    order = healpix_order_from_count(n_cells)
    dirs = healpix_pix2vec(order)
    cell_lat = np.degrees(np.arcsin(np.clip(dirs[:, 2].astype(np.float64), -1.0, 1.0)))
    abs_lat = np.abs(cell_lat)

    is_ocean = ocean_f > 0.5
    is_land = ~is_ocean

    # Land ice / perennial snow proxy: fraction of months with T_surf < 0 C on land,
    # combined with sea_ice_frac on ocean for the Ice panel.
    if temp_monthly is not None and temp_monthly.size == 12 * n_cells:
        t_mon = temp_monthly.reshape(12, n_cells)
        land_cold_months = np.mean(t_mon < 0.0, axis=0).astype(np.float32)
        land_summer_max = np.max(t_mon, axis=0)
        perennial_land_ice = is_land & (land_summer_max < 0.0)
    else:
        land_cold_months = (temp_mean < 0.0).astype(np.float32)
        perennial_land_ice = is_land & (temp_mean < -5.0)

    ice_display = np.where(is_ocean, sea_ice, land_cold_months)

    # Quantitative audit: global, land, high plateaus (> 3 km and > 4.5 km), polar land (|lat| > 60 deg).
    plateau_3 = is_land & (elev_km >= 3.0)
    plateau_45 = is_land & (elev_km >= 4.5)
    polar_land = is_land & (abs_lat >= 60.0)
    trop_ocean = is_ocean & (abs_lat <= 25.0)

    def _stats(mask: np.ndarray) -> dict:
        cnt = int(np.sum(mask))
        if cnt == 0:
            return {"count": 0}
        return {
            "count": cnt,
            "frac_land": float(cnt / max(int(np.sum(is_land)), 1)),
            "elev_mean_km": float(np.mean(elev_km[mask])),
            "elev_max_km": float(np.max(elev_km[mask])),
            "t_mean_c": float(np.mean(temp_mean[mask])),
            "t_min_c": float(np.min(temp_mean[mask])),
            "precip_mean_m_yr": float(np.mean(precip[mask])),
            "precip_p90_m_yr": float(np.percentile(precip[mask], 90)),
            "rain_mean_m_yr": float(np.mean(rain[mask])),
            "snow_mean_m_yr": float(np.mean(snow[mask])),
            "snow_p90_m_yr": float(np.percentile(snow[mask], 90)),
            "snow_max_m_yr": float(np.max(snow[mask])),
            "perennial_cold_frac": float(np.mean(perennial_land_ice[mask])),
        }

    jan_v_p5, jan_v_p95 = (float("nan"), float("nan"))
    if wind_jan_v is not None and np.any(trop_ocean):
        jan_v_p5, jan_v_p95 = [float(x) for x in np.percentile(wind_jan_v[trop_ocean], [5, 95])]

    summary = {
        "title": title,
        "order": order,
        "cell_count": n_cells,
        "land_frac": float(np.mean(is_land)),
        "t_mean_c": float(np.mean(temp_mean)),
        "t_ocean_c": float(np.mean(temp_mean[is_ocean])) if np.any(is_ocean) else float("nan"),
        "t_land_c": float(np.mean(temp_mean[is_land])) if np.any(is_land) else float("nan"),
        "t_min_c": float(np.min(temp_mean)),
        "t_max_c": float(np.max(temp_mean)),
        "bond_albedo": float(meta.get("bond_albedo", float("nan"))),
        "olr_mean_w_m2": float(meta.get("olr_mean_w_m2", float("nan"))),
        "lapse_rate_k_per_km": float(meta.get("lapse_rate_k_per_km", float("nan"))),
        "precip_mean_m_yr": float(np.mean(precip)),
        "precip_land_mean_m_yr": float(np.mean(precip[is_land])) if np.any(is_land) else float("nan"),
        "rain_land_mean_m_yr": float(np.mean(rain[is_land])) if np.any(is_land) else float("nan"),
        "snow_land_mean_m_yr": float(np.mean(snow[is_land])) if np.any(is_land) else float("nan"),
        "sea_ice_ocean_frac": float(np.mean(sea_ice[is_ocean])) if np.any(is_ocean) else float("nan"),
        "perennial_land_ice_frac": float(np.mean(perennial_land_ice[is_land])) if np.any(is_land) else float("nan"),
        "jan_trop_ocean_v_p5_p95_ms": [jan_v_p5, jan_v_p95],
        "plateau_gt_3km": _stats(plateau_3),
        "plateau_gt_4p5km": _stats(plateau_45),
        "polar_land_gt_60deg": _stats(polar_land),
    }

    # Equirectangular projection (1024x512 per panel -> crisp 2200x1250 2x2 sheet).
    w, h = 1024, 512
    lut = make_equirect_lookup(w, h, order)
    g_ocean = is_ocean[lut]
    g_elev = elev_km[lut]
    g_temp = temp_mean[lut]
    g_rain = rain[lut]
    g_snow = snow[lut]
    g_ice = ice_display[lut]

    fig, axes = plt.subplots(2, 2, figsize=(20, 11.2), dpi=110, facecolor="#0e1116")
    fig.subplots_adjust(left=0.04, right=0.96, top=0.88, bottom=0.05, wspace=0.14, hspace=0.22)

    extent = [-180.0, 180.0, -90.0, 90.0]

    def _decorate(ax, panel_title: str) -> None:
        ax.set_facecolor("#0e1116")
        ax.contour(g_ocean.astype(np.float32), levels=[0.5], colors="#111111", linewidths=0.7, extent=extent, origin="upper")
        if np.any(g_elev >= 3.0):
            ax.contour(g_elev, levels=[3.0], colors="#ff44aa", linewidths=0.55, linestyles="--", extent=extent, origin="upper")
        ax.set_title(panel_title, color="#e6edf3", fontsize=12, fontweight="bold", pad=6)
        ax.set_xticks([-120, -60, 0, 60, 120])
        ax.set_yticks([-60, -30, 0, 30, 60])
        ax.tick_params(colors="#9aa4b2", labelsize=8)
        for spine in ax.spines.values():
            spine.set_color("#2d333b")

    # 1. Surface Temperature (C)
    ax0 = axes[0, 0]
    im0 = ax0.imshow(
        g_temp,
        extent=extent,
        origin="upper",
        cmap=_temp_cmap(),
        norm=TwoSlopeNorm(vmin=-40.0, vcenter=0.0, vmax=35.0),
        interpolation="nearest",
    )
    _decorate(ax0, f"Surface Temperature (mean {summary['t_mean_c']:.1f} C, land {summary['t_land_c']:.1f} C)")
    cb0 = fig.colorbar(im0, ax=ax0, fraction=0.025, pad=0.02)
    cb0.set_label("C", color="#cbd5e1", fontsize=9)
    cb0.ax.tick_params(colors="#9aa4b2", labelsize=8)

    # 2. Annual Rain (m/yr)
    ax1 = axes[0, 1]
    im1 = ax1.imshow(
        np.clip(g_rain, 0.0, 4.0),
        extent=extent,
        origin="upper",
        cmap=_rain_cmap(),
        norm=PowerNorm(gamma=0.6, vmin=0.0, vmax=4.0),
        interpolation="nearest",
    )
    _decorate(ax1, f"Annual Rain (land mean {summary['rain_land_mean_m_yr']:.2f} m/yr)")
    cb1 = fig.colorbar(im1, ax=ax1, fraction=0.025, pad=0.02)
    cb1.set_label("m/yr", color="#cbd5e1", fontsize=9)
    cb1.ax.tick_params(colors="#9aa4b2", labelsize=8)

    # 3. Annual Snowfall (m/yr water equiv)
    ax2 = axes[1, 0]
    im2 = ax2.imshow(
        np.clip(g_snow, 0.0, 1.5),
        extent=extent,
        origin="upper",
        cmap=_snow_cmap(),
        norm=PowerNorm(gamma=0.55, vmin=0.0, vmax=1.5),
        interpolation="nearest",
    )
    _decorate(ax2, f"Annual Snowfall SWE (land mean {summary['snow_land_mean_m_yr']:.2f} m/yr; magenta = >3 km)")
    cb2 = fig.colorbar(im2, ax=ax2, fraction=0.025, pad=0.02)
    cb2.set_label("m/yr SWE", color="#cbd5e1", fontsize=9)
    cb2.ax.tick_params(colors="#9aa4b2", labelsize=8)

    # 4. Sea Ice & Land Cold-Season Ice Fraction
    ax3 = axes[1, 1]
    im3 = ax3.imshow(
        np.clip(g_ice, 0.0, 1.0),
        extent=extent,
        origin="upper",
        cmap=_ice_cmap(),
        vmin=0.0,
        vmax=1.0,
        interpolation="nearest",
    )
    _decorate(
        ax3,
        f"Ice Fraction (ocean sea ice {100.0 * summary['sea_ice_ocean_frac']:.1f}%, "
        f"perennial cold land {100.0 * summary['perennial_land_ice_frac']:.1f}%)",
    )
    cb3 = fig.colorbar(im3, ax=ax3, fraction=0.025, pad=0.02)
    cb3.set_label("frac/yr", color="#cbd5e1", fontsize=9)
    cb3.ax.tick_params(colors="#9aa4b2", labelsize=8)

    p3 = summary["plateau_gt_3km"]
    pol = summary["polar_land_gt_60deg"]
    p3_txt = (
        f">3km plateau ({p3['count']} cells): T={p3['t_mean_c']:.1f}C, "
        f"P={p3['precip_mean_m_yr']:.2f}, snow={p3['snow_mean_m_yr']:.2f} (p90 {p3['snow_p90_m_yr']:.2f}) m/yr"
        if p3["count"] > 0
        else ">3km plateau: none"
    )
    pol_txt = (
        f"|lat|>60 land ({pol['count']} cells): T={pol['t_mean_c']:.1f}C, "
        f"P={pol['precip_mean_m_yr']:.2f}, snow={pol['snow_mean_m_yr']:.2f} m/yr, "
        f"perennial={100.0 * pol['perennial_cold_frac']:.0f}%"
        if pol["count"] > 0
        else "|lat|>60 land: none"
    )

    fig.suptitle(
        f"{title} (o{order}, land {100.0 * summary['land_frac']:.1f}%, "
        f"Bond {summary['bond_albedo']:.3f}, OLR {summary['olr_mean_w_m2']:.1f} W/m2, "
        f"P_glob {summary['precip_mean_m_yr']:.2f} / P_land {summary['precip_land_mean_m_yr']:.2f} m/yr)\n"
        f"{p3_txt}   |   {pol_txt}",
        color="#f1f5f9",
        fontsize=12.5,
        fontweight="bold",
        y=0.96,
    )

    out_png.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_png, dpi=110, facecolor=fig.get_facecolor())
    plt.close(fig)
    return summary


def main() -> None:
    parser = argparse.ArgumentParser(description="Render 2x2 temperature/rain/snow/ice sheet from climate.pclm.")
    parser.add_argument("run_dir", type=Path, help="Climate output directory containing climate.pclm")
    parser.add_argument("--out", type=Path, default=None, help="Output PNG path")
    parser.add_argument("--title", type=str, default=None, help="Sheet title")
    parser.add_argument("--json-out", type=Path, default=None, help="Optional JSON audit output path")
    args = parser.parse_args()

    out_png = args.out if args.out is not None else (args.run_dir / "climate_erosion_sheet.png")
    title = args.title if args.title is not None else args.run_dir.name
    summary = analyze_and_render(args.run_dir, out_png, title)
    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
