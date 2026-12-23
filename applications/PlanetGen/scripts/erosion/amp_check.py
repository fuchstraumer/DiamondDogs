"""Amplification check: numbers that compare one erosion run with the baseline run (amplification briefs, P1).

It reads level 0 of an erosion run and the L1 patch that fed it. The masks come from the patch, so that every run
is measured over the same belt and plains. The metrics come from level 0 (height_m.npy). Both arrays include the
patch margin, so the margin is cropped from each side first. It writes a JSON file of numbers and a hillshade PNG
with the belt outlined in red and the plains outlined in blue.

Usage:
  py -3.13 amp_check.py --run <erosion out dir> --patch <patch_l1.npz> --out <amp_check.json>
"""

from __future__ import annotations

import argparse
import json
import math
import os

import numpy as np
from PIL import Image
from scipy import ndimage

from l1_amplify import FOLD_SUSCEPTIBILITY, hillshade, smoothstep

BELT_BAND = 0.3
PLAINS_WINDOW_KM = 20.0
PLAINS_ROUGH_LIMIT_M = 150.0
ROUGH_WINDOW_KM = 10.0
PEAK_WINDOW_KM = 5.0
PEAK_RELIEF_M = 300.0
STRIKE_SMOOTH_KM = 5.0
BENCH_TOP_M = 80.0
BENCH_SLOPE_DEG = 0.5
PERCENTILES = (10, 50, 90, 99)


def crop_margin(array, margin_px):
    return array[margin_px:-margin_px, margin_px:-margin_px] if margin_px > 0 else array


def band_strength_from_patch(patch):
    if "band_strength" in patch:
        return patch["band_strength"].astype(np.float64)

    dip_rad = np.arccos(np.clip(patch["fold_shortening"].astype(np.float64), 0.05, 1.0))
    coherence = patch["fold_coherence"].astype(np.float64) if "fold_coherence" in patch else np.ones_like(dip_rad)
    fold_strength = smoothstep(0.15, 1.15, dip_rad) * smoothstep(0.05, 0.25, coherence)

    if "rock_family" in patch and "rock_families" in patch:
        fams = json.loads(str(patch["rock_families"]))
        susc_vec = np.array([FOLD_SUSCEPTIBILITY.get(f, 0.5) for f in fams], dtype=np.float64)
        susceptibility = np.clip(patch["rock_family"].astype(np.float64) @ susc_vec, 0.05, 1.0)
    else:
        susceptibility = np.ones_like(fold_strength)

    return fold_strength * susceptibility


def window_std(values, size_px):
    mean = ndimage.uniform_filter(values, size_px, mode="nearest")
    mean_sq = ndimage.uniform_filter(values * values, size_px, mode="nearest")
    return np.sqrt(np.clip(mean_sq - mean * mean, 0.0, None))


def slope_deg(height, dx_m):
    d_row, d_col = np.gradient(height, dx_m)
    return np.degrees(np.arctan(np.hypot(d_row, d_col)))


def ridge_angle_deg(height, dx_m, strike_e, strike_n, belt):
    """Median absolute angle, in degrees, between the ridge direction and the fold strike over the belt.

    The ridge direction is the eigenvector of the smaller eigenvalue of the structure tensor of the height gradient.
    The gradient is taken in east and north components, so row 0 (north) flips sign on the north component.
    """
    d_row, d_col = np.gradient(height, dx_m)
    gx = d_col
    gy = -d_row
    sigma_px = STRIKE_SMOOTH_KM * 1000.0 / dx_m
    jxx = ndimage.gaussian_filter(gx * gx, sigma_px, mode="nearest")
    jyy = ndimage.gaussian_filter(gy * gy, sigma_px, mode="nearest")
    jxy = ndimage.gaussian_filter(gx * gy, sigma_px, mode="nearest")
    tensor = np.stack([np.stack([jxx, jxy], axis=-1), np.stack([jxy, jyy], axis=-1)], axis=-2)
    _, vectors = np.linalg.eigh(tensor)
    ridge = vectors[..., :, 0]

    norm = np.maximum(np.hypot(strike_e, strike_n), 1e-12)
    dot = np.abs(ridge[..., 0] * strike_e / norm + ridge[..., 1] * strike_n / norm)
    angle = np.degrees(np.arccos(np.clip(dot, 0.0, 1.0)))
    return float(np.median(angle[belt]))


def peaks_per_1e4km2(height, dx_m, belt):
    size_px = max(3, int(round(PEAK_WINDOW_KM * 1000.0 / dx_m)))
    local_max = ndimage.maximum_filter(height, size=size_px, mode="nearest")
    local_min = ndimage.minimum_filter(height, size=size_px, mode="nearest")
    peaks = (height == local_max) & belt & ((local_max - local_min) > PEAK_RELIEF_M)
    belt_km2 = belt.sum() * (dx_m / 1000.0) ** 2
    count = int(peaks.sum())
    return count, (count / belt_km2 * 1e4 if belt_km2 > 0.0 else float("nan"))


