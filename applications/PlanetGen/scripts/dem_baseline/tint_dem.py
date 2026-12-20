"""Render hypsometric-tinted DEM PNGs with soft slope shading.

Uses the exact colormap stops, 1..99.5 percentile stretch, and soft slope
shading formula from Opus's tint.py:
  stops: [(0,'#0b1f6e'),(0.18,'#1f5fa8'),(0.32,'#1e8a3a'),(0.5,'#7cc23a'),
          (0.62,'#f2e21a'),(0.75,'#e8b030'),(0.88,'#c08060'),(1,'#d8d0d0')]
  s = clip(1 - 0.35 * |grad|, 0.55, 1)
"""

from __future__ import annotations

import argparse
import os
from typing import List, Tuple

import numpy as np
from matplotlib.colors import LinearSegmentedColormap
from PIL import Image, ImageDraw

TINT_STOPS = [
    (0.00, "#0b1f6e"),
    (0.18, "#1f5fa8"),
    (0.32, "#1e8a3a"),
    (0.50, "#7cc23a"),
    (0.62, "#f2e21a"),
    (0.75, "#e8b030"),
    (0.88, "#c08060"),
    (1.00, "#d8d0d0"),
]

TINT_CMAP = LinearSegmentedColormap.from_list("planetgen_tint", TINT_STOPS)

LEVEL_DX = {0: 1000.0, 1: 250.0, 2: 125.0}


def render_tile(
    h: np.ndarray,
    dx_m: float,
    out_size: int = 512,
    label: str | None = None,
    pct_low: float = 1.0,
    pct_high: float = 99.5,
) -> Image.Image:
    h_f = h.astype(np.float64)
    lo, hi = np.percentile(h_f, [pct_low, pct_high])
    span = max(hi - lo, 1e-6)
    t = np.clip((h_f - lo) / span, 0.0, 1.0)
    gy, gx = np.gradient(h_f, dx_m)
    s = np.clip(1.0 - 0.35 * np.hypot(gx, gy), 0.55, 1.0)
    rgb = (TINT_CMAP(t)[..., :3] * s[..., None] * 255.0).astype(np.uint8)
    im = Image.fromarray(rgb)
    if im.size != (out_size, out_size):
        im = im.resize((out_size, out_size), Image.BILINEAR)
    if label:
        draw = ImageDraw.Draw(im)
        # Subtle dark backing box for readability on bright snow/yellow peaks.
        bbox = draw.textbbox((6, 6), label)
        pad = 3
        draw.rectangle([bbox[0] - pad, bbox[1] - pad, bbox[2] + pad, bbox[3] + pad], fill=(0, 0, 0))
        draw.text((6, 6), label, fill=(255, 255, 255))
    return im


def build_contact_sheet(
    region_dirs: List[str],
    out_path: str,
    levels: List[int] = [0, 1, 2],
    tile_size: int = 512,
) -> None:
    rows = len(region_dirs)
    cols = len(levels)
    sheet = Image.new("RGB", (cols * tile_size, rows * tile_size), (16, 16, 16))
    for r_idx, r_dir in enumerate(region_dirs):
        r_name = os.path.basename(os.path.normpath(r_dir))
        for c_idx, lvl in enumerate(levels):
            npy_path = os.path.join(r_dir, f"level_{lvl}", "height_m.npy")
            if not os.path.exists(npy_path):
                continue
            h = np.load(npy_path)
            dx_m = LEVEL_DX.get(lvl, 250.0)
            extent_km = h.shape[0] * dx_m / 1000.0
            relief_m = float(np.max(h) - np.min(h))
            label = f"{r_name} L{lvl} {extent_km:.0f} km (relief {relief_m:.0f} m)"
            tile = render_tile(h, dx_m, out_size=tile_size, label=label)
            sheet.paste(tile, (c_idx * tile_size, r_idx * tile_size))
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    sheet.save(out_path)
    print(f"Saved contact sheet -> {out_path} ({sheet.size[0]}x{sheet.size[1]})")


def main() -> int:
    parser = argparse.ArgumentParser(description="Render hypsometric-tinted DEM PNGs and contact sheets.")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_single = sub.add_parser("tile", help="Render a single height_m.npy to PNG.")
    p_single.add_argument("--input", required=True, help="Input height_m.npy file.")
    p_single.add_argument("--dx", type=float, required=True, help="Cell spacing in meters.")
    p_single.add_argument("--out", required=True, help="Output PNG path.")
    p_single.add_argument("--size", type=int, default=512, help="Output image width/height in pixels.")
    p_single.add_argument("--label", default=None, help="Optional overlay label.")

    p_sheet = sub.add_parser("sheet", help="Render a contact sheet of regions x levels.")
    p_sheet.add_argument("--out", required=True, help="Output contact sheet PNG path.")
    p_sheet.add_argument("--tile-size", type=int, default=512, help="Tile width/height in pixels.")
    p_sheet.add_argument("--levels", type=int, nargs="+", default=[0, 1, 2], help="Levels to include as columns.")
    p_sheet.add_argument("regions", nargs="+", help="Region directories containing level_{0,1,2}/height_m.npy.")

    args = parser.parse_args()
    if args.cmd == "tile":
        h = np.load(args.input)
        im = render_tile(h, args.dx, out_size=args.size, label=args.label)
        os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
        im.save(args.out)
        print(f"Saved tile -> {args.out}")
    elif args.cmd == "sheet":
        build_contact_sheet(args.regions, args.out, levels=args.levels, tile_size=args.tile_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
