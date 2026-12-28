"""E0 cascade step: make a finer patch from a window of an eroded coarse result (erosion plan, section 3, item 3).

The cascade's question: does a finer level add hillslopes and small valleys while it keeps the coarse river network?
This script makes the finer level's input. e0_reference.py then erodes it as any other patch, and e0_metrics.py
compares it.

- Window: a square of the coarse result, given by its centre (as a fraction of the kept area, x east, y south) and its
  width in coarse pixels. A margin, as in e0_patch.py, is added around it.
- Start height: the coarse eroded height, upsampled by --factor with a cubic B-spline (C2, so no kinks become
  valleys), plus a small noise of a few fine pixels that only breaks the symmetry of flat areas.
- Uplift and erodibility: the coarse patch's fields, upsampled linearly.
- Ocean: the coarse patch's ocean mask, upsampled. Land stays above 0 m.
- Strata frame: u_origin_m (the window centre in the coarse patch's frame) and uplifted_m (the coarse uplift so
  far, upsampled), so that e0_reference.py --strata finds the same layers at the same rock.
- Inflow: the coarse drainage area that crosses into the window (inflow_m2), so the coarse rivers keep their
  discharge on the fine level. Needs a coarse result with area_full_m2.npy (written since 2026-12-14).

Usage:
  python e0_refine.py --result <coarse result dir> --center <x,y> --window-px <coarse px> --factor <int>
                      --margin <fraction> --noise-m <m> --seed <int> --out <file.npz>
"""

from __future__ import annotations

import argparse
import json
import os

import numpy as np
from scipy import ndimage

NOISE_PX = 1.5


