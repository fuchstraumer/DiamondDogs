"""L1 features: optional terrain features added to an L1 patch, after l1_amplify.py (amplification briefs F1-F3).

Every feature is off by default, so with no flags the output patch equals the input patch. The features
change start_m (the start height), and the erosion run reads the result.

Seed noise (--seed-noise-m) adds white noise, filtered by an anisotropic Gaussian: sigma 8 km along the fold strike
and 2 km across it. The filter runs in Fourier space, once for each of 8 strike bins, and the bins are blended per
pixel by the local strike angle. The field is zero over ocean and within 4 px of the coast.

Usage:
  py -3.13 l1_features.py --patch <patch_l1.npz> --out <patch_l1f.npz> [--seed-noise-m M]
"""

from __future__ import annotations

import argparse
import os

import numpy as np
from scipy import ndimage

from amp_check import BELT_BAND, PLAINS_ROUGH_LIMIT_M, PLAINS_WINDOW_KM, band_strength_from_patch, window_std
from l1_amplify import enforce_ld9_block_zero_mean, smooth_zero_mean, smoothstep

STRIKE_BINS = 8
ALONG_SIGMA_M = 8000.0
ACROSS_SIGMA_M = 2000.0
COAST_GUARD_PX = 4
ROLLING_OCTAVES = ((25.0, 0.6), (60.0, 0.4))
ROLLING_CELL_KM = 25.0
ROLLING_K_LOG_AMPLITUDE = 0.0
STRATO_SPACING_KM = 30.0
STRATO_RADIUS_KM = 10.0
STRATO_M_PER_VOLC_KM = 150.0
STRATO_MAX_M = 2500.0
STRATO_CRATER_RADIUS_KM = 0.5
STRATO_CRATER_DEPTH_M = 150.0
SCORIA_SPACING_KM = 12.0
SCORIA_RADIUS_KM = 1.0
SCORIA_PERCENTILE_LOW = 92.0
SCORIA_PERCENTILE_HIGH = 98.0


def strike_bin_filters(shape, dx_m):
    rows, cols = shape
    k_east, k_row = np.meshgrid(2.0 * np.pi * np.fft.fftfreq(cols, d=dx_m),
                                2.0 * np.pi * np.fft.fftfreq(rows, d=dx_m))
    k_north = -k_row
    filters = []

    for index in range(STRIKE_BINS):
        phi = index * np.pi / STRIKE_BINS
        k_along = k_east * np.cos(phi) + k_north * np.sin(phi)
        k_across = -k_east * np.sin(phi) + k_north * np.cos(phi)
        filters.append(np.exp(-0.5 * ((ALONG_SIGMA_M * k_along) ** 2 + (ACROSS_SIGMA_M * k_across) ** 2)))

    return np.stack(filters)


def seed_noise_field(strike_e, strike_n, dx_m, interior, rms_m, seed):
    rng = np.random.default_rng(seed)
    spectrum = np.fft.fft2(rng.standard_normal(strike_e.shape))
    filtered = np.real(np.fft.ifft2(spectrum[None] * strike_bin_filters(strike_e.shape, dx_m), axes=(1, 2)))

    position = np.mod(np.arctan2(strike_n, strike_e), np.pi) / (np.pi / STRIKE_BINS)
    low = np.floor(position).astype(int) % STRIKE_BINS
    high = (low + 1) % STRIKE_BINS
    weight = position - np.floor(position)
    rows, cols = np.indices(strike_e.shape)
    field = (1.0 - weight) * filtered[low, rows, cols] + weight * filtered[high, rows, cols]
    field = np.where(interior, field, 0.0)

    return field * (rms_m / np.sqrt(np.mean(field[interior] ** 2)))


def plains_mask(patch, dx_m):
    land = ~patch["ocean"].astype(bool)
    belt = land & (band_strength_from_patch(patch) > BELT_BAND)
    window_px = max(3, int(round(PLAINS_WINDOW_KM * 1000.0 / dx_m)))
    return land & (window_std(patch["start_m"].astype(np.float64), window_px) < PLAINS_ROUGH_LIMIT_M) & ~belt


def rolling_noise(shape, dx_m, seed):
    rng = np.random.default_rng(seed)
    total = np.zeros(shape)

    for wavelength_km, weight in ROLLING_OCTAVES:
        sigma_px = wavelength_km * 1000.0 / dx_m / 4.0
        octave = ndimage.gaussian_filter(rng.standard_normal(shape), sigma_px, mode="nearest")
        total += weight * octave / octave.std()

    return total


