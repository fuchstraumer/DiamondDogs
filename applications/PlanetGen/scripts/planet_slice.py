"""Visual slice prototype (board thread D1): one .pghp region -> a regional erosion patch with a strata stack.

An offline throwaway experiment. It answers one question: does a regional erosion layer (L1) with layered rock make
the terrain look richer than our coarse tectonic field alone? It is not a port of any paper. The ideas come from:

- Cordonnier et al. 2018, "Sculpting Mountains: Interactive Terrain Modeling Based on Subsurface Geology": a stack of
  rock layers with alternating erodibility and talus angle, and folds with crests parallel to the plate boundary.
- Braun and Willett 2013 / Cordonnier et al. 2016: implicit stream power erosion with uplift.
- The stream power solver, flow routing and hillslope diffusion are fastscapelib (Bovy, Braun et al., GPL-3.0),
  used as a library (pip install fastscapelib). Python 3.13 has wheels; Python 3.15 does not yet.

Steps:
1. Gnomonic patch around a center point. Each pixel samples its nearest HEALPix cell (a vectorized copy of
   HealpixVecToPix), then a Gaussian blur of about half a cell hides the cell shapes. This is the "coarse" target.
2. Uplift from the target elevation, plus fold uplift on Andean and Himalayan cells. The fold phase is the distance to
   the nearest plate boundary, so the fold crests are parallel to the boundary.
3. Strata: the rock at a point is set by its height above a datum that moves with the uplift and the folds. Each
   layer has its own erodibility. Volcanic cells are uniform basalt.
4. Stream power + hillslope diffusion + a talus limit per layer, for a few My. Ocean cells are base level.
5. PNGs: the nearest-cell field, the coarse target, the eroded patch, and the exposed strata.
"""

from __future__ import annotations

import argparse
import math
import os
import sys
import time

import numpy as np
from scipy import ndimage

import fastscapelib as fs

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from planet_healpix_analysis import load_pghp  # noqa: E402

EARTH_RADIUS_KM = 6370.0
OROGENY_ANDEAN = 1
OROGENY_HIMALAYAN = 2
OROGENY_ISLAND_ARC = 3
OROGENY_VOLCANIC = 4

# Strata stack, bottom to top, repeated with depth: (thickness m, erodibility multiplier, talus angle deg)
STRATA = [
    (350.0, 1.00, 38.0),   # sandstone
    (180.0, 2.20, 28.0),   # shale
    (420.0, 0.30, 55.0),   # limestone
    (150.0, 2.50, 26.0),   # mudstone
    (300.0, 0.55, 45.0),   # dolomite
    (220.0, 1.60, 32.0),   # siltstone
]
BASALT = (1.0, 0.45, 50.0)


def spread_bits(v: np.ndarray) -> np.ndarray:
    v = v.astype(np.uint64)
    v = (v | (v << np.uint64(8))) & np.uint64(0x00FF00FF)
    v = (v | (v << np.uint64(4))) & np.uint64(0x0F0F0F0F)
    v = (v | (v << np.uint64(2))) & np.uint64(0x33333333)
    v = (v | (v << np.uint64(1))) & np.uint64(0x55555555)
    return v


def vec_to_pix(d: np.ndarray, order: int) -> np.ndarray:
    """Vectorized HealpixVecToPix (the same branches as planet_inspector.healpix_vec_to_pix)."""
    side = 1 << order
    max_coord = side - 1
    dx, dy, dz = d[..., 0], d[..., 1], d[..., 2]
    abs_z = np.abs(dz)
    phi = np.arctan2(dy, dx)
    phi = np.where(phi < 0.0, phi + 2.0 * math.pi, phi)
    quarter = np.minimum(phi * (2.0 / math.pi), 3.9999995)

    belt_along = side * (0.5 + quarter)
    belt_across = side * dz * 0.75
    desc = (belt_along - belt_across).astype(np.int64)
    asc = (belt_along + belt_across).astype(np.int64)
    desc_band = desc >> order
    asc_band = asc >> order
    eq_face = np.where(desc_band == asc_band, desc_band | 4, np.where(desc_band < asc_band, desc_band, asc_band + 8))
    eq_x = asc & max_coord
    eq_y = side - (desc & max_coord) - 1

    quadrant = np.minimum(quarter.astype(np.int64), 3)
    q_frac = quarter - quadrant
    one_minus = (dx * dx + dy * dy) / (1.0 + abs_z)
    radial = side * np.sqrt(np.maximum(0.0, 3.0 * one_minus))
    cw = np.minimum((q_frac * radial).astype(np.int64), max_coord)
    ccw = np.minimum(((1.0 - q_frac) * radial).astype(np.int64), max_coord)
    north = dz >= 0.0
    cap_face = np.where(north, quadrant, quadrant + 8)
    cap_x = np.where(north, side - ccw - 1, cw)
    cap_y = np.where(north, side - cw - 1, ccw)

    equatorial = abs_z <= 2.0 / 3.0 + 1.0e-11
    face = np.where(equatorial, eq_face, cap_face).astype(np.uint64)
    fx = np.where(equatorial, eq_x, cap_x)
    fy = np.where(equatorial, eq_y, cap_y)
    return (face << np.uint64(2 * order)) | spread_bits(fx) | (spread_bits(fy) << np.uint64(1))