def window_inflow(height, area, row0, col0, size, factor):
    """The coarse drainage area that enters the window, per fine pixel (m^2). Each coarse pixel on the ring just
    outside the window whose steepest-descent neighbour (D8, on the eroded coarse height) is inside gives its area
    to the fine pixel at that neighbour, kept on the second fine ring from the edge."""
    inflow = np.zeros((size * factor, size * factor))
    fine = size * factor

    for row in range(row0 - 1, row0 + size + 1):
        for col in range(col0 - 1, col0 + size + 1):
            outside_ring = row in (row0 - 1, row0 + size) or col in (col0 - 1, col0 + size)
            in_array = 1 <= row < height.shape[0] - 1 and 1 <= col < height.shape[1] - 1

            if not (outside_ring and in_array):
                continue

            drops = [((height[row, col] - height[row + dr, col + dc]) / np.hypot(dr, dc), dr, dc)
                     for dr in (-1, 0, 1) for dc in (-1, 0, 1) if (dr, dc) != (0, 0)]
            drop, dr, dc = max(drops)
            to_row = row + dr - row0
            to_col = col + dc - col0

            if drop <= 0.0 or not (0 <= to_row < size and 0 <= to_col < size):
                continue

            fine_row = min(max(int(to_row * factor + factor // 2), 1), fine - 2)
            fine_col = min(max(int(to_col * factor + factor // 2), 1), fine - 2)
            inflow[fine_row, fine_col] += area[row, col]

    return inflow


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--result", required=True)
    parser.add_argument("--center", required=True, help="x,y in 0..1 of the coarse kept area (x east, y south)")
    parser.add_argument("--window-px", type=int, required=True, help="width of the kept window in coarse pixels")
    parser.add_argument("--factor", type=int, required=True)
    parser.add_argument("--margin", type=float, required=True)
    parser.add_argument("--noise-m", type=float, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    run = json.load(open(os.path.join(args.result, "run.json")))
    coarse = np.load(run["patch"])
    height = np.load(os.path.join(args.result, "height_full_m.npy")).astype(np.float64)
    coarse_margin = int(coarse["margin_px"]) if "margin_px" in coarse else 0
    kept = height.shape[0] - 2 * coarse_margin
    cx, cy = (float(v) for v in args.center.split(","))
    margin_coarse = int(np.ceil(args.margin * args.window_px))
    full_coarse = args.window_px + 2 * margin_coarse
    row0 = coarse_margin + int(round(cy * kept)) - full_coarse // 2
    col0 = coarse_margin + int(round(cx * kept)) - full_coarse // 2

    if row0 < 0 or col0 < 0 or row0 + full_coarse > height.shape[0] or col0 + full_coarse > height.shape[1]:
        raise SystemExit("the window and its margin must lie inside the coarse patch")

    rows = slice(row0, row0 + full_coarse)
    cols = slice(col0, col0 + full_coarse)

    def upsample(values, spline_order):
        return ndimage.zoom(values[rows, cols].astype(np.float64), args.factor, order=spline_order, mode="nearest")

    rng = np.random.default_rng(args.seed)
    start = upsample(height, 3)
    noise = ndimage.gaussian_filter(rng.standard_normal(start.shape), NOISE_PX)
    noise *= args.noise_m / max(noise.std(), 1e-12)
    # Smooth signed-distance upsample of the coarse ocean mask so coastlines stay C2 instead of stair-stepping
    coarse_ocean = coarse["ocean"].astype(bool)
    signed_dist = ndimage.distance_transform_edt(~coarse_ocean) - ndimage.distance_transform_edt(coarse_ocean)
    ocean = upsample(signed_dist, 3) <= 0.0
    start = np.where(ocean, start, np.maximum(start + noise, 0.5))
    dx = float(coarse["dx_m"]) / args.factor

    # the strata frame: the window centre in the coarse patch's frame (e0_reference.py), and the uplift so far
    coarse_dx = float(coarse["dx_m"])
    coarse_origin = coarse["u_origin_m"].astype(np.float64) if "u_origin_m" in coarse else np.zeros(2)
    centre_row = row0 + 0.5 * (full_coarse - 1)
    centre_col = col0 + 0.5 * (full_coarse - 1)
    u_origin = np.array([(centre_col - 0.5 * (height.shape[1] - 1)) * coarse_dx + coarse_origin[0],
                         (0.5 * (height.shape[0] - 1) - centre_row) * coarse_dx + coarse_origin[1]])
    uplifted_path = os.path.join(args.result, "uplifted_full_m.npy")
    uplifted = upsample(np.load(uplifted_path), 1) if os.path.exists(uplifted_path) else np.zeros_like(start)

    area_path = os.path.join(args.result, "area_full_m2.npy")
    inflow = window_inflow(height, np.load(area_path).astype(np.float64), row0, col0, full_coarse, args.factor) \
        if os.path.exists(area_path) else np.zeros_like(start)

    patch = {
        "u_origin_m": u_origin,
        "inflow_m2": inflow.astype(np.float32),
        "uplifted_m": uplifted.astype(np.float32),
        "start_m": start.astype(np.float32),
        "uplift_mm_yr": np.where(ocean, 0.0, upsample(coarse["uplift_mm_yr"], 1)).astype(np.float32),
        "k_mult": upsample(coarse["k_mult"], 1).astype(np.float32),
        "ocean": ocean.astype(np.uint8),
        "lat_deg": upsample(coarse["lat_deg"], 1).astype(np.float32),
        "lon_deg": upsample(coarse["lon_deg"], 1).astype(np.float32),
        "dx_m": np.float64(dx),
        "t_my": coarse["t_my"],
        "margin_px": np.int64(margin_coarse * args.factor),
        "source": np.array(json.dumps({"refined_from": os.path.abspath(args.result), "center": [cx, cy],
                                        "window_px": args.window_px, "factor": args.factor, "margin": args.margin})),
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    np.savez_compressed(args.out, **patch)
    print(f"{start.shape[0]}^2 at {dx:.0f} m/px (window {args.window_px * args.factor} px + "
          f"{margin_coarse * args.factor} px margin), land {100.0 * (1.0 - ocean.mean()):.1f}% -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