def plains_terms(patch, dx_m, seed):
    if "basin_fill_km" not in patch:
        raise SystemExit("Patch is missing basin_fill_km; re-extract with the P0 e0_patch.py")

    mask = plains_mask(patch, dx_m) * (1.0 - smoothstep(0.2, 1.0, patch["basin_fill_km"].astype(np.float64)))
    noise = rolling_noise(mask.shape, dx_m, seed) * mask
    noise /= max(noise[mask > 0.0].std(), 1e-12)
    block_px = max(4, int(round(ROLLING_CELL_KM * 1000.0 / dx_m)))
    zero_mean = smooth_zero_mean(noise, mask > 0.0, 0.45 * block_px)
    return zero_mean * mask, noise


def cone_window(shape, row, col, radius_km, dx_m):
    reach = int(np.ceil(radius_km * 1000.0 / dx_m)) + 1
    r0, r1 = max(0, row - reach), min(shape[0], row + reach + 1)
    c0, c1 = max(0, col - reach), min(shape[1], col + reach + 1)
    rows, cols = np.mgrid[r0:r1, c0:c1]
    return (slice(r0, r1), slice(c0, c1)), np.hypot(rows - row, cols - col) * dx_m


def add_cone(field, row, col, height_m, radius_km, dx_m):
    window, dist = cone_window(field.shape, row, col, radius_km, dx_m)
    field[window] += height_m * np.clip(1.0 - dist / (radius_km * 1000.0), 0.0, None) ** 1.5


def cut_crater(field, row, col, radius_km, depth_m, dx_m):
    window, dist = cone_window(field.shape, row, col, radius_km, dx_m)
    radius_m = radius_km * 1000.0
    field[window] -= np.where(dist < radius_m, depth_m * (1.0 - (dist / radius_m) ** 2), 0.0)


def stratovolcano_sites(growth, land, dx_m):
    """Local maxima of recent volcanic growth within 30 km, above the land 90th percentile, at least 30 km apart."""
    window_px = max(3, int(round(STRATO_SPACING_KM * 1000.0 / dx_m)))
    threshold = np.percentile(growth[land], 90)
    peaks = (growth == ndimage.maximum_filter(growth, size=window_px, mode="nearest")) & (growth > threshold) & land
    rows, cols = np.nonzero(peaks)
    accepted = []

    for index in np.argsort(-growth[rows, cols]):
        row, col = rows[index], cols[index]

        if all((row - ar) ** 2 + (col - ac) ** 2 >= window_px ** 2 for ar, ac in accepted):
            accepted.append((row, col))

    return accepted


