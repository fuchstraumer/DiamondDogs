"""Picks the erosion ROI for the fine levels: the window whose 64 x 64 core is mostly land and has the strongest fold band.

The cascade (ErosionCascade.cpp, UpsampleCascadeLevel) centres the level 1 window on the ROI, and level 2 takes the
centre 64 coarse pixels of that window. Level 1 spans 128 patch pixels, so the centre must stay 2 + 64 px from every
edge of the patch, the clamp that UpsampleCascadeLevel applies.

Usage:
  py -3.13 pick_roi.py --patch <patch_l1.npz> --out <roi.json>
"""

from __future__ import annotations

import argparse
import json
import os

import numpy as np

from amp_check import band_strength_from_patch

CORE_PX = 64
EDGE_PX = 2 + 64
MIN_LAND_FRAC = 0.6


def box_sums(values: np.ndarray, half: int) -> np.ndarray:
    padded = np.pad(values.astype(np.float64), ((1, 0), (1, 0)))
    table = padded.cumsum(axis=0).cumsum(axis=1)
    size = 2 * half
    return table[size:, size:] - table[:-size, size:] - table[size:, :-size] + table[:-size, :-size]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    patch = np.load(args.patch)
    land = ~patch["ocean"].astype(bool)
    band = band_strength_from_patch(patch)
    height, width = land.shape
    half = CORE_PX // 2

    land_frac = box_sums(land, half) / float(CORE_PX * CORE_PX)
    band_mean = box_sums(band, half) / float(CORE_PX * CORE_PX)
    centres_y = np.arange(EDGE_PX, height - EDGE_PX + 1)
    centres_x = np.arange(EDGE_PX, width - EDGE_PX + 1)

    # Box sums are indexed by the top-left corner, so the centre of box (r0, c0) is (r0 + half, c0 + half).
    top_left_r = centres_y - half
    top_left_c = centres_x - half
    land_window = land_frac[np.ix_(top_left_r, top_left_c)]
    band_window = band_mean[np.ix_(top_left_r, top_left_c)]
    score = np.where(land_window >= MIN_LAND_FRAC, band_window, -np.inf)

    if not np.isfinite(score).any():
        raise SystemExit(f"no centre has at least {MIN_LAND_FRAC:.0%} land in its {CORE_PX} px core")

    best_r, best_c = np.unravel_index(int(np.argmax(score)), score.shape)
    cy = int(centres_y[best_r])
    cx = int(centres_x[best_c])
    result = {
        "roi_x": cx / width,
        "roi_y": cy / height,
        "centre_px": [cx, cy],
        "land_frac": float(land_window[best_r, best_c]),
        "mean_band_strength": float(band_window[best_r, best_c]),
        "patch": os.path.abspath(args.patch),
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=2)

    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