def lat_lon_to_vec(lat_deg: float, lon_deg: float) -> np.ndarray:
    lat = math.radians(lat_deg)
    lon = math.radians(lon_deg)
    return np.array([math.cos(lat) * math.cos(lon), math.cos(lat) * math.sin(lon), math.sin(lat)])


def gnomonic_directions(lat_deg: float, lon_deg: float, span_km: float, size: int) -> np.ndarray:
    center = lat_lon_to_vec(lat_deg, lon_deg)
    east = np.cross(np.array([0.0, 0.0, 1.0]), center)
    east /= np.linalg.norm(east)
    north = np.cross(center, east)
    half = 0.5 * span_km / EARTH_RADIUS_KM
    t = np.linspace(-half, half, size)
    u, v = np.meshgrid(t, -t)  # row 0 is north
    d = center[None, None, :] + u[..., None] * east[None, None, :] + v[..., None] * north[None, None, :]
    return d / np.linalg.norm(d, axis=-1, keepdims=True)


def hillshade(z: np.ndarray, dx: float, exaggeration: float) -> np.ndarray:
    gy, gx = np.gradient(z * exaggeration, dx)
    az, alt = math.radians(315.0), math.radians(40.0)
    lx, ly, lz = math.cos(alt) * math.sin(az), math.cos(alt) * math.cos(az), math.sin(alt)
    n = np.sqrt(gx * gx + gy * gy + 1.0)
    return np.clip((-gx * lx + gy * ly + lz) / n, 0.0, 1.0)


def elevation_colors(z_m: np.ndarray) -> np.ndarray:
    land_stops = np.array([0.0, 200.0, 800.0, 1800.0, 3000.0, 4500.0])
    land_rgb = np.array([[0.36, 0.52, 0.30], [0.50, 0.60, 0.34], [0.66, 0.62, 0.42],
                         [0.58, 0.48, 0.36], [0.62, 0.60, 0.58], [0.95, 0.95, 0.96]])
    sea_stops = np.array([-6000.0, -3000.0, -500.0, 0.0])
    sea_rgb = np.array([[0.06, 0.10, 0.28], [0.10, 0.20, 0.45], [0.20, 0.42, 0.62], [0.42, 0.64, 0.74]])
    rgb = np.empty(z_m.shape + (3,))

    for channel in range(3):
        land = np.interp(z_m, land_stops, land_rgb[:, channel])
        sea = np.interp(z_m, sea_stops, sea_rgb[:, channel])
        rgb[..., channel] = np.where(z_m > 0.0, land, sea)

    return rgb


def save_png(path: str, rgb: np.ndarray) -> None:
    import matplotlib.image as mpimg
    mpimg.imsave(path, np.clip(rgb, 0.0, 1.0))


