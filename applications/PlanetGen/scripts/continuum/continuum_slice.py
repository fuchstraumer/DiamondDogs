"""Amplify one region of a continuum sphere run: an inspector ROI -> a regional erosion patch with strata.

An offline experiment, like planet_slice.py (which reads the retired plate model's .pghp files). It asks what an
erosion layer (L1) adds on top of the continuum sheet (L0). It reuses planet_slice.py's erosion parts: fastscapelib
stream power + hillslope diffusion (Bovy, Braun et al., GPL-3.0, used as a library), the strata stack with per-layer
erodibility and talus angle (after Cordonnier et al. 2018), and the hillshade.

What it reads from the sheet (raw frames from PlanetContinuumSphere --dump-raw-window=<from>,<to>):
- Elevation: the atlas law, (T - T0) * (1 - rho_c / rho_m) for crust, the ocean floor elsewhere, minus the frame's
  sea level (raw_frames.json). Bilinear on the HEALPix cells, so there are no cell shapes.
- Uplift rate: the change of T between the two raw frames around the ROI time, times the same factor. km/My equals
  mm/yr, so this is the sheet's own rock uplift rate. Folds grow where it is positive (crust is thickening); their
  crests run parallel to the edge of the thickening zone.
- Rock: high trait is old, stiff crust (craton basement, low erodibility), low trait the sedimentary stack, a high
  volcanic fraction (volc / T) basalt. The three blend over smoothstep ramps whose input carries fractal noise, so the
  borders are soft and irregular.

The coast is free: the start surface is the sheet plus fractal noise on land and sea, the sea is 0 m, and erosion
runs only above it (rivers grade to the shore). 2b_drowned.png raises the sea by drowning_m to flood the lowest
valleys (rias, sounds).

Usage:
  python continuum_slice.py --run <capture dir> --roi <file with the inspector ROI paste> --params <json>
                            --size <pixels on the long side> --out <dir>
The ROI file holds the text the inspector copies (roi_lat=[..] roi_lon=[..] and "(t=N My)"). The params file sets
the erosion (slice_params.json next to this script is the starting point).
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import sys
import time

import astropy.units as u
import numpy as np
from astropy_healpix import HEALPix
from scipy import ndimage

import fastscapelib as fs

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from planet_slice import BASALT, STRATA, hillshade, render, save_png  # noqa: E402

EARTH_RADIUS_KM = 6371.0
T0_KM = 36.0
EPS_KM = 0.5
ELEV_PER_T = 1.0 - 2800.0 / 3300.0
OCEAN_FLOOR_KM = -4.0
# Craton basement: (erodibility multiplier, talus angle deg)
BASEMENT = (0.25, 50.0)


def smoothstep(lo, hi, x):
    t = np.clip((x - lo) / (hi - lo), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def parse_roi(text):
    lat = re.search(r"roi_lat=\[\s*([-\d.]+)\s*,\s*([-\d.]+)\s*\]", text)
    lon = re.search(r"roi_lon=\[\s*([-\d.]+)\s*,\s*([-\d.]+)\s*\]", text)
    t = re.search(r"t=([-\d.]+)\s*My", text)

    if not (lat and lon and t):
        raise SystemExit("ROI text needs roi_lat=[a, b], roi_lon=[c, d] and (t=N My)")

    return (float(lat.group(1)), float(lat.group(2))), (float(lon.group(1)), float(lon.group(2))), float(t.group(1))


def load_frames(run_dir):
    index = json.load(open(os.path.join(run_dir, "raw_frames.json")))
    cells = index["cells"]

    def field(name):
        return np.fromfile(os.path.join(run_dir, name), dtype=np.float32).reshape(-1, cells)

    return index, {k: field(f"{k}_frames.f32") for k in ("T", "volc", "trait", "damage", "edot")}


def patch_lonlat(lat_range, lon_range, size):
    lat_c = 0.5 * (lat_range[0] + lat_range[1])
    lon_c = 0.5 * (lon_range[0] + lon_range[1])
    height_km = math.radians(abs(lat_range[1] - lat_range[0])) * EARTH_RADIUS_KM
    width_km = math.radians(abs(lon_range[1] - lon_range[0])) * EARTH_RADIUS_KM * math.cos(math.radians(lat_c))
    dx_km = max(width_km, height_km) / size
    nx = max(16, int(round(width_km / dx_km)))
    ny = max(16, int(round(height_km / dx_km)))

    # Gnomonic plane around the center: east, north axes, tangent-plane distances in radians
    la, lo = math.radians(lat_c), math.radians(lon_c)
    center = np.array([math.cos(la) * math.cos(lo), math.cos(la) * math.sin(lo), math.sin(la)])
    east = np.cross([0.0, 0.0, 1.0], center)
    east /= np.linalg.norm(east)
    north = np.cross(center, east)
    xs = (np.arange(nx) - 0.5 * (nx - 1)) * dx_km / EARTH_RADIUS_KM
    ys = -(np.arange(ny) - 0.5 * (ny - 1)) * dx_km / EARTH_RADIUS_KM  # row 0 is north
    gx, gy = np.meshgrid(xs, ys)
    d = center + gx[..., None] * east + gy[..., None] * north
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    lat = np.degrees(np.arcsin(np.clip(d[..., 2], -1.0, 1.0)))
    lon = np.degrees(np.arctan2(d[..., 1], d[..., 0]))
    return lat, lon, dx_km * 1000.0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--run", required=True)
    parser.add_argument("--roi", required=True, help="file with the inspector ROI text")
    parser.add_argument("--params", required=True, help="erosion parameters (json)")
    parser.add_argument("--size", type=int, required=True, help="pixels on the long side")
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    prm = json.load(open(args.params))
    lat_range, lon_range, t_roi = parse_roi(open(args.roi).read())
    index, frames = load_frames(args.run)
    times = np.array([f["t_my"] for f in index["frames"]])
    fi = int(np.argmin(np.abs(times - t_roi)))
    prev = fi - 1 if fi > 0 else fi + 1

    if abs(times[fi] - t_roi) > 1.0 or prev >= times.size:
        raise SystemExit(f"raw frames cover {times.min():.1f} to {times.max():.1f} My; need two around {t_roi} My")

    sea_km = index["frames"][fi]["sea_level_km"]
    hp = HEALPix(nside=1 << index["order"], order="nested")
    lat, lon, dx = patch_lonlat(lat_range, lon_range, args.size)
    # astropy-healpix's bilinear weights divide by zero for negative longitudes: wrap into [0, 360)
    lon_q = np.mod(lon, 360.0) * u.deg
    lat_q = lat * u.deg

    def sample(values):
        result = hp.interpolate_bilinear_lonlat(lon_q, lat_q, values.astype(np.float64))

        if not np.all(np.isfinite(result)):
            raise SystemExit("HEALPix sampling returned non-finite values")

        return result

    t_now = frames["T"][fi]
    t_prev = frames["T"][prev]
    land_cells = t_now > EPS_KM
    elev_cells = np.where(land_cells, (t_now - T0_KM) * ELEV_PER_T, OCEAN_FLOOR_KM) - sea_km
    uplift_cells = (t_now - t_prev) / (times[fi] - times[prev]) * ELEV_PER_T  # km/My = mm/yr
    trait_cells = np.where(land_cells, np.clip(frames["trait"][fi] / np.maximum(t_now, 1e-6), -1.0, 1.0), 0.0)
    volc_cells = np.where(land_cells, frames["volc"][fi] / np.maximum(t_now, 1e-6), 0.0)
    damage_cells = np.where(land_cells, frames["damage"][fi] / np.maximum(t_now, 1e-6), 0.0)

    target = sample(elev_cells) * 1000.0
    uplift_mm = sample(np.where(land_cells, uplift_cells, 0.0))
    trait = sample(trait_cells)
    volc_frac = sample(volc_cells)
    damage = sample(damage_cells)
    print(f"t = {times[fi]:.2f} My (uplift from {times[prev]:.2f}), sea level {sea_km:.3f} km, "
          f"patch {target.shape[1]} x {target.shape[0]} at {dx:.0f} m/px, uplift rate "
          f"{uplift_mm.min():.2f} .. {uplift_mm.max():.2f} mm/yr")

    save_png(os.path.join(args.out, "0_sheet.png"), render(target, dx, True))

    # Fields panel: uplift rate (red up, blue down), trait (craton), damage
    def ramp(v, lo, hi):
        return np.clip((v - lo) / (hi - lo), 0.0, 1.0)

    up = ramp(uplift_mm, -1.0, 1.0)
    fields = np.concatenate([
        np.stack([up, 1.0 - np.abs(up - 0.5) * 2.0, 1.0 - up], axis=-1),
        np.repeat(ramp(trait, -1.0, 1.0)[..., None], 3, axis=-1),
        np.stack([ramp(damage, 0.0, 0.45), ramp(damage, 0.15, 0.45) * 0.6, 0.2 * np.ones_like(damage)], axis=-1),
    ], axis=1)
    save_png(os.path.join(args.out, "1_fields_uplift_trait_damage.png"), fields)

    # Folds: crests parallel to the edge of the thickening zone, fading inward from it
    rng = np.random.default_rng(prm["seed"])
    thickening = ndimage.gaussian_filter((uplift_mm > prm["fold_uplift_mm"]).astype(np.float64), 2.0) > 0.5
    dist_m = ndimage.distance_transform_edt(thickening) * dx
    warp = ndimage.gaussian_filter(rng.standard_normal(target.shape), 25.0)
    warp *= 0.35 * prm["fold_wavelength_km"] * 1000.0 / max(np.abs(warp).max(), 1e-9)
    phase = 2.0 * math.pi * (dist_m + warp) / (prm["fold_wavelength_km"] * 1000.0)
    patchy = ndimage.gaussian_filter(rng.standard_normal(target.shape), 40.0)
    patchy = 0.5 + 0.5 * np.clip(patchy / max(np.abs(patchy).max(), 1e-9) * 2.0, -1.0, 1.0)
    fold_env = thickening * np.exp(-dist_m / (prm["fold_reach_km"] * 1000.0)) * patchy
    fold_shape = np.maximum(0.0, np.sin(phase)) ** 1.5
    max_rate = prm["relax_max_mm"] * 1e-3
    tectonic = np.maximum(uplift_mm, 0.0) * 1e-3 * prm["sheet_uplift_gain"]
    fold_rate = prm["fold_gain"] * tectonic * fold_env * fold_shape
    tau_yr = prm["relax_my"] * 1e6
    sheet_land = target > 0.0

    def fbm(largest_km):
        # Gaussian octaves from 1.5 px up to largest_km, amplitude ~ scale^hurst, unit standard deviation
        largest_px = max(2.0, largest_km * 1000.0 / dx)
        field = np.zeros(target.shape)
        sigma = 1.5

        while sigma <= largest_px:
            octave = ndimage.gaussian_filter(rng.standard_normal(target.shape), sigma)
            field += (sigma ** prm["noise_hurst"]) * octave / max(octave.std(), 1e-12)
            sigma *= 2.0

        return field / max(field.std(), 1e-12)

    # Rock: soft, noisy blends between the sedimentary stack, craton basement and basalt
    edge_noise = prm["rock_edge_noise"] * fbm(prm["rock_edge_largest_km"])
    w_craton = smoothstep(prm["craton_trait_lo"], prm["craton_trait_hi"], trait + edge_noise)
    w_basalt = smoothstep(prm["volcanic_lo"], prm["volcanic_hi"], volc_frac + 0.1 * edge_noise)
    thick = np.array([s[0] for s in STRATA])
    tops = np.cumsum(thick)
    period = tops[-1]
    k_mult = np.array([s[1] for s in STRATA])
    talus_deg = np.array([s[2] for s in STRATA])

    def strata_index(h, datum):
        return np.searchsorted(tops, np.mod(h - datum, period), side="right").clip(0, len(STRATA) - 1)

    def blend(sedimentary, basement, basalt):
        wc = w_craton if np.ndim(sedimentary) == 2 else w_craton[..., None]
        wb = w_basalt if np.ndim(sedimentary) == 2 else w_basalt[..., None]
        return (sedimentary * (1.0 - wc) + basement * wc) * (1.0 - wb) + basalt * wb

    # Start surface: the sheet (land lowered to start_fraction), plus fractal noise everywhere, so the coast moves
    # where the sheet's coastal slope is gentle. The sea is 0 m; erosion runs only above it.
    noise = prm["noise_m"] * fbm(prm["noise_largest_km"])
    h = np.where(sheet_land, prm["start_fraction"] * target, target) + noise
    datum = np.zeros_like(h)
    grid = fs.RasterGrid(list(target.shape), [dx, dx], fs.NodeStatus.FIXED_VALUE)
    flow = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.MSTSinkResolver(), fs.MultiFlowRouter(prm["mfd_exp"])])
    spl = fs.SPLEroder(flow, prm["k"] * np.ones(h.shape), 0.5, 1.0, 1e-5)
    diffusion = fs.DiffusionADIEroder(grid, prm["kd"])
    steps = int(round(prm["erosion_my"] * 1e6 / prm["dt_yr"]))
    sigma_px = 0.5 * math.sqrt(4.0 * math.pi * EARTH_RADIUS_KM ** 2 / (12 * 4 ** index["order"])) * 1000.0 / dx
    started = time.perf_counter()

    for step in range(steps):
        above = h > 0.0
        layer = strata_index(h, datum)
        k_field = blend(k_mult[layer], BASEMENT[0], BASALT[1])
        spl.k_coef = np.where(above, prm["k"] * k_field, 0.0)
        # The sheet keeps moving during the erosion run: its elevation changes at its own uplift rate. The surface
        # relaxes up toward that moving target (erosion does the lowering); folds add on top.
        target_now = target + uplift_mm * 1e-3 * prm["sheet_uplift_gain"] * (step * prm["dt_yr"])
        smooth = ndimage.gaussian_filter(h, 2.0 * sigma_px)
        relax = np.where(target_now > 0.0, np.clip((target_now - smooth) / tau_yr, 0.0, max_rate), 0.0)
        uplift = relax + fold_rate
        h = h + uplift * prm["dt_yr"]
        datum = datum + uplift * prm["dt_yr"]
        flow.update_routes(h)
        area = flow.accumulate(1.0)
        eroded = h - spl.erode(h, area, prm["dt_yr"])
        eroded = eroded - diffusion.erode(eroded, prm["dt_yr"])

        # Rivers grade to sea level: land that erosion would cut below 0 m stays at the shore
        h = np.where(above, np.maximum(eroded, 0.5), h)
        limit = np.tan(np.radians(blend(talus_deg[layer], BASEMENT[1], BASALT[2]))) * dx

        for _ in range(2):
            for axis, shift in ((0, 1), (0, -1), (1, 1), (1, -1)):
                excess = np.where(h > 0.0, np.maximum(0.0, h - np.roll(h, shift, axis=axis) - limit), 0.0)
                h = h - 0.25 * excess

        if step % max(1, steps // 10) == 0:
            land_now = h > 0.0
            print(f"  step {step}/{steps}: land {land_now.mean() * 100:.1f}% (sheet {sheet_land.mean() * 100:.1f}%), "
                  f"max {h.max():.0f} m, mean {h[land_now].mean():.0f} m ({time.perf_counter() - started:.1f} s)")

    save_png(os.path.join(args.out, "2_eroded.png"), render(h, dx, True))
    # Drowned view: the sea raised by drowning_m floods the lowest valleys (rias and sounds)
    save_png(os.path.join(args.out, "2b_drowned.png"), render(h - prm["drowning_m"], dx, True))
    layer = strata_index(h, datum)
    palette = np.array([[0.85, 0.70, 0.45], [0.45, 0.42, 0.40], [0.88, 0.86, 0.80],
                        [0.50, 0.36, 0.30], [0.72, 0.68, 0.60], [0.62, 0.52, 0.40]])
    rock = blend(palette[layer], np.array([0.78, 0.58, 0.52]), np.array([0.20, 0.18, 0.20]))
    rock = rock * (0.35 + 0.65 * hillshade(h, dx, 2.0))[..., None]
    rock = np.where((h > 0.0)[..., None], rock, render(h, dx, True))
    save_png(os.path.join(args.out, "3_rock.png"), rock)
    np.save(os.path.join(args.out, "eroded_m.npy"), h.astype(np.float32))
    json.dump({"run": args.run, "t_my": float(times[fi]), "lat": lat_range, "lon": lon_range, "dx_m": dx,
               "params": prm}, open(os.path.join(args.out, "slice.json"), "w"), indent=2)
    print(f"done in {time.perf_counter() - started:.1f} s -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
