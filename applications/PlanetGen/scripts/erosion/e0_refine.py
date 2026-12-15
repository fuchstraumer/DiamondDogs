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
    # the ocean comes from the coarse patch's mask, not from the height: a valley floor near 0 m stays land
    ocean = upsample(coarse["ocean"], 1) > 0.5
    start = np.where(ocean, start, np.maximum(start + noise, 0.5))
    dx = float(coarse["dx_m"]) / args.factor
    patch = {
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