def closed_depressions(height, land, sea):
    """Counts the closed depressions on land and their area in pixels: connected regions that a fill would raise.

    The fill is an iterative priority-flood relaxation. Sea cells and grid edges stay fixed as outlets.
    """
    edge = np.zeros_like(land)
    edge[0, :] = edge[-1, :] = edge[:, 0] = edge[:, -1] = True
    fixed = sea | edge
    filled = np.where(fixed, height, np.inf)

    while True:
        relaxed = np.where(fixed, height, np.minimum(filled, np.maximum(height, ndimage.minimum_filter(filled, 3, mode="nearest"))))
        if np.array_equal(relaxed, filled):
            break
        filled = relaxed

    depression = land & ((filled - height) > 1e-3)
    _, count = ndimage.label(depression)
    return int(count), int(depression.sum())


def fold_corr(height, dx_m, belt, fold_wave):
    high = height - ndimage.gaussian_filter(height, 40000.0 / dx_m, mode="nearest")
    return float(np.corrcoef(high[belt], fold_wave[belt])[0, 1])


def fold_delta_corr(height, base_height, belt, fold_wave):
    """Correlation of the change against a baseline run with the injected wave. Both runs share one start height, so
    the background relief cancels and only the response to the new term is left."""
    delta = height - base_height
    return float(np.corrcoef(delta[belt], fold_wave[belt])[0, 1]), float(delta[belt].std())


def ridge_segments(height, dx_m, belt, strike_e, strike_n):
    """Connected components of high-passed height above 0.5 sigma inside the belt, and their median length along strike (km)."""
    high = height - ndimage.gaussian_filter(height, 40000.0 / dx_m, mode="nearest")
    sigma = high[belt].std()
    labels, count = ndimage.label((high > 0.5 * sigma) & belt)
    lengths = []

    for index, region in enumerate(ndimage.find_objects(labels), start=1):
        rows, cols = np.nonzero(labels[region] == index)

        if len(rows) < 10:
            continue

        rows = rows + region[0].start
        cols = cols + region[1].start
        se, sn = float(strike_e[rows, cols].mean()), float(strike_n[rows, cols].mean())
        norm = max(np.hypot(se, sn), 1e-12)
        along = cols * se / norm - rows * sn / norm
        lengths.append((along.max() - along.min() + 1.0) * dx_m / 1000.0)

    return len(lengths), (float(np.median(lengths)) if lengths else 0.0)


def plains_band_ratio(height, dx_m, plains, band_lo_m=5000.0, band_hi_m=20000.0):
    values = np.where(plains, height - height[plains].mean(), 0.0)
    power = np.abs(np.fft.fft2(values)) ** 2
    fy = np.fft.fftfreq(values.shape[0], d=dx_m)
    fx = np.fft.fftfreq(values.shape[1], d=dx_m)
    frequency = np.hypot(*np.meshgrid(fx, fy))
    with np.errstate(divide="ignore"):
        wavelength = np.where(frequency > 0.0, 1.0 / frequency, np.inf)
    band = power[(wavelength >= band_lo_m) & (wavelength <= band_hi_m)].sum()
    under = power[wavelength < 3000.0].sum()
    return float(band / under)


def octave_corr(height, dx_m, land, octave_wave):
    high = height - ndimage.gaussian_filter(height, 40000.0 / dx_m, mode="nearest")
    belt = land & (octave_wave != 0.0)
    return float(np.corrcoef(high[belt], octave_wave[belt])[0, 1])


def fine_level_metrics(args) -> int:
    level_dir = os.path.join(args.run, f"level_{args.level}")
    with open(os.path.join(level_dir, "run.json"), encoding="utf-8") as handle:
        dx_m = float(json.load(handle)["dx_m"])
    height = np.load(os.path.join(level_dir, "height_m.npy")).astype(np.float64)
    ocean = np.load(os.path.join(level_dir, "ocean.npy")) > 0.5
    land = ~ocean
    depressions, depression_px = closed_depressions(height, land, ocean)
    result = {
        "level": args.level,
        "dx_m": dx_m,
        "land_frac": float(land.mean()),
        "closed_depressions_land": depressions,
        "depression_area_frac": float(depression_px / max(land.sum(), 1)),
    }
    octave_path = os.path.join(level_dir, "octave_wave.npy")

    if os.path.exists(octave_path):
        result["octave_corr"] = octave_corr(height, dx_m, land, np.load(octave_path).astype(np.float64))

        if args.baseline_run:
            base_height = np.load(os.path.join(args.baseline_run, f"level_{args.level}", "height_m.npy")).astype(np.float64)
            wave = np.load(octave_path).astype(np.float64)
            region = land & (wave != 0.0)
            delta = (height - base_height)[region]
            result["octave_delta_corr"] = float(np.corrcoef(delta, wave[region])[0, 1])
            result["octave_delta_std_m"] = float(delta.std())

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=2)

    print(json.dumps(result, indent=2))
    return 0


