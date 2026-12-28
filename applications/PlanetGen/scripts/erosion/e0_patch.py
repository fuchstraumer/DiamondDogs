"""E0 patch input: cut one erosion patch from a PlanetContinuumSphere raw capture (docs/planetgen-gpu-erosion-plan.md, E0).

The patch file (npz) is the fixed input of the erosion reference (e0_reference.py) and, later, of the GPU erosion.
Both read the same file, so their results can be compared.

What it holds (row 0 is north, column 0 is west, dx_m per pixel):
- start_m: the L0 elevation at the frame, metres above the frame's sea level. The elevation law is PlanetView's
  (applications/PlanetView/src/CaptureImport.cpp): Airy isostasy on land, blended into the ocean elevation over
  ocean_blend_km of crust, plus the flexure offset.
- uplift_mm_yr: the change of that elevation between the frame and the frame before it (km/My = mm/yr). Land only.
- k_mult: an erodibility multiplier per pixel from the L0 rock fields: rift damage makes rock weaker, flood basalt
  cover makes it harder. A first guess; the material contract's rock_family replaces it (docs/planetgen-architecture.md,
  LD3).
- ocean: 1 where the start elevation is below sea level. These pixels are the base level and stay fixed.
- lat_deg, lon_deg: the position of each pixel.
- margin_px: the border on each side. The patch is cut larger, eroded whole, and the results are cropped by this
  border, so the fixed patch edges (and the rim they leave) fall outside the kept area.

Resample: bilinear on the HEALPix cells (astropy-healpix), then a Gaussian of half a cell width. Bilinear alone has
kinks at the cell edges, and erosion copies kinks into the drainage. The erosion plan asks for a C1 filter; the
Gaussian is the cheap stand-in.

Usage:
  python e0_patch.py --run <capture dir> --t-my <time> --center <lat,lon> --size-km <width> --px <pixels> --margin <fraction> --out <file.npz>
  python e0_patch.py --run <capture dir> --roi "<inspector ROI text>" --px <pixels> --margin <fraction> --out <file.npz>
  python e0_patch.py --run <capture dir> --t-my <time> --list-uplift <count>
The ROI text is what the continuum inspector copies: roi_lat=[a, b] roi_lon=[c, d] and (t=N My). It sets the
centre, the time and the size (the larger side of the ROI).
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re

import astropy.units as u
import numpy as np
from astropy_healpix import HEALPix
from scipy import ndimage

EARTH_RADIUS_KM = 6371.0
# erodibility: rift damage D = ln(beta) weakens rock up to this factor; full basalt cover hardens it to this factor
DAMAGE_WEAKEST = 2.0
DAMAGE_FULL = 0.5
BASALT_HARDEST = 0.3
BASALT_FULL_KM = 1.0
# Published relative stream-power K defaults by rock_family (docs/PlanetGenRockLayerErosionParameters.md).
# shale_slate sits at the geometric middle of weak shale (3.5) and slate (0.55) -> ~1.4.
FAMILY_K_DEFAULT = {
    "mafic_volcanic": 0.30,
    "felsic_volcanic": 0.40,
    "granitic": 0.25,
    "sandstone": 1.00,
    "shale_slate": 1.40,
    "limestone": 0.55,
    "metamorphic": 0.55,
    "impact_breccia": 2.50,
    "regolith": 3.50,
    "ice_rich": 3.00,
}


def parse_roi(text):
    lat = re.search(r"roi_lat=\[\s*([-\d.]+)\s*,\s*([-\d.]+)\s*\]", text)
    lon = re.search(r"roi_lon=\[\s*([-\d.]+)\s*,\s*([-\d.]+)\s*\]", text)
    t = re.search(r"t=([-\d.]+)\s*My", text)

    if not (lat and lon and t):
        raise SystemExit("ROI text needs roi_lat=[a, b], roi_lon=[c, d] and (t=N My)")

    lat_a, lat_b = float(lat.group(1)), float(lat.group(2))
    lon_a, lon_b = float(lon.group(1)), float(lon.group(2))
    lat_c = 0.5 * (lat_a + lat_b)
    height_km = math.radians(abs(lat_b - lat_a)) * EARTH_RADIUS_KM
    width_km = math.radians(abs(lon_b - lon_a)) * EARTH_RADIUS_KM * math.cos(math.radians(lat_c))
    return lat_c, 0.5 * (lon_a + lon_b), max(height_km, width_km), float(t.group(1))


def read_frame(run_dir, index, name, frame, stride=1):
    if stride == 1:
        data = np.fromfile(os.path.join(run_dir, name), dtype=np.float32).reshape(-1, index["cells"])
    else:
        data = np.fromfile(os.path.join(run_dir, name), dtype=np.float32).reshape(-1, index["cells"], stride)

    return data[frame].astype(np.float64)


def elevation_km(run_dir, index, frame):
    if "elevation_file" in index:
        return read_frame(run_dir, index, index["elevation_file"], frame) - index["frames"][frame]["sea_level_km"]

    law = index["elevation"]
    t = read_frame(run_dir, index, "T_frames.f32", frame)
    airy = (t - law["t0_km"]) * law["elev_per_t"]

    if "ocean_elev_file" in index:
        ocean = read_frame(run_dir, index, index["ocean_elev_file"], frame)
        x = np.clip(t / index["ocean_blend_km"], 0.0, 1.0)
        blend = x * x * (3.0 - 2.0 * x)
        seamount = ocean + t * law["elev_per_t"]
        isostatic = seamount + (airy - seamount) * blend
    else:
        isostatic = np.where(t > law["land_eps_km"], airy, law["ocean_floor_km"])

    if "flexure_offset_file" in index:
        isostatic = isostatic + read_frame(run_dir, index, index["flexure_offset_file"], frame)

    if "dynamic_topo_file" in index:
        isostatic = isostatic + read_frame(run_dir, index, index["dynamic_topo_file"], frame)

    return isostatic - index["frames"][frame]["sea_level_km"]


def patch_basis(lat_c, lon_c):
    la, lo = math.radians(lat_c), math.radians(lon_c)
    center = np.array([math.cos(la) * math.cos(lo), math.cos(la) * math.sin(lo), math.sin(la)])
    east = np.cross([0.0, 0.0, 1.0], center)
    east /= np.linalg.norm(east)
    north = np.cross(center, east)
    return center, east, north


def gnomonic_patch(lat_c, lon_c, size_km, px):
    dx_km = size_km / px
    center, east, north = patch_basis(lat_c, lon_c)
    offsets = (np.arange(px) - 0.5 * (px - 1)) * dx_km / EARTH_RADIUS_KM
    gx, gy = np.meshgrid(offsets, -offsets)
    d = center + gx[..., None] * east + gy[..., None] * north
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    lat = np.degrees(np.arcsin(np.clip(d[..., 2], -1.0, 1.0)))
    lon = np.degrees(np.arctan2(d[..., 1], d[..., 0]))
    return lat, lon, dx_km * 1000.0


def edge_inflow(hp, now_km, lat_c, lon_c, full_km, full_px, context, cell_km):
    """The drainage area (m^2) that enters the patch from outside, per patch pixel (the second ring from the edge).

    A context grid `context` times wider than the patch, on the same gnomonic plane (so plane positions map
    linearly), at half an L0 cell, carries the same elevation. fastscapelib routes it (steepest descent, sinks
    resolved) and accumulates the area. Each context cell outside the patch whose receiver lies inside gives its
    area to the patch pixel at the receiver's position."""
    import fastscapelib as fs

    context_km = full_km * context
    context_px = int(math.ceil(context_km / (0.5 * cell_km)))
    lat, lon, dx_c = gnomonic_patch(lat_c, lon_c, context_km, context_px)
    elevation = hp.interpolate_bilinear_lonlat(np.mod(lon, 360.0) * u.deg, lat * u.deg, now_km) * 1000.0
    grid = fs.RasterGrid([context_px, context_px], [dx_c, dx_c], fs.NodeStatus.FIXED_VALUE)
    flow = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.MSTSinkResolver()])
    flow.update_routes(elevation)
    area = flow.accumulate(1.0).ravel()
    receivers = np.asarray(flow.impl().receivers)[:, 0]

    # plane positions (km from the centre; x east, y north) of every context cell, and the patch footprint
    offsets = (np.arange(context_px) - 0.5 * (context_px - 1)) * (context_km / context_px)
    plane_x, plane_y = np.meshgrid(offsets, -offsets)
    plane_x = plane_x.ravel()
    plane_y = plane_y.ravel()
    half = 0.5 * full_km
    inside = (np.abs(plane_x) <= half) & (np.abs(plane_y) <= half)
    crossing = (~inside) & inside[receivers] & (elevation.ravel() > 0.0)

    inflow = np.zeros((full_px, full_px))
    patch_dx_km = full_km / full_px
    target = receivers[crossing]
    cols = np.clip(np.round(plane_x[target] / patch_dx_km + 0.5 * (full_px - 1)).astype(int), 1, full_px - 2)
    rows = np.clip(np.round(0.5 * (full_px - 1) - plane_y[target] / patch_dx_km).astype(int), 1, full_px - 2)
    np.add.at(inflow, (rows, cols), area[crossing])
    return inflow


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--run", required=True)
    parser.add_argument("--t-my", type=float)
    parser.add_argument("--roi", help="the inspector ROI text (sets centre, size and time)")
    parser.add_argument("--center", help="lat,lon in degrees")
    parser.add_argument("--size-km", type=float)
    parser.add_argument("--px", type=int)
    parser.add_argument("--margin", type=float, help="extra border on each side, as a fraction of --size-km; eroded, then cropped")
    parser.add_argument("--out")
    parser.add_argument("--inflow-context", type=float, help="0, or how many times wider the context grid for edge inflow is (e0_reference.py adds the inflow)")
    parser.add_argument("--list-uplift", type=int, help="print the land cells with the most uplift, then stop")
    args = parser.parse_args()

    if args.roi:
        lat_c, lon_c, args.size_km, args.t_my = parse_roi(args.roi)
        args.center = f"{lat_c},{lon_c}"

    if args.t_my is None:
        raise SystemExit("--t-my or --roi is required")

    index = json.load(open(os.path.join(args.run, "raw_frames.json")))
    times = np.array([f["t_my"] for f in index["frames"]])
    frame = int(np.argmin(np.abs(times - args.t_my)))

    if frame == 0:
        raise SystemExit("the uplift needs a frame before the chosen one")

    hp = HEALPix(nside=1 << index["order"], order="nested")
    now_km = elevation_km(args.run, index, frame)
    before_km = elevation_km(args.run, index, frame - 1)
    land = now_km > 0.0
    uplift_cells = np.where(land, (now_km - before_km) / (times[frame] - times[frame - 1]), 0.0)

    if args.list_uplift:
        best = np.argsort(-uplift_cells)[: args.list_uplift]
        lon, lat = hp.healpix_to_lonlat(best)

        for cell, la, lo in zip(best, lat.to_value(u.deg), lon.to_value(u.deg)):
            print(f"cell {cell}: lat {la:7.2f} lon {lo:8.2f}  uplift {uplift_cells[cell]:.3f} mm/yr  "
                  f"elevation {now_km[cell] * 1000.0:.0f} m")

        return 0

    if not (args.center and args.size_km and args.px and args.out and args.margin is not None and args.inflow_context is not None):
        raise SystemExit("--center (or --roi), --size-km, --px, --margin, --inflow-context and --out are required for a patch")

    lat_c, lon_c = (float(v) for v in args.center.split(","))
    margin_px = int(round(args.margin * args.px))
    full_px = args.px + 2 * margin_px
    lat, lon, dx = gnomonic_patch(lat_c, lon_c, args.size_km * full_px / args.px, full_px)
    # astropy-healpix's bilinear weights fail for negative longitudes: wrap into [0, 360)
    lon_q = np.mod(lon, 360.0) * u.deg
    lat_q = lat * u.deg
    cell_km = math.sqrt(4.0 * math.pi * EARTH_RADIUS_KM ** 2 / index["cells"])
    sigma_px = 0.5 * cell_km * 1000.0 / dx

    def sample(values):
        result = hp.interpolate_bilinear_lonlat(lon_q, lat_q, values)

        if not np.all(np.isfinite(result)):
            raise SystemExit("HEALPix sampling returned non-finite values")

        return ndimage.gaussian_filter(result, sigma_px, mode="nearest")

    damage = read_frame(args.run, index, "damage_frames.f32", frame)
    t = read_frame(args.run, index, "T_frames.f32", frame)
    damage_frac = np.clip(np.where(t > 1e-6, damage / np.maximum(t, 1e-6), 0.0) / DAMAGE_FULL, 0.0, 1.0)
    damage_mult = 1.0 + (DAMAGE_WEAKEST - 1.0) * damage_frac

    if "rock_family_file" in index and "rock_families" in index:
        fams = index["rock_families"]
        rf_cells = read_frame(args.run, index, index["rock_family_file"], frame, stride=len(fams))
        fam_k = np.array([FAMILY_K_DEFAULT.get(f, 1.0) for f in fams], dtype=np.float64)
        w_sum = np.maximum(rf_cells.sum(axis=-1), 1e-6)
        k_cells = (rf_cells @ fam_k) / w_sum * damage_mult
    else:
        fams = None
        rf_cells = None
        k_cells = damage_mult
        if "lip_file" in index:
            lip = read_frame(args.run, index, index["lip_file"], frame)
            k_cells = k_cells * (1.0 + (BASALT_HARDEST - 1.0) * np.clip(lip / BASALT_FULL_KM, 0.0, 1.0))

    start_m = sample(now_km) * 1000.0
    full_km = args.size_km * full_px / args.px
    inflow = (edge_inflow(hp, now_km, lat_c, lon_c, full_km, full_px, args.inflow_context, cell_km)
              if args.inflow_context > 0.0 else np.zeros_like(start_m))
    patch = {
        "start_m": start_m.astype(np.float32),
        "uplift_mm_yr": np.where(start_m > 0.0, sample(uplift_cells), 0.0).astype(np.float32),
        "k_mult": sample(k_cells).astype(np.float32),
        "ocean": (start_m <= 0.0).astype(np.uint8),
        "lat_deg": lat.astype(np.float32),
        "lon_deg": lon.astype(np.float32),
        "dx_m": np.float64(dx),
        "t_my": np.float64(times[frame]),
        "margin_px": np.int64(margin_px),
        "inflow_m2": inflow.astype(np.float32),
        "source": np.array(json.dumps({"run": os.path.abspath(args.run), "frame": frame, "center": [lat_c, lon_c],
                                        "size_km": args.size_km, "px": args.px,
                                        "margin": args.margin, "inflow_context": args.inflow_context})),
    }

    if "fold_shortening_file" in index:
        short_cells = read_frame(args.run, index, index["fold_shortening_file"], frame)
        patch["fold_shortening"] = np.clip(sample(short_cells), 0.05, 1.0).astype(np.float32)

        if "fold_strike_file" in index:
            _, east, north = patch_basis(lat_c, lon_c)
            strike3 = read_frame(args.run, index, index["fold_strike_file"], frame, stride=3)
            sx = strike3 @ east
            sy = strike3 @ north
            s2 = sx * sx + sy * sy
            valid = s2 > 1e-8
            # Nematic (double-angle) averaging weighted by fold strength avoids 180-degree sign-flip cancellation.
            weight = np.where(valid, np.clip(1.0 - short_cells, 0.0, 1.0), 0.0)
            q_cos = np.where(valid, weight * (sx * sx - sy * sy) / np.maximum(s2, 1e-8), 0.0)
            q_sin = np.where(valid, weight * (2.0 * sx * sy) / np.maximum(s2, 1e-8), 0.0)
            q_cos_p = sample(q_cos)
            q_sin_p = sample(q_sin)
            theta = 0.5 * np.arctan2(q_sin_p, q_cos_p)
            patch["fold_strike_east"] = np.cos(theta).astype(np.float32)
            patch["fold_strike_north"] = np.sin(theta).astype(np.float32)
            patch["fold_coherence"] = np.hypot(q_cos_p, q_sin_p).astype(np.float32)

    if rf_cells is not None:
        rf_patch = np.stack([sample(rf_cells[:, i]) for i in range(len(fams))], axis=-1)
        rf_sum = np.maximum(rf_patch.sum(axis=-1, keepdims=True), 1e-6)
        patch["rock_family"] = (np.clip(rf_patch, 0.0, 1.0) / rf_sum).astype(np.float32)
        patch["rock_families"] = np.array(json.dumps(fams))

    for key, out_key in (
        ("resurface_age_file", "resurface_age_my"),
        ("peak_burial_file", "peak_burial_km"),
        ("peak_damage_file", "peak_damage"),
    ):
        if key in index:
            patch[out_key] = sample(read_frame(args.run, index, index[key], frame)).astype(np.float32)

    edot = read_frame(args.run, index, "edot_frames.f32", frame)
    volc = read_frame(args.run, index, "volc_frames.f32", frame)
    lip = read_frame(args.run, index, "lip_frames.f32", frame)
    basin_fill = read_frame(args.run, index, index["basin_fill_file"], frame)
    peak_burial = read_frame(args.run, index, index["peak_burial_file"], frame)
    terrane_cells = read_frame(args.run, index, index["terrane_id_file"], frame)
    patch["edot_per_my"] = sample(edot).astype(np.float32)
    volc_before = read_frame(args.run, index, "volc_frames.f32", frame - 1)
    patch["volc_frac"] = np.clip(sample(volc / np.maximum(t, 1.0)), 0.0, 1.0).astype(np.float32)
    patch["volc_km"] = sample(volc).astype(np.float32)
    patch["volc_growth_km_my"] = sample((volc - volc_before) / (times[frame] - times[frame - 1])).astype(np.float32)
    patch["lip_km"] = sample(lip).astype(np.float32)
    patch["basin_fill_km"] = sample(basin_fill).astype(np.float32)
    patch["exhumation_km"] = sample(np.maximum(peak_burial - t, 0.0)).astype(np.float32)
    # Terrane is a category: take the nearest cell, so that sampling does not blend two terranes.
    patch["terrane_id"] = terrane_cells[hp.lonlat_to_healpix(lon_q, lat_q)].astype(np.float32)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    np.savez_compressed(args.out, **patch)
    up = patch["uplift_mm_yr"]
    print(f"t = {times[frame]:.2f} My, {args.px}^2 (+{margin_px} px margin) at {dx:.0f} m/px, land {100.0 * (1.0 - patch['ocean'].mean()):.1f}%, "
          f"elevation {start_m.min():.0f} .. {start_m.max():.0f} m, uplift {up.min():.3f} .. {up.max():.3f} mm/yr, "
          f"k_mult {patch['k_mult'].min():.2f} .. {patch['k_mult'].max():.2f}, inflow {inflow.sum() / 1e6:.0f} km^2 at {np.count_nonzero(inflow)} px -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