def render(z_m: np.ndarray, dx: float, land_only_shade: bool) -> np.ndarray:
    shade = hillshade(z_m, dx, 2.0)
    rgb = elevation_colors(z_m)
    mix = 0.35 + 0.65 * shade

    if land_only_shade:
        mix = np.where(z_m > 0.0, mix, 0.85 + 0.15 * shade)

    return rgb * mix[..., None]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("pghp")
    parser.add_argument("--lat", type=float, required=True)
    parser.add_argument("--lon", type=float, required=True)
    parser.add_argument("--span-km", type=float, required=True)
    parser.add_argument("--size", type=int, required=True)
    parser.add_argument("--my", type=float, required=True, help="simulated time in My")
    parser.add_argument("--dt-yr", type=float, required=True)
    parser.add_argument("--k", type=float, required=True, help="stream power K for multiplier 1 (m^0 / yr, m=0.5 n=1)")
    parser.add_argument("--uplift-mm", type=float, required=True, help="uplift rate at the coarse peak (mm/yr)")
    parser.add_argument("--fold-wavelength-km", type=float, required=True)
    parser.add_argument("--fold-reach-km", type=float, required=True, help="e-folding distance of folds from the boundary")
    parser.add_argument("--relax-my", type=float, required=True, help="time for uplift to pull toward the coarse target")
    parser.add_argument("--kd", type=float, required=True, help="hillslope diffusion (m^2/yr)")
    parser.add_argument("--mfd-exp", type=float, required=True, help="multiple flow direction slope exponent")
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    header, cells = load_pghp(args.pghp)
    order = header["order"]
    size = args.size
    dx = args.span_km * 1000.0 / (size - 1)
    print(f"order {order}, t={header['time_my']} My, patch {size}^2 at {dx:.0f} m/px")

    # 1. Sample the nearest cell, then hide the cell shapes.
    pix = vec_to_pix(gnomonic_directions(args.lat, args.lon, args.span_km, size), order).astype(np.int64)
    cell_m = cells["elevation_km"][pix].astype(np.float64) * 1000.0
    plate = cells["owner_plate"][pix]
    orogeny = cells["orogeny"][pix]
    cell_km = math.sqrt(4.0 * math.pi * EARTH_RADIUS_KM ** 2 / (12 * 4 ** order))
    sigma_px = 0.5 * cell_km * 1000.0 / dx
    target = ndimage.gaussian_filter(cell_m, sigma_px)
    save_png(os.path.join(args.out, "0_cells.png"), render(cell_m, dx, True))
    save_png(os.path.join(args.out, "1_coarse.png"), render(target, dx, True))

    # 2. Uplift and folds. Fold crests run parallel to the nearest plate boundary.
    boundary = np.zeros(plate.shape, dtype=bool)
    boundary[:, 1:] |= plate[:, 1:] != plate[:, :-1]
    boundary[1:, :] |= plate[1:, :] != plate[:-1, :]
    dist_m = ndimage.distance_transform_edt(~boundary) * dx
    rng = np.random.default_rng(7)
    warp = ndimage.gaussian_filter(rng.standard_normal(plate.shape), 25.0)
    warp *= 0.35 * args.fold_wavelength_km * 1000.0 / max(np.abs(warp).max(), 1e-9)
    phase = 2.0 * math.pi * (dist_m + warp) / (args.fold_wavelength_km * 1000.0)
    compressional = np.isin(orogeny, [OROGENY_ANDEAN, OROGENY_HIMALAYAN]).astype(np.float64)
    compressional = ndimage.gaussian_filter(compressional, sigma_px)
    fold_shape = np.maximum(0.0, np.sin(phase)) ** 1.5

    # Folds fade with distance from the boundary and vary along it, so they do not tile the whole orogen.
    patchy = ndimage.gaussian_filter(rng.standard_normal(plate.shape), 40.0)
    patchy = 0.5 + 0.5 * np.clip(patchy / max(np.abs(patchy).max(), 1e-9) * 2.0, -1.0, 1.0)
    fold_env = compressional * np.exp(-dist_m / (args.fold_reach_km * 1000.0)) * patchy
    volcanic = ndimage.gaussian_filter((orogeny == OROGENY_VOLCANIC).astype(np.float64), sigma_px) > 0.5

    # Uplift pulls the smoothed surface toward the coarse target (L1 is slaved to L0), capped at --uplift-mm.
    # Folds add uplift on top, and move the strata datum with them.
    land = target > 0.0
    max_rate = args.uplift_mm * 1e-3
    fold_rate = 0.6 * max_rate * fold_env * fold_shape
    tau_yr = args.relax_my * 1e6

    # 3. Strata lookup tables (one period of the stack).
    thick = np.array([s[0] for s in STRATA])
    tops = np.cumsum(thick)
    period = tops[-1]
    k_mult = np.array([s[1] for s in STRATA])
    talus = np.tan(np.radians(np.array([s[2] for s in STRATA])))

    def strata_index(h: np.ndarray, datum: np.ndarray) -> np.ndarray:
        coord = np.mod(h - datum, period)
        return np.searchsorted(tops, coord, side="right").clip(0, len(STRATA) - 1)

    # 4. Erosion. Ocean is base level at 0 m; land starts at 40 % of the target plus a little noise.
    grid = fs.RasterGrid([size, size], [dx, dx], fs.NodeStatus.FIXED_VALUE)
    # Multiple flow directions after the sinks are resolved: D8 alone combs slopes into straight parallel channels.
    flow = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.MSTSinkResolver(), fs.MultiFlowRouter(args.mfd_exp)])

    # Start noise at several scales, so the first channels follow broad undulations and not single pixels.
    noise = np.zeros(plate.shape)

    for sigma, amplitude in ((3.0, 20.0), (10.0, 60.0), (30.0, 120.0)):
        octave = ndimage.gaussian_filter(rng.standard_normal(plate.shape), sigma)
        noise += amplitude * octave / max(np.abs(octave).max(), 1e-9)

    # The sea is base level. It slopes down away from the land by 1 cm per pixel, so multiple flow directions never
    # see a flat (zero slope in every direction gives 0/0 flow weights).
    sea = -1.0 - 0.01 * ndimage.distance_transform_edt(~land)
    h = np.where(land, 0.4 * target + noise, sea)
    datum = np.zeros_like(h)
    spl = fs.SPLEroder(flow, args.k * np.ones(h.shape), 0.5, 1.0, 1e-5)
    diffusion = fs.DiffusionADIEroder(grid, args.kd)
    steps = int(round(args.my * 1e6 / args.dt_yr))
    started = time.perf_counter()

    for step in range(steps):
        layer = strata_index(h, datum)
        k_field = args.k * np.where(volcanic, BASALT[1], k_mult[layer])
        spl.k_coef = np.where(land, k_field, 0.0)
        smooth = ndimage.gaussian_filter(h, 2.0 * sigma_px)
        uplift = np.where(land, np.clip((target - smooth) / tau_yr, 0.0, max_rate), 0.0) + fold_rate
        h = np.where(land, h + uplift * args.dt_yr, sea)
        datum = datum + uplift * args.dt_yr
        flow.update_routes(h)
        area = flow.accumulate(1.0)
        h = h - spl.erode(h, area, args.dt_yr)
        h = h - diffusion.erode(h, args.dt_yr)

        # Talus: clamp slopes steeper than the exposed layer allows (a few relaxation sweeps).
        limit = np.where(volcanic, math.tan(math.radians(BASALT[2])), talus[layer]) * dx

        for _ in range(2):
            for axis, shift in ((0, 1), (0, -1), (1, 1), (1, -1)):
                neighbor = np.roll(h, shift, axis=axis)
                excess = np.maximum(0.0, h - neighbor - limit)
                h = h - 0.25 * excess

        h = np.where(land, np.maximum(h, 1.0), sea)

        if step % max(1, steps // 10) == 0:
            print(f"  step {step}/{steps}: land max {h.max():.0f} m, mean {h[land].mean():.0f} m "
                  f"({time.perf_counter() - started:.1f} s)")

    final = np.where(land, h, target)
    save_png(os.path.join(args.out, "2_eroded.png"), render(final, dx, True))

    layer = strata_index(h, datum)
    palette = np.array([[0.85, 0.70, 0.45], [0.45, 0.42, 0.40], [0.88, 0.86, 0.80],
                        [0.50, 0.36, 0.30], [0.72, 0.68, 0.60], [0.62, 0.52, 0.40]])
    strata_rgb = np.where(volcanic[..., None], np.array([0.20, 0.18, 0.20]), palette[layer])
    strata_rgb *= (0.35 + 0.65 * hillshade(h, dx, 2.0))[..., None]
    strata_rgb = np.where(land[..., None], strata_rgb, render(target, dx, True))
    save_png(os.path.join(args.out, "3_strata.png"), strata_rgb)
    np.save(os.path.join(args.out, "eroded_m.npy"), final.astype(np.float32))
    print(f"done in {time.perf_counter() - started:.1f} s -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