def scoria_sites(growth, land, dx_m, seed):
    low, high = np.percentile(growth[land], [SCORIA_PERCENTILE_LOW, SCORIA_PERCENTILE_HIGH])
    candidates = np.argwhere(land & (growth > low) & (growth <= high))
    np.random.default_rng(seed).shuffle(candidates)
    spacing_px = SCORIA_SPACING_KM * 1000.0 / dx_m
    cells = {}
    accepted = []

    for row, col in candidates:
        key = (int(row // spacing_px), int(col // spacing_px))
        clear = all((ar - row) ** 2 + (ac - col) ** 2 >= spacing_px ** 2
                    for dr in (-1, 0, 1) for dc in (-1, 0, 1)
                    for ar, ac in cells.get((key[0] + dr, key[1] + dc), ()))

        if clear:
            cells.setdefault(key, []).append((row, col))
            accepted.append((int(row), int(col)))

    return accepted


def volcano_field(patch, dx_m, seed):
    if "volc_growth_km_my" not in patch:
        raise SystemExit("Patch is missing volc_growth_km_my; re-extract with the F3 e0_patch.py")

    growth = patch["volc_growth_km_my"].astype(np.float64)
    volc_km = patch["volc_km"].astype(np.float64)
    land = ~patch["ocean"].astype(bool)
    interior = land & (ndimage.distance_transform_edt(land) > COAST_GUARD_PX)
    field = np.zeros(growth.shape)
    strato = stratovolcano_sites(growth, interior, dx_m)
    scoria = scoria_sites(growth, interior, dx_m, seed)

    footprint = np.zeros(growth.shape)

    for row, col in strato:
        add_cone(footprint, row, col, 4.0, STRATO_RADIUS_KM, dx_m)
        add_cone(field, row, col, min(STRATO_MAX_M, STRATO_M_PER_VOLC_KM * volc_km[row, col]), STRATO_RADIUS_KM, dx_m)
        cut_crater(field, row, col, STRATO_CRATER_RADIUS_KM, STRATO_CRATER_DEPTH_M, dx_m)

    scoria_low = np.percentile(growth[land], SCORIA_PERCENTILE_LOW)

    for row, col in scoria:
        height_m = 100.0 + 150.0 * np.clip((growth[row, col] - scoria_low) / 0.2, 0.0, 1.0)
        add_cone(field, row, col, height_m, SCORIA_RADIUS_KM, dx_m)

    block_px = max(4, int(round(ROLLING_CELL_KM * 1000.0 / dx_m)))
    print(f"L1 features: {len(strato)} stratovolcanoes, {len(scoria)} scoria cones")
    return smooth_zero_mean(field, land, 0.45 * block_px), strato, scoria, np.clip(footprint, 0.0, 1.0)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--seed-noise-m", type=float, default=0.0, help="rms of the strike-aligned seed noise (m); 0 = off")
    parser.add_argument("--plains-u-rel", type=float, default=0.0, help="rolling plains uplift relative to min(plains uplift rms, 0.01 mm/yr); 0 = off")
    parser.add_argument("--plains-k-log", type=float, default=ROLLING_K_LOG_AMPLITUDE, help="log amplitude of the rolling plains erodibility term; 0 = none")
    parser.add_argument("--volcano-k-mult", type=float, default=1.0, help="erodibility multiplier on stratovolcano flanks (young, unweathered rock); 1 = unchanged")
    parser.add_argument("--volcanoes", action="store_true", help="add stratovolcanoes and scoria cones from volc_frac")
    parser.add_argument("--seed", type=int, default=41)
    args = parser.parse_args()

    src = np.load(args.patch)
    patch = {k: src[k] for k in src.files}
    dx_m = float(patch["dx_m"])

    if args.seed_noise_m > 0.0:
        if "fold_strike_east" not in patch or "fold_strike_north" not in patch:
            raise SystemExit("Patch is missing fold_strike_east / fold_strike_north; run l1_amplify.py first")

        land = ~patch["ocean"].astype(bool)
        interior = land & (ndimage.distance_transform_edt(land) > COAST_GUARD_PX)
        noise = seed_noise_field(patch["fold_strike_east"].astype(np.float64), patch["fold_strike_north"].astype(np.float64),
                                 dx_m, interior, args.seed_noise_m, args.seed)
        patch["start_m"] = (patch["start_m"].astype(np.float64) + noise).astype(np.float32)
        print(f"L1 features: seed noise rms {args.seed_noise_m:.1f} m over {int(interior.sum())} px")

    if args.plains_u_rel > 0.0:
        uplift_term, k_term = plains_terms(patch, dx_m, args.seed)
        plains = plains_mask(patch, dx_m)
        uplift_now = patch["uplift_mm_yr"].astype(np.float64)
        u_ref = max(float(np.sqrt(np.mean(uplift_now[plains] ** 2))), 0.01) if plains.any() else 0.0
        patch["uplift_mm_yr"] = (uplift_now + args.plains_u_rel * u_ref * uplift_term).astype(np.float32)
        patch["k_mult"] = (patch["k_mult"].astype(np.float64) * np.exp(args.plains_k_log * k_term)).astype(np.float32)
        print(f"L1 features: rolling plains uplift relative {args.plains_u_rel:.2f} x u_ref {u_ref:.4f} mm/yr")

    if args.volcanoes:
        field, strato, scoria, footprint = volcano_field(patch, dx_m, args.seed)
        k_now = patch["k_mult"].astype(np.float64)
        patch["k_mult"] = (k_now * (1.0 - (1.0 - args.volcano_k_mult) * footprint)).astype(np.float32)
        patch["start_m"] = (patch["start_m"].astype(np.float64) + field).astype(np.float32)
        sites = strato + scoria
        patch["volcano_row"] = np.array([row for row, _ in sites], dtype=np.int64)
        patch["volcano_col"] = np.array([col for _, col in sites], dtype=np.int64)
        patch["volcano_kind"] = np.array([0] * len(strato) + [1] * len(scoria), dtype=np.uint8)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    np.savez_compressed(args.out, **patch)
    print(f"L1 features -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
