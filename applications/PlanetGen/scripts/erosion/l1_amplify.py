"""L1 fold amplification prototype: synthesize mass-conserving fold relief, structured uplift U, and
strike-aligned erodibility K from L0 marker fields (fold_strike, fold_shortening, rock_family).

Implements the first L1 amplification contract test (Cortial 2019/2020, Schott 2024; architecture LD9):
- Oriented multi-band Gabor wavelets follow the curved L0 fold_strike field without phase singularities.
- Amplitude scales with arccos(fold_shortening) and rock_family fold susceptibility (strong in layered
  sedimentary/metamorphic belts, damped on rigid granitic cratons and flat basalt caps, zero on ocean).
- Strict LD9 mass conservation: subtracting the per-L0-cell block mean guarantees that every L0 parent block
  averages back to the L0 elevation, and a coastal smoothstep guard guarantees zero coastline shift.
- Writes an amplified .npz patch compatible with e0_reference.py plus diagnostic PNGs.

Usage:
  py -3.13 l1_amplify.py --patch <in.npz> --out <out.npz> --diag-dir <dir>
                         [--relief-m 350] [--wavelength-km 16] [--k-contrast 0.7] [--seed 41]
"""

from __future__ import annotations

import argparse
import json
import math
import os

import numpy as np
from PIL import Image
from scipy import ndimage

# Relative fold-ridge susceptibility by rock_family: layered sedimentary/metamorphic belts form sharp
# parallel ridges; rigid cratons and flat flood basalts damp short-wavelength buckling.
FOLD_SUSCEPTIBILITY = {
    "mafic_volcanic": 0.20,
    "felsic_volcanic": 0.45,
    "granitic": 0.30,
    "sandstone": 1.00,
    "shale_slate": 1.00,
    "limestone": 0.90,
    "metamorphic": 0.85,
    "impact_breccia": 0.15,
    "regolith": 0.10,
    "ice_rich": 0.05,
}


def smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / max(edge1 - edge0, 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def hillshade(h, dx):
    gy, gx = np.gradient(h, dx)
    normal = np.stack([-gx, -gy, np.ones_like(h)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    light = np.array([-0.5, 0.5, 0.7])
    return np.clip(normal @ (light / np.linalg.norm(light)), 0.0, 1.0)


def domain_warp_coords(rows, cols, dx_m, warp_amp_km, warp_wavelength_km, seed):
    """Generates smooth 2D coordinate offsets (dr_warp, dc_warp) in pixels so fold axes meander organically."""
    if warp_amp_km <= 0.0 or warp_wavelength_km <= 0.0:
        return np.zeros((rows, cols), dtype=np.float64), np.zeros((rows, cols), dtype=np.float64)

    rng = np.random.default_rng(seed ^ 0x51A7F00D)
    sigma_px = max(0.35 * warp_wavelength_km * 1000.0 / dx_m, 2.0)
    amp_px = warp_amp_km * 1000.0 / dx_m
    wr = ndimage.gaussian_filter(rng.standard_normal((rows, cols)), sigma=sigma_px, mode="nearest")
    wc = ndimage.gaussian_filter(rng.standard_normal((rows, cols)), sigma=sigma_px, mode="nearest")
    wr *= amp_px / max(float(wr.std()), 1e-12)
    wc *= amp_px / max(float(wc.std()), 1e-12)
    return wr, wc


def gabor_fold_field(strike_e, strike_n, dx_m, wavelength_km, aspect, warp_amp_km, warp_wavelength_km, seed):
    """Synthesizes a unit-variance oriented ridge field aligned to (strike_e, strike_n) with domain warp.

    Uses sparse jittered Gabor kernels on a regular lattice so the ridges curve smoothly with the local
    fold_strike, meander under domain warp, and avoid phase singularities where strike rotates.
    Row index r increases south (-north); column index c increases east (+east).
    """
    rows, cols = strike_e.shape
    lam_px = max(wavelength_km * 1000.0 / dx_m, 4.0)
    rng = np.random.default_rng(seed)

    warp_r, warp_c = domain_warp_coords(rows, cols, dx_m, warp_amp_km, warp_wavelength_km, seed)

    field = np.zeros((rows, cols), dtype=np.float64)
    weight_sum = np.zeros((rows, cols), dtype=np.float64)

    # Three octaves: broad fold train + secondary hogbacks + fine bed contrast (breaks corduroy uniformity)
    octaves = [
        (lam_px, 1.00, 1.00),
        (0.55 * lam_px, 0.45, 0.70),
        (0.30 * lam_px, 0.20, 0.55),
    ]

    for oct_idx, (wave_px, amp, spacing_scale) in enumerate(octaves):
        sigma_across = 0.55 * wave_px
        sigma_along = sigma_across * aspect
        radius = int(math.ceil(2.5 * sigma_along))
        step = max(int(round(0.75 * wave_px * spacing_scale)), 4)

        k_num = 2.0 * math.pi / wave_px
        inv_2sa2 = 0.5 / (sigma_along * sigma_along)
        inv_2sc2 = 0.5 / (sigma_across * sigma_across)

        grid_r = np.arange(-step, rows + step, step)
        grid_c = np.arange(-step, cols + step, step)

        for r0 in grid_r:
            for c0 in grid_c:
                cr = r0 + rng.uniform(-0.45 * step, 0.45 * step)
                cc = c0 + rng.uniform(-0.45 * step, 0.45 * step)
                ir = int(np.clip(round(cr), 0, rows - 1))
                ic = int(np.clip(round(cc), 0, cols - 1))

                se = float(strike_e[ir, ic])
                sn = float(strike_n[ir, ic])
                norm = math.hypot(se, sn)

                if norm < 1e-6:
                    continue

                se /= norm
                sn /= norm
                # Image coordinates: dc = +east, dr = -north -> strike in (dr, dc) is (-sn, se)
                sr = -sn
                sc = se
                # Across-strike unit vector perpendicular to strike
                ar = -sc
                ac = sr

                r_min = max(0, int(math.floor(cr)) - radius)
                r_max = min(rows, int(math.ceil(cr)) + radius + 1)
                c_min = max(0, int(math.floor(cc)) - radius)
                c_max = min(cols, int(math.ceil(cc)) + radius + 1)

                if r_min >= r_max or c_min >= c_max:
                    continue

                rr = (np.arange(r_min, r_max, dtype=np.float64)[:, None] + warp_r[r_min:r_max, c_min:c_max]) - cr
                cc_arr = (np.arange(c_min, c_max, dtype=np.float64)[None, :] + warp_c[r_min:r_max, c_min:c_max]) - cc
                along = rr * sr + cc_arr * sc
                across = rr * ar + cc_arr * ac
                env = np.exp(-(along * along * inv_2sa2 + across * across * inv_2sc2))
                phase = rng.uniform(0.0, 2.0 * math.pi)
                wave = np.cos(k_num * across + phase)
                field[r_min:r_max, c_min:c_max] += amp * env * wave
                weight_sum[r_min:r_max, c_min:c_max] += (amp * env) ** 2

    # Normalize by local RMS envelope so amplitude is uniform across the patch
    rms = np.sqrt(np.maximum(weight_sum, 1e-8))
    return field / rms


def enforce_ld9_block_zero_mean(detail, mask, block_px):
    """Projects `detail` so every block_px x block_px parent block has exact zero mean on land.

    This enforces the LD9 parent-equals-mean-of-children invariant at the L0 parent cell scale while
    keeping ocean pixels strictly at zero.
    """
    out = np.where(mask, detail, 0.0)
    rows, cols = out.shape

    for r0 in range(0, rows, block_px):
        r1 = min(rows, r0 + block_px)

        for c0 in range(0, cols, block_px):
            c1 = min(cols, c0 + block_px)
            m = mask[r0:r1, c0:c1]
            cnt = int(m.sum())

            if cnt > 0:
                blk = out[r0:r1, c0:c1]
                mean_val = float(blk[m].mean())
                blk[m] -= mean_val

    return out


def verify_ld9(h_start, h_amp, ocean, block_px):
    """Checks LD9 volume conservation, per-block parent mean residual, and coastline invariance."""
    land = ~ocean
    diff = h_amp - h_start
    land_mean_err = abs(float(diff[land].mean())) if land.any() else 0.0
    max_block_err = 0.0
    rows, cols = h_start.shape

    for r0 in range(0, rows, block_px):
        r1 = min(rows, r0 + block_px)

        for c0 in range(0, cols, block_px):
            c1 = min(cols, c0 + block_px)
            err = abs(float(h_amp[r0:r1, c0:c1].mean() - h_start[r0:r1, c0:c1].mean()))
            if err > max_block_err:
                max_block_err = err

    coast_flips = int(np.count_nonzero((h_amp > 0.0) != (h_start > 0.0)))
    return land_mean_err, max_block_err, coast_flips


def save_rgb(path, rgb):
    Image.fromarray((np.clip(rgb, 0.0, 1.0) * 255.0).astype(np.uint8)).save(path)


def save_diagnostics(diag_dir, start_m, amp_m, fold_detail, strike_e, strike_n, shortening,
                     k_before, k_after, ocean, dx_m, margin_px):
    os.makedirs(diag_dir, exist_ok=True)

    def crop(a):
        return a[margin_px:a.shape[0] - margin_px, margin_px:a.shape[1] - margin_px] if margin_px > 0 else a

    s_c = crop(start_m)
    a_c = crop(amp_m)
    d_c = crop(fold_detail)
    o_c = crop(ocean)
    sh_c = crop(shortening)
    kb_c = crop(k_before)
    ka_c = crop(k_after)
    se_c = crop(strike_e)
    sn_c = crop(strike_n)

    stops_m = np.array([0.0, 350.0, 800.0, 1400.0, 2200.0, 3000.0, 3600.0])
    stops_rgb = np.array([
        [0.13, 0.34, 0.16],
        [0.25, 0.45, 0.21],
        [0.64, 0.58, 0.30],
        [0.44, 0.46, 0.49],
        [0.24, 0.24, 0.27],
        [0.76, 0.78, 0.81],
        [0.95, 0.96, 0.98],
    ])

    def elev_img(h):
        shade = hillshade(h, dx_m)
        hc = np.clip(h, stops_m[0], stops_m[-1])
        col = np.stack([np.interp(hc, stops_m, stops_rgb[:, c]) for c in range(3)], axis=-1) * (0.28 + 0.72 * shade[..., None])
        return np.where(o_c[..., None], np.array([0.08, 0.18, 0.34]), col)

    # Fold detail diverging map (blue negative, white zero, red positive)
    d_lim = max(float(np.percentile(np.abs(d_c[~o_c]), 99.0)) if (~o_c).any() else 1.0, 1.0)
    dn = np.clip(d_c / d_lim, -1.0, 1.0)
    d_rgb = np.stack([
        np.where(dn >= 0, 1.0, 1.0 + dn),
        1.0 - np.abs(dn),
        np.where(dn <= 0, 1.0, 1.0 - dn),
    ], axis=-1)
    d_rgb = np.where(o_c[..., None], np.array([0.10, 0.16, 0.25]), d_rgb)

    # Strike orientation HSV-like map weighted by (1 - shortening)
    ang = np.mod(np.arctan2(sn_c, se_c), math.pi) / math.pi
    strength = np.clip(1.0 - sh_c, 0.0, 1.0)
    st_rgb = np.stack([
        0.5 + 0.5 * np.cos(2.0 * math.pi * ang),
        0.5 + 0.5 * np.cos(2.0 * math.pi * (ang - 1.0 / 3.0)),
        0.5 + 0.5 * np.cos(2.0 * math.pi * (ang - 2.0 / 3.0)),
    ], axis=-1) * (0.15 + 0.85 * strength[..., None])
    st_rgb = np.where(o_c[..., None], np.array([0.08, 0.12, 0.20]), st_rgb)

    # K_mult after amplification (log scale: dark = hard, bright = soft)
    k_log = np.clip((np.log10(np.maximum(ka_c, 0.05)) - math.log10(0.15)) / (math.log10(3.5) - math.log10(0.15)), 0.0, 1.0)
    k_rgb = np.stack([0.2 + 0.75 * k_log, 0.22 + 0.55 * k_log, 0.25 + 0.30 * (1.0 - k_log)], axis=-1)
    k_rgb = np.where(o_c[..., None], np.array([0.08, 0.12, 0.20]), k_rgb)

    save_rgb(os.path.join(diag_dir, "0_l0_start.png"), elev_img(s_c))
    save_rgb(os.path.join(diag_dir, "1_l1_amplified.png"), elev_img(a_c))
    save_rgb(os.path.join(diag_dir, "2_fold_detail.png"), d_rgb)
    save_rgb(os.path.join(diag_dir, "3_fold_strike.png"), st_rgb)
    save_rgb(os.path.join(diag_dir, "4_k_mult_amplified.png"), k_rgb)


FAMILY_WAVELENGTH_KM = {
    "sandstone": 10.0,
    "shale_slate": 10.0,
    "limestone": 10.0,
    "metamorphic": 20.0,
    "felsic_volcanic": 20.0,
    "granitic": 35.0,
    "mafic_volcanic": 35.0,
}
DEFAULT_FAMILY_WAVELENGTH_KM = 20.0


def family_wavelength_field(patch, strike_e, strike_n, dx_m, args):
    fields = {w: gabor_fold_field(strike_e, strike_n, dx_m, w, args.aspect, args.warp_km,
                                  args.warp_wavelength_km, args.seed) for w in (10.0, 20.0, 35.0)}

    if "rock_family" not in patch or "rock_families" not in patch:
        return fields[DEFAULT_FAMILY_WAVELENGTH_KM]

    fams = json.loads(str(patch["rock_families"]))
    rf = patch["rock_family"].astype(np.float64)
    rf_sum = np.maximum(rf.sum(axis=-1), 1e-12)
    blend = np.zeros_like(strike_e)

    for index, family in enumerate(fams):
        wavelength = FAMILY_WAVELENGTH_KM.get(family, DEFAULT_FAMILY_WAVELENGTH_KM)
        blend += (rf[..., index] / rf_sum) * fields[wavelength]

    return blend


def tectonic_activity(patch, land):
    if "edot_per_my" not in patch:
        return np.zeros(land.shape)

    edot = patch["edot_per_my"].astype(np.float64)
    p50, p90 = np.percentile(edot[land], [50, 90])
    return smoothstep(p50, p90, edot)


def fold_wavelength_map(patch, shape, default_km):
    if "rock_family" not in patch or "rock_families" not in patch:
        return np.full(shape, default_km)

    fams = json.loads(str(patch["rock_families"]))
    rf = patch["rock_family"].astype(np.float64)
    rf_sum = np.maximum(rf.sum(axis=-1), 1e-12)
    wavelength = np.zeros(shape)

    for index, family in enumerate(fams):
        wavelength += (rf[..., index] / rf_sum) * FAMILY_WAVELENGTH_KM.get(family, DEFAULT_FAMILY_WAVELENGTH_KM)

    return wavelength


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--diag-dir", help="optional folder for diagnostic PNGs")
    parser.add_argument("--relief-m", type=float, default=0.0, help="optional LD9 start-height fold relief (m); 0 follows erosion plan 3.1 (guide in U and K only)")
    parser.add_argument("--wavelength-km", type=float, default=18.0, help="primary fold wavelength across strike (km)")
    parser.add_argument("--aspect", type=float, default=2.5, help="ridge elongation along strike")
    parser.add_argument("--warp-km", type=float, default=10.0, help="domain-warp meander amplitude (km)")
    parser.add_argument("--warp-wavelength-km", type=float, default=45.0, help="domain-warp wavelength (km)")
    parser.add_argument("--k-contrast", type=float, default=0.75, help="log-amplitude of strike-aligned K banding")
    parser.add_argument("--u-contrast", type=float, default=0.25, help="fractional strike-aligned uplift modulation")
    parser.add_argument("--l0-cell-km", type=float, default=25.0, help="L0 parent cell width (km) for LD9 block zero-mean")
    parser.add_argument("--seed", type=int, default=41)
    parser.add_argument("--fold-u-mm-yr", type=float, default=0.0, help="fold uplift amplitude (mm/yr) on active belts; 0 = off")
    parser.add_argument("--wavelength-by-family", action="store_true", help="blend 10/20/35 km fold fields by rock family")
    args = parser.parse_args()

    src = np.load(args.patch)
    patch = {k: src[k] for k in src.files}

    if "fold_strike_east" not in patch or "fold_shortening" not in patch:
        raise SystemExit("Patch is missing fold_strike_east / fold_shortening; re-extract with updated e0_patch.py")

    dx_m = float(patch["dx_m"])
    ocean = patch["ocean"].astype(bool)
    land = ~ocean
    start_m = patch["start_m"].astype(np.float64)
    uplift = patch["uplift_mm_yr"].astype(np.float64)
    k_mult = patch["k_mult"].astype(np.float64)
    strike_e = patch["fold_strike_east"].astype(np.float64)
    strike_n = patch["fold_strike_north"].astype(np.float64)
    shortening = patch["fold_shortening"].astype(np.float64)
    coherence = patch["fold_coherence"].astype(np.float64) if "fold_coherence" in patch else np.ones_like(shortening)

    # Rock-family susceptibility to short-wavelength folding
    if "rock_family" in patch and "rock_families" in patch:
        fams = json.loads(str(patch["rock_families"]))
        rf = patch["rock_family"].astype(np.float64)
        susc_vec = np.array([FOLD_SUSCEPTIBILITY.get(f, 0.5) for f in fams], dtype=np.float64)
        susceptibility = np.clip(rf @ susc_vec, 0.05, 1.0)
    else:
        susceptibility = np.ones_like(start_m)

    # Fold strength from shortening (arccos(lambda_min)) and strike coherence
    dip_rad = np.arccos(np.clip(shortening, 0.05, 1.0))
    fold_strength = smoothstep(0.15, 1.15, dip_rad) * smoothstep(0.05, 0.25, coherence)

    # Coastal guard: fade fold detail to zero within 4 px of the ocean and below 250 m elevation
    dist_coast = ndimage.distance_transform_edt(land)
    coast_guard = smoothstep(1.0, 5.0, dist_coast) * smoothstep(50.0, 350.0, start_m)
    interior_mask = land & (coast_guard > 0.0)

    if args.wavelength_by_family:
        raw_wave = family_wavelength_field(patch, strike_e, strike_n, dx_m, args)
    else:
        raw_wave = gabor_fold_field(strike_e, strike_n, dx_m, args.wavelength_km, args.aspect,
                                    args.warp_km, args.warp_wavelength_km, args.seed)
    block_px = max(4, int(round(args.l0_cell_km * 1000.0 / dx_m)))

    if args.relief_m > 0.0:
        envelope = args.relief_m * fold_strength * susceptibility * coast_guard
        detail = raw_wave * envelope

        # Strict LD9 parent-block zero mean (block size = nearest integer pixels to L0 cell width).
        # Subtract a smooth Gaussian low-pass first so the residual per-block correction is sub-metre and seam-free.
        lowpass = ndimage.gaussian_filter(np.where(interior_mask, detail, 0.0), sigma=0.45 * block_px, mode="nearest")
        detail = np.where(interior_mask, detail - lowpass, 0.0)
        detail = enforce_ld9_block_zero_mean(detail, interior_mask, block_px)

        # Clamp so no land pixel drops below sea level (and re-project if any clamped)
        min_allowed = 1.0 - start_m
        if np.any(detail[interior_mask] < min_allowed[interior_mask]):
            detail = np.where(interior_mask, np.maximum(detail, min_allowed), 0.0)
            detail = enforce_ld9_block_zero_mean(detail, interior_mask, block_px)
    else:
        detail = np.zeros_like(start_m)

    amp_m = start_m + detail
    land_mean_err, max_block_err, coast_flips = verify_ld9(start_m, amp_m, ocean, block_px)

    # Structured uplift U(x) and alternating hard/soft bed erodibility K(x) along strike (erosion plan §3.1)
    band_strength = fold_strength * susceptibility
    wave_clamped = np.clip(raw_wave, -2.0, 2.0) * 0.5
    activity = tectonic_activity(patch, land)
    fold_u = np.zeros_like(start_m)

    if args.fold_u_mm_yr > 0.0:
        fold_u = enforce_ld9_block_zero_mean(np.where(land, args.fold_u_mm_yr * activity * band_strength * wave_clamped, 0.0),
                                             land, block_px)

    uplift_amp = np.where(land, uplift * (1.0 + args.u_contrast * band_strength * wave_clamped) + fold_u, 0.0)
    # Anticline ridges slightly harder, syncline/weak beds slightly softer (alternating strata contrast)
    k_amp = np.where(land, k_mult * np.exp(-args.k_contrast * band_strength * wave_clamped), k_mult)

    patch["start_m"] = amp_m.astype(np.float32)
    patch["uplift_mm_yr"] = uplift_amp.astype(np.float32)
    patch["k_mult"] = k_amp.astype(np.float32)
    patch["fold_detail_m"] = detail.astype(np.float32)
    patch["band_strength"] = band_strength.astype(np.float32)
    patch["activity"] = activity.astype(np.float32)
    patch["fold_wavelength_km"] = fold_wavelength_map(patch, start_m.shape, args.wavelength_km).astype(np.float32)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    np.savez_compressed(args.out, **patch)

    if args.diag_dir:
        margin_px = int(patch["margin_px"]) if "margin_px" in patch else 0
        save_diagnostics(args.diag_dir, start_m, amp_m, detail, strike_e, strike_n, shortening,
                         k_mult, k_amp, ocean, dx_m, margin_px)

    print(f"L1 fold amplify: block={block_px} px ({args.l0_cell_km:.0f} km), "
          f"detail=[{detail[land].min():.1f}, {detail[land].max():.1f}] m (rms {detail[land].std():.1f} m), "
          f"LD9 land_mean_err={land_mean_err:.2e} m, max_block_err={max_block_err:.2e} m, coast_flips={coast_flips}, "
          f"k_mult=[{k_amp[land].min():.2f}, {k_amp[land].max():.2f}] -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