def write_png(path, height, dx_m, belt, plains):
    shade = (hillshade(height, dx_m) * 255.0).astype(np.uint8)
    rgb = np.stack([shade, shade, shade], axis=-1)
    belt_edge = belt & ~ndimage.binary_erosion(belt)
    plains_edge = plains & ~ndimage.binary_erosion(plains)
    rgb[belt_edge] = (255, 0, 0)
    rgb[plains_edge] = (0, 0, 255)
    Image.fromarray(rgb).save(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--run", required=True, help="erosion output directory (contains level_0)")
    parser.add_argument("--patch", required=True, help="the L1 patch npz that fed the run")
    parser.add_argument("--out", required=True, help="the JSON file to write; the PNG goes beside it")
    parser.add_argument("--baseline-run", default=None, help="erosion output of the baseline run; adds fold_delta_corr")
    parser.add_argument("--level", type=int, default=0, help="erosion level; levels above 0 report the fine-level metrics only")
    args = parser.parse_args()

    if args.level > 0:
        return fine_level_metrics(args)

    patch = np.load(args.patch)
    dx_m = float(patch["dx_m"])
    margin_px = int(patch["margin_px"])
    level_dir = os.path.join(args.run, "level_0")

    if not os.path.isdir(level_dir):
        level_dir = args.run
    height = crop_margin(np.load(os.path.join(level_dir, "height_m.npy")).astype(np.float64), margin_px)
    ocean_run = crop_margin(np.load(os.path.join(level_dir, "ocean.npy")) > 0.5, margin_px)
    start_m = crop_margin(patch["start_m"].astype(np.float64), margin_px)
    strike_e = crop_margin(patch["fold_strike_east"].astype(np.float64), margin_px)
    strike_n = crop_margin(patch["fold_strike_north"].astype(np.float64), margin_px)
    band = crop_margin(band_strength_from_patch(patch), margin_px)
    if height.shape != start_m.shape:
        raise SystemExit(f"level 0 shape {height.shape} does not match the patch {start_m.shape} after the margin crop")

    land = crop_margin(patch["ocean"], margin_px) == 0
    belt = land & (band > BELT_BAND)
    window_px = max(3, int(round(PLAINS_WINDOW_KM * 1000.0 / dx_m)))
    plains = land & (window_std(start_m, window_px) < PLAINS_ROUGH_LIMIT_M) & ~belt

    if not (belt.any() and plains.any()):
        raise SystemExit(f"empty mask: belt {int(belt.sum())} px, plains {int(plains.sum())} px")

    peak_count, peak_density = peaks_per_1e4km2(height, dx_m, belt)
    rough_px = max(3, int(round(ROUGH_WINDOW_KM * 1000.0 / dx_m)))
    rough = window_std(height, rough_px)
    slope = slope_deg(height, dx_m)
    land_heights = height[land]
    bench = land & (height > 0.0) & (height <= BENCH_TOP_M) & (slope < BENCH_SLOPE_DEG)

    depressions, depression_px = closed_depressions(height, ~ocean_run, ocean_run)
    fold_wave = crop_margin(patch["fold_wave"].astype(np.float64), margin_px) if "fold_wave" in patch else None
    result = {
        "run": os.path.abspath(args.run),
        "patch": os.path.abspath(args.patch),
        "dx_m": dx_m,
        "margin_px": margin_px,
        "belt_km2": float(belt.sum() * (dx_m / 1000.0) ** 2),
        "plains_km2": float(plains.sum() * (dx_m / 1000.0) ** 2),
        "peak_count": peak_count,
        "peaks_per_1e4km2": peak_density,
        "ridge_angle_deg": ridge_angle_deg(height, dx_m, strike_e, strike_n, belt),
        "plains_rough_m": float(np.median(rough[plains])),
        "land_pctl_m": {str(p): float(np.percentile(land_heights, p)) for p in PERCENTILES},
        "flat_bench_frac": float(bench.sum() / land.sum()),
        "closed_depressions_land": depressions,
        "depression_area_frac": float(depression_px / max(land.sum(), 1)),
        "plains_band_ratio": plains_band_ratio(height, dx_m, plains),
        "plains_long_ratio": plains_band_ratio(height, dx_m, plains, 20000.0, 60000.0),
        "fold_corr": fold_corr(height, dx_m, belt, fold_wave) if fold_wave is not None else None,
    }

    if args.baseline_run and fold_wave is not None:
        base_dir = os.path.join(args.baseline_run, "level_0")
        base_dir = base_dir if os.path.isdir(base_dir) else args.baseline_run
        base_height = crop_margin(np.load(os.path.join(base_dir, "height_m.npy")).astype(np.float64), margin_px)
        result["fold_delta_corr"], result["fold_delta_std_m"] = fold_delta_corr(height, base_height, belt, fold_wave)

    segment_count, segment_median_km = ridge_segments(height, dx_m, belt, strike_e, strike_n)
    result["ridge_segments"] = segment_count
    result["ridge_segment_median_km"] = segment_median_km

    flat = [result["peaks_per_1e4km2"], result["ridge_angle_deg"], result["plains_rough_m"], result["flat_bench_frac"]]
    flat += list(result["land_pctl_m"].values())
    if not all(math.isfinite(v) for v in flat):
        raise SystemExit("a metric is not finite; see the JSON fields before using these numbers")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=2)

    write_png(os.path.splitext(args.out)[0] + ".png", height, dx_m, belt, plains)
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
