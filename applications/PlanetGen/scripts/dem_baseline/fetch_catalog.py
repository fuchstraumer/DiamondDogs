"""Fetch and verify the full PlanetGen real-Earth DEM baseline catalog.

Reads regions.json, reuses cached Copernicus GLO-90 tiles and any already-fetched
region folders, fetches missing regions via fetch_dem.fetch_region, verifies all
level_{0,1,2}/height_m.npy arrays, and renders L1 and L2 contact sheets.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import sys
from typing import Any, Dict, List, Tuple

import numpy as np
from PIL import Image

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import fetch_dem
import tint_dem

EXPECTED_SHAPES = {
    0: (128, 128),
    1: (512, 512),
    2: (512, 512),
}


def verify_region(region_dir: str) -> Tuple[bool, str, Dict[str, Any]]:
    """Verify level_{0,1,2}/height_m.npy exist, are finite, have expected shapes, and have relief."""
    stats: Dict[str, Any] = {}
    for lvl, expected_shape in EXPECTED_SHAPES.items():
        npy_path = os.path.join(region_dir, f"level_{lvl}", "height_m.npy")
        if not os.path.exists(npy_path) or os.path.getsize(npy_path) == 0:
            return False, f"missing or empty level_{lvl}/height_m.npy", stats
        arr = np.load(npy_path)
        if arr.shape != expected_shape:
            return False, f"level_{lvl} shape {arr.shape} != {expected_shape}", stats
        if not np.all(np.isfinite(arr)):
            return False, f"level_{lvl} contains non-finite values", stats
        min_m = float(np.min(arr))
        max_m = float(np.max(arr))
        mean_m = float(np.mean(arr))
        relief_m = max_m - min_m
        zero_frac = float(np.mean(np.abs(arr) <= 0.01))
        stats[f"level_{lvl}"] = {
            "min_m": min_m,
            "max_m": max_m,
            "mean_m": mean_m,
            "relief_m": relief_m,
            "zero_frac": zero_frac,
        }
    l1_relief = stats["level_1"]["relief_m"]
    if l1_relief < 10.0:
        return False, f"level_1 relief too small ({l1_relief:.1f} m)", stats
    return True, "ok", stats


def copy_region_dir(src: str, dst: str) -> None:
    if os.path.exists(dst):
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def build_grid_sheet(
    regions: List[Dict[str, Any]],
    out_dir: str,
    level: int,
    out_path: str,
    cols: int = 6,
    tile_size: int = 384,
) -> None:
    n = len(regions)
    rows = math.ceil(n / cols)
    sheet = Image.new("RGB", (cols * tile_size, rows * tile_size), (16, 16, 16))
    dx_m = tint_dem.LEVEL_DX.get(level, 250.0)

    for idx, reg in enumerate(regions):
        name = reg["name"]
        npy_path = os.path.join(out_dir, name, f"level_{level}", "height_m.npy")
        if not os.path.exists(npy_path):
            continue
        h = np.load(npy_path)
        extent_km = h.shape[0] * dx_m / 1000.0
        relief_m = float(np.max(h) - np.min(h))
        g_tag = "G" if reg.get("glaciated") else "N"
        label = f"{name} [{g_tag}] L{level} ({relief_m:.0f}m)"
        tile = tint_dem.render_tile(h, dx_m, out_size=tile_size, label=label)
        r = idx // cols
        c = idx % cols
        sheet.paste(tile, (c * tile_size, r * tile_size))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    sheet.save(out_path)
    print(f"Saved grid contact sheet -> {out_path} ({sheet.size[0]}x{sheet.size[1]}, {cols}x{rows})")


def main() -> int:
    repo_root = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "..", "..", ".."))
    default_regions = os.path.join(SCRIPT_DIR, "regions.json")
    default_out = os.path.join(repo_root, "build", "planetgen_captures", "2026-12-20", "dem_baselines")
    default_cache = os.path.join(repo_root, "build", "planetgen_captures", "2026-12-19", "dem_baselines", "_tiles", "glo90")
    default_reuse = os.path.join(repo_root, "build", "planetgen_captures", "2026-12-19", "dem_baselines")

    parser = argparse.ArgumentParser(description="Fetch the full DEM baseline catalog from regions.json.")
    parser.add_argument("--regions", default=default_regions, help="Path to regions.json.")
    parser.add_argument("--out-dir", default=default_out, help="Output base directory.")
    parser.add_argument("--cache-dir", default=default_cache, help="Shared GeoTIFF tile cache directory.")
    parser.add_argument("--reuse-dir", default=default_reuse, help="Existing baseline directory to copy from.")
    parser.add_argument("--dataset", default=None, help="Override dataset from regions.json (glo90/glo30).")
    parser.add_argument("--only", nargs="*", default=None, help="Optional subset of region names to process.")
    parser.add_argument("--no-sheets", action="store_true", help="Skip rendering contact sheets.")
    parser.add_argument("--tile-size", type=int, default=384, help="Tile size in pixels for contact sheets.")
    args = parser.parse_args()

    with open(args.regions, "r", encoding="utf-8") as f:
        catalog = json.load(f)

    dataset = args.dataset or catalog.get("dataset", "glo90")
    regions: List[Dict[str, Any]] = catalog["regions"]
    if args.only:
        wanted = set(args.only)
        regions = [r for r in regions if r["name"] in wanted]

    os.makedirs(args.out_dir, exist_ok=True)
    os.makedirs(args.cache_dir, exist_ok=True)

    results: List[Dict[str, Any]] = []
    failed: List[str] = []

    for i, reg in enumerate(regions, 1):
        name = reg["name"]
        lat = float(reg["lat"])
        lon = float(reg["lon"])
        dst_dir = os.path.join(args.out_dir, name)
        reuse_src = os.path.join(args.reuse_dir, name) if args.reuse_dir else ""
        action = "fetched"

        print(f"\n[{i}/{len(regions)}] === {name} ({lat:.3f}, {lon:.3f}) ===")
        ok, msg, stats = verify_region(dst_dir) if os.path.isdir(dst_dir) else (False, "not present", {})
        if ok:
            # Verify coordinates still match regions.json if meta.json exists.
            meta_path = os.path.join(dst_dir, "meta.json")
            coords_match = True
            if os.path.exists(meta_path):
                with open(meta_path, "r", encoding="utf-8") as f:
                    meta = json.load(f)
                if abs(meta.get("center_lat", 999) - lat) > 1e-4 or abs(meta.get("center_lon", 999) - lon) > 1e-4:
                    coords_match = False
                    print(f"  Coordinates changed in regions.json; re-fetching {name}.")
            if coords_match:
                print(f"  Already present and valid in {dst_dir}; skipping.")
                action = "cached"
                ok = True
            else:
                ok = False

        if not ok and reuse_src and os.path.isdir(reuse_src):
            src_ok, src_msg, _ = verify_region(reuse_src)
            if src_ok:
                meta_path = os.path.join(reuse_src, "meta.json")
                coords_match = True
                if os.path.exists(meta_path):
                    with open(meta_path, "r", encoding="utf-8") as f:
                        meta = json.load(f)
                    if abs(meta.get("center_lat", 999) - lat) > 1e-4 or abs(meta.get("center_lon", 999) - lon) > 1e-4:
                        coords_match = False
                if coords_match:
                    print(f"  Copying from {reuse_src} -> {dst_dir}")
                    copy_region_dir(reuse_src, dst_dir)
                    ok, msg, stats = verify_region(dst_dir)
                    action = "copied"

        if not ok:
            try:
                fetch_dem.fetch_region(
                    name=name,
                    center_lat=lat,
                    center_lon=lon,
                    out_dir=args.out_dir,
                    dataset=dataset,
                    cache_dir=args.cache_dir,
                )
                ok, msg, stats = verify_region(dst_dir)
                action = "fetched"
            except Exception as exc:
                ok = False
                msg = f"exception: {exc}"

        if not ok:
            print(f"  FAILED: {name} ({msg})")
            failed.append(f"{name}: {msg}")
            continue

        l1 = stats["level_1"]
        l2 = stats["level_2"]
        warn = " [HIGH ZERO/OCEAN]" if l1["zero_frac"] > 0.35 else ""
        print(f"  OK ({action}): L1 [{l1['min_m']:.1f}, {l1['max_m']:.1f}] m, "
              f"relief {l1['relief_m']:.1f} m, zero_frac {l1['zero_frac']:.3f}, "
              f"L2 relief {l2['relief_m']:.1f} m{warn}")
        results.append({
            "name": name,
            "category": reg.get("category", ""),
            "glaciated": reg.get("glaciated", False),
            "lat": lat,
            "lon": lon,
            "action": action,
            "l1": l1,
            "l2": l2,
        })

    print("\n=== Catalog Summary ===")
    print(f"| Region | Category | G | Lat | Lon | L1 Min (m) | L1 Max (m) | L1 Relief (m) | Zero Frac | L2 Relief (m) | Source |")
    print(f"| --- | --- | :-: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |")
    for r in results:
        l1 = r["l1"]
        l2 = r["l2"]
        print(
            f"| {r['name']} | {r['category']} | {'Y' if r['glaciated'] else 'N'} | "
            f"{r['lat']:.2f} | {r['lon']:.2f} | {l1['min_m']:.1f} | {l1['max_m']:.1f} | "
            f"{l1['relief_m']:.1f} | {l1['zero_frac']:.3f} | {l2['relief_m']:.1f} | {r['action']} |"
        )

    if not args.no_sheets and len(results) > 0:
        all_regions = [r for r in catalog["regions"] if os.path.isdir(os.path.join(args.out_dir, r["name"]))]
        sheet_l1 = os.path.join(args.out_dir, "dem_catalog_l1_sheet.png")
        sheet_l2 = os.path.join(args.out_dir, "dem_catalog_l2_sheet.png")
        build_grid_sheet(all_regions, args.out_dir, level=1, out_path=sheet_l1, cols=6, tile_size=args.tile_size)
        build_grid_sheet(all_regions, args.out_dir, level=2, out_path=sheet_l2, cols=6, tile_size=args.tile_size)

    if failed:
        print(f"\nFAILURES ({len(failed)}):")
        for f in failed:
            print(f"  - {f}")
        return 1

    print(f"\nAll {len(results)} region(s) verified successfully.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
