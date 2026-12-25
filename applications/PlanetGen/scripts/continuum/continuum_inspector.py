"""Local dark-theme browser inspector for PlanetContinuumSphere captures.

Usage:
    python applications/PlanetGen/scripts/continuum/continuum_inspector.py [captures_root] [--port 8766] [--no-browser]

Features:
    - Auto-discovers continuum capture runs containing sheet_NNN_MMMmy.png and/or summary.json
    - Serves individual 3x2 sheet PNGs with immutable caching (client crops all 6 layers with zero extra requests)
    - Supports both intra-run layer wipe (e.g. Atlas vs Strain) and cross-run wipe (e.g. Run A vs Run B)
    - Live /api/probe for exact (lat, lon) -> nested HEALPix cell index (HEALPix.slang) and raw .f32 field readback
    - Threaded HTTP server with Range requests for MP4 playback
"""

from __future__ import annotations

import argparse
import functools
import http.server
import io
import json
import math
import mimetypes
import os
import re
import socketserver
import struct
import sys
import threading
import urllib.parse
import webbrowser
from collections import OrderedDict
from typing import Any, NamedTuple

import numpy as np
from PIL import Image

TWO_PI = 2.0 * math.pi
HALF_PI = 0.5 * math.pi
INV_HALF_PI = 1.0 / HALF_PI

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
HTML_PATH = os.path.join(SCRIPT_DIR, "continuum_inspector.html")

_SHEET_RE = re.compile(r"^sheet_(?P<idx>\d{3,6})_(?P<my>\d+)my\.png$", re.IGNORECASE)


def _spread_bits_16(v: int) -> int:
    v &= 0xFFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def _wrap_longitude(lon: float) -> float:
    return lon - TWO_PI * math.floor((lon + math.pi) / TWO_PI)


def equirect_uv_to_sphere(u: float, v: float) -> tuple[float, float, float, float, float]:
    """Equirectangular UV in [0, 1]^2 -> (x, y, z, lat_rad, lon_rad)."""
    lon = _wrap_longitude((u - 0.5) * TWO_PI)
    lat = (0.5 - v) * math.pi
    cl = math.cos(lat)
    return cl * math.cos(lon), cl * math.sin(lon), math.sin(lat), lat, lon


def healpix_vec_to_pix(dx: float, dy: float, dz: float, order: int) -> int:
    """Exact transcription of HealpixVecToPix from HEALPix.slang."""
    side = 1 << order
    max_coord = side - 1
    abs_z = abs(dz)

    phi = math.atan2(dy, dx)
    if phi < 0.0:
        phi += TWO_PI

    quarter_turns = min(phi * INV_HALF_PI, 3.9999995)

    if abs_z <= 2.0 / 3.0 + 1.0e-11:
        belt_along = float(side) * (0.5 + quarter_turns)
        belt_across = float(side) * dz * 0.75
        diag_desc = int(belt_along - belt_across)
        diag_asc = int(belt_along + belt_across)
        desc_band = diag_desc >> order
        asc_band = diag_asc >> order

        if desc_band == asc_band:
            base_face = desc_band | 4
        elif desc_band < asc_band:
            base_face = desc_band
        else:
            base_face = asc_band + 8

        face_x = diag_asc & max_coord
        face_y = side - (diag_desc & max_coord) - 1
    else:
        quadrant = min(int(quarter_turns), 3)
        q_frac = quarter_turns - float(quadrant)
        one_minus_abs_z = (dx * dx + dy * dy) / (1.0 + abs_z)
        radial_pix = float(side) * math.sqrt(max(0.0, 3.0 * one_minus_abs_z))
        cw = min(int(q_frac * radial_pix), max_coord)
        ccw = min(int((1.0 - q_frac) * radial_pix), max_coord)

        if dz >= 0.0:
            base_face = quadrant
            face_x = side - ccw - 1
            face_y = side - cw - 1
        else:
            base_face = quadrant + 8
            face_x = cw
            face_y = ccw

    return (base_face << (2 * order)) | _spread_bits_16(face_x) | (_spread_bits_16(face_y) << 1)


def _read_png_dimensions(path: str) -> tuple[int, int]:
    """Read PNG width/height from the IHDR header without loading pixel data."""
    try:
        with open(path, "rb") as f:
            sig = f.read(24)
            if len(sig) == 24 and sig[:8] == b"\x89PNG\r\n\x1a\n" and sig[12:16] == b"IHDR":
                w = int.from_bytes(sig[16:20], "big")
                h = int.from_bytes(sig[20:24], "big")
                return w, h
    except OSError:
        pass
    return 2304, 768


_LUT_LOCK = threading.Lock()
_LUT_CACHE: dict[tuple[int, int, int], np.ndarray] = {}

ROCK_FAMILY_NAMES = (
    "mafic_volcanic",
    "felsic_volcanic",
    "granitic",
    "sandstone",
    "shale_slate",
    "limestone",
    "metamorphic",
    "impact_breccia",
    "regolith",
    "ice_rich",
)

ROCK_FAMILY_RGB = np.array(
    [
        [62, 68, 82],     # 0: mafic_volcanic (basalt charcoal)
        [218, 120, 104],  # 1: felsic_volcanic (arc coral)
        [218, 156, 170],  # 2: granitic (craton rose)
        [216, 184, 114],  # 3: sandstone (tan)
        [118, 138, 104],  # 4: shale_slate (olive)
        [208, 202, 184],  # 5: limestone (cream)
        [144, 106, 174],  # 6: metamorphic (violet)
        [168, 122, 86],   # 7: impact_breccia (ochre-brown)
        [182, 168, 136],  # 8: regolith (dusty buff)
        [142, 212, 238],  # 9: ice_rich (glacial cyan)
    ],
    dtype=np.uint8,
)

# Gaea SatMap-inspired absolute-elevation palette (metres above sea level, 0..6000 m).
# Separates lowland shifts (0..1450 m) and high alpine peaks (2700..6000+ m) cleanly.
SATMAP_LAND_STOPS_M = np.array(
    [0.0, 150.0, 450.0, 900.0, 1450.0, 2000.0, 2700.0, 3400.0, 4100.0, 4800.0, 6000.0],
    dtype=np.float32,
)
SATMAP_LAND_RGB = np.array(
    [
        [0.10, 0.27, 0.14],  # 0 m: deep coastal emerald
        [0.16, 0.35, 0.16],  # 150 m: rich lowland verdant green
        [0.29, 0.43, 0.21],  # 450 m: sunlit meadow / olive green
        [0.48, 0.50, 0.26],  # 900 m: warm dry grass / foothills
        [0.62, 0.54, 0.34],  # 1450 m: arid steppe / ochre upland
        [0.54, 0.49, 0.39],  # 2000 m: subalpine sage / buff scree
        [0.46, 0.45, 0.44],  # 2700 m: cool alpine lichen / grey scree
        [0.36, 0.37, 0.40],  # 3400 m: high alpine slate
        [0.74, 0.77, 0.81],  # 4100 m: snowline transition
        [0.95, 0.96, 0.98],  # 4800 m: permanent snow
        [0.82, 0.90, 0.99],  # 6000 m+: glacial high peak blue-white
    ],
    dtype=np.float32,
)
SATMAP_ROCK_STOPS_M = np.array([0.0, 800.0, 1800.0, 3000.0, 4500.0], dtype=np.float32)
SATMAP_ROCK_RGB = np.array(
    [
        [0.46, 0.41, 0.35],  # warm lowland sandstone/cliff
        [0.44, 0.42, 0.40],  # mid-elevation grey-brown rock
        [0.35, 0.36, 0.39],  # cool slate grey
        [0.24, 0.25, 0.28],  # dark basalt / granite peaks
        [0.28, 0.29, 0.33],  # exposed alpine cliff above snowline
    ],
    dtype=np.float32,
)
SATMAP_SEA_STOPS_M = np.array([-6500.0, -4000.0, -2200.0, -800.0, -200.0, 0.0], dtype=np.float32)
SATMAP_SEA_RGB = np.array(
    [
        [0.03, 0.08, 0.18],  # -6500 m: abyssal trench
        [0.05, 0.14, 0.28],  # -4000 m: abyssal plain
        [0.08, 0.22, 0.40],  # -2200 m: mid-ocean ridge / rise
        [0.13, 0.34, 0.52],  # -800 m: continental slope
        [0.22, 0.52, 0.64],  # -200 m: continental shelf
        [0.32, 0.64, 0.72],  # 0 m: coastal shallows
    ],
    dtype=np.float32,
)


def _smoothstep_np(edge0: float, edge1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - edge0) / max(edge1 - edge0, 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _box_blur_equirect(arr: np.ndarray, radius: int = 2) -> np.ndarray:
    """Fast separable box blur with periodic longitude wrap and clamped poles."""
    k = 2 * radius + 1
    out_x = np.zeros_like(arr, dtype=np.float32)
    for d in range(-radius, radius + 1):
        out_x += np.roll(arr, d, axis=1)
    out_x /= float(k)
    padded = np.pad(out_x, ((radius, radius), (0, 0)), mode="edge")
    out_y = np.zeros_like(arr, dtype=np.float32)
    h = arr.shape[0]
    for d in range(k):
        out_y += padded[d : d + h, :]
    return out_y / float(k)


def _compute_elevation_m(
    raw_fields: dict[str, np.ndarray],
    raw_meta: dict[str, Any] | None,
    frame_idx: int,
    pix: np.ndarray | int,
) -> np.ndarray | float:
    """Exact elevation in metres above per-frame sea level (matches Visual.slang & raw_frames.json)."""
    elev_cfg = (raw_meta or {}).get("elevation") or {}
    t0_km = float(elev_cfg.get("t0_km", 36.0))
    elev_per_t = float(elev_cfg.get("elev_per_t", 1.0 - 2800.0 / 3300.0))
    ocean_floor_km = float(elev_cfg.get("ocean_floor_km", -4.0))
    ocean_blend_km = float((raw_meta or {}).get("ocean_blend_km", 20.0))

    sea_level_km = -0.5
    frames_meta = (raw_meta or {}).get("frames")
    if isinstance(frames_meta, list) and frames_meta:
        fm_idx = max(0, min(frame_idx, len(frames_meta) - 1))
        sea_level_km = float(frames_meta[fm_idx].get("sea_level_km", -0.5))

    if "elevation_km" in raw_fields:
        el_arr = raw_fields["elevation_km"]
        fi_el = max(0, min(frame_idx, el_arr.shape[0] - 1))
        elev_km = el_arr[fi_el][pix].astype(np.float32) if isinstance(pix, np.ndarray) else float(el_arr[fi_el, pix])
        return (elev_km - sea_level_km) * 1000.0

    t_arr = raw_fields["thickness_km"]
    fi_t = max(0, min(frame_idx, t_arr.shape[0] - 1))
    t_val = t_arr[fi_t][pix].astype(np.float32) if isinstance(pix, np.ndarray) else float(t_arr[fi_t, pix])

    if "ocean_elev_km" in raw_fields:
        oe_arr = raw_fields["ocean_elev_km"]
        fi_oe = max(0, min(frame_idx, oe_arr.shape[0] - 1))
        ocean_elev = oe_arr[fi_oe][pix].astype(np.float32) if isinstance(pix, np.ndarray) else float(oe_arr[fi_oe, pix])
    else:
        ocean_elev = ocean_floor_km

    airy_elev = (t_val - t0_km) * elev_per_t
    seamount_elev = ocean_elev + t_val * elev_per_t
    if isinstance(pix, np.ndarray):
        blend = _smoothstep_np(0.0, ocean_blend_km, t_val)
    else:
        u = max(0.0, min(1.0, t_val / max(ocean_blend_km, 1e-6)))
        blend = u * u * (3.0 - 2.0 * u)
    elev_km = seamount_elev * (1.0 - blend) + airy_elev * blend

    if "flexure_offset_km" in raw_fields:
        fl_arr = raw_fields["flexure_offset_km"]
        fi_fl = max(0, min(frame_idx, fl_arr.shape[0] - 1))
        elev_km = elev_km + (fl_arr[fi_fl][pix].astype(np.float32) if isinstance(pix, np.ndarray) else float(fl_arr[fi_fl, pix]))
    if "dynamic_topo_km" in raw_fields:
        dt_arr = raw_fields["dynamic_topo_km"]
        fi_dt = max(0, min(frame_idx, dt_arr.shape[0] - 1))
        elev_km = elev_km + (dt_arr[fi_dt][pix].astype(np.float32) if isinstance(pix, np.ndarray) else float(dt_arr[fi_dt, pix]))

    return (elev_km - sea_level_km) * 1000.0


def _render_satmap_rgb(h_m: np.ndarray) -> np.ndarray:
    """Gaea SatMap-inspired planetary relief renderer: multi-stop hypsometry + slope rock + curvature AO + dual light."""
    h, w = h_m.shape
    ocean = h_m < 0.0

    # Spherical pixel spacing (Earth-scale equirectangular) for consistent hillshade across latitudes
    earth_r_m = 6371000.0
    dy_m = (math.pi * earth_r_m) / float(h)
    v_lat = (np.arange(h, dtype=np.float32) + 0.5) / float(h)
    cos_lat = np.maximum(np.cos((0.5 - v_lat) * math.pi), 0.25)[:, None]
    dx_m = ((TWO_PI * earth_r_m) / float(w)) * cos_lat

    # Central differences with periodic longitude wrap
    dh_dx = (np.roll(h_m, -1, axis=1) - np.roll(h_m, 1, axis=1)) / (2.0 * dx_m)
    dh_dy = np.zeros_like(h_m, dtype=np.float32)
    dh_dy[1:-1, :] = (h_m[2:, :] - h_m[:-2, :]) / (2.0 * dy_m)
    dh_dy[0, :] = (h_m[1, :] - h_m[0, :]) / dy_m
    dh_dy[-1, :] = (h_m[-1, :] - h_m[-2, :]) / dy_m

    # Vertical exaggeration for planetary-scale (~25-50 km/cell) relief readability
    z_exag = 12.0
    gx = dh_dx * z_exag
    gy = dh_dy * z_exag
    slope_deg = np.degrees(np.arctan(np.hypot(gx, gy)))

    # Land vegetation/elevation ramp (0..6000 m)
    hl = np.clip(h_m, SATMAP_LAND_STOPS_M[0], SATMAP_LAND_STOPS_M[-1])
    veg = np.stack([np.interp(hl, SATMAP_LAND_STOPS_M, SATMAP_LAND_RGB[:, c]) for c in range(3)], axis=-1).astype(np.float32)

    # Steep slopes expose bare rock; above snowline very steep cliffs shed snow
    hr = np.clip(h_m, SATMAP_ROCK_STOPS_M[0], SATMAP_ROCK_STOPS_M[-1])
    rock = np.stack([np.interp(hr, SATMAP_ROCK_STOPS_M, SATMAP_ROCK_RGB[:, c]) for c in range(3)], axis=-1).astype(np.float32)
    rock_blend = _smoothstep_np(10.0, 28.0, slope_deg)
    snow_shed = _smoothstep_np(3600.0, 4400.0, h_m) * _smoothstep_np(24.0, 42.0, slope_deg)
    land_albedo = veg * (1.0 - rock_blend[..., None]) + rock * rock_blend[..., None]
    land_albedo = land_albedo * (1.0 - snow_shed[..., None]) + rock * snow_shed[..., None]

    # Ocean bathymetry ramp (-6500..0 m)
    hs = np.clip(h_m, SATMAP_SEA_STOPS_M[0], SATMAP_SEA_STOPS_M[-1])
    sea_albedo = np.stack([np.interp(hs, SATMAP_SEA_STOPS_M, SATMAP_SEA_RGB[:, c]) for c in range(3)], axis=-1).astype(np.float32)

    # Local curvature AO (brightens ridges, subtly darkens troughs & foreland moats)
    smooth_land = _box_blur_equirect(np.where(ocean, 0.0, h_m), radius=2)
    curv = np.clip((h_m - smooth_land) / 450.0, -1.0, 1.0)
    ao = np.where(ocean, 1.0, 1.0 + 0.15 * curv)

    # Dual-light hillshade: warm NW key sun + cool SE sky fill
    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + 1.0)
    nx = -gx * inv_len
    ny = -gy * inv_len
    nz = inv_len

    sun = np.array([-0.55, 0.55, 0.62], dtype=np.float32)
    sun /= np.linalg.norm(sun)
    fill = np.array([0.50, -0.45, 0.74], dtype=np.float32)
    fill /= np.linalg.norm(fill)

    ndotl = np.clip(nx * sun[0] + ny * sun[1] + nz * sun[2], 0.0, 1.0)
    fdotl = np.clip(nx * fill[0] + ny * fill[1] + nz * fill[2], 0.0, 1.0)

    land_light = (
        ndotl[..., None] * np.array([1.05, 1.00, 0.92], dtype=np.float32) * 0.78
        + fdotl[..., None] * np.array([0.75, 0.85, 1.02], dtype=np.float32) * 0.28
        + 0.10
    ) * ao[..., None]

    # Gentler bathymetric shading so trenches and mid-ocean ridges read cleanly
    sea_light = 0.72 + 0.35 * ndotl[..., None]
    col = np.where(ocean[..., None], sea_albedo * sea_light, land_albedo * land_light)
    return (np.clip(col, 0.0, 1.0) * 255.0).astype(np.uint8)


def _spread_bits_16_vec(v: np.ndarray) -> np.ndarray:
    v = v.astype(np.int32) & 0xFFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def get_equirect_lut(order: int, w: int, h: int) -> np.ndarray:
    key = (order, w, h)
    with _LUT_LOCK:
        cached = _LUT_CACHE.get(key)
        if cached is not None:
            return cached

    side = 1 << order
    max_coord = side - 1
    u = (np.arange(w, dtype=np.float64) + 0.5) / float(w)
    v = (np.arange(h, dtype=np.float64) + 0.5) / float(h)
    lon = (u - 0.5) * TWO_PI
    lat = (0.5 - v) * math.pi
    lon_g, lat_g = np.meshgrid(lon, lat)
    cl = np.cos(lat_g)
    dx = cl * np.cos(lon_g)
    dy = cl * np.sin(lon_g)
    dz = np.sin(lat_g)
    abs_z = np.abs(dz)

    phi = np.arctan2(dy, dx)
    phi = np.where(phi < 0.0, phi + TWO_PI, phi)
    quarter_turns = np.minimum(phi * INV_HALF_PI, 3.9999995)

    base_face = np.zeros(dx.shape, dtype=np.int32)
    face_x = np.zeros(dx.shape, dtype=np.int32)
    face_y = np.zeros(dx.shape, dtype=np.int32)

    eq = abs_z <= (2.0 / 3.0 + 1.0e-11)
    if np.any(eq):
        belt_along = float(side) * (0.5 + quarter_turns[eq])
        belt_across = float(side) * dz[eq] * 0.75
        diag_desc = np.floor(belt_along - belt_across).astype(np.int32)
        diag_asc = np.floor(belt_along + belt_across).astype(np.int32)
        desc_band = diag_desc >> order
        asc_band = diag_asc >> order
        base_face[eq] = np.where(
            desc_band == asc_band,
            desc_band | 4,
            np.where(desc_band < asc_band, desc_band, asc_band + 8),
        )
        face_x[eq] = diag_asc & max_coord
        face_y[eq] = side - (diag_desc & max_coord) - 1

    pol = ~eq
    if np.any(pol):
        qt = quarter_turns[pol]
        quadrant = np.minimum(qt.astype(np.int32), 3)
        q_frac = qt - quadrant.astype(np.float64)
        one_minus_abs_z = (dx[pol] * dx[pol] + dy[pol] * dy[pol]) / (1.0 + abs_z[pol])
        radial_pix = float(side) * np.sqrt(np.maximum(0.0, 3.0 * one_minus_abs_z))
        cw = np.minimum((q_frac * radial_pix).astype(np.int32), max_coord)
        ccw = np.minimum(((1.0 - q_frac) * radial_pix).astype(np.int32), max_coord)
        north = dz[pol] >= 0.0
        base_face[pol] = np.where(north, quadrant, quadrant + 8)
        face_x[pol] = np.where(north, side - ccw - 1, cw)
        face_y[pol] = np.where(north, side - cw - 1, ccw)

    pix = (base_face << (2 * order)) | _spread_bits_16_vec(face_x) | (_spread_bits_16_vec(face_y) << 1)
    with _LUT_LOCK:
        _LUT_CACHE[key] = pix
    return pix


# Colors of the volcano sources 1..4: arc, hot spot, rift, flood basalt.
VOLCANO_SOURCE_RGB = np.array(
    [[0, 0, 0], [255, 70, 40], [235, 70, 235], [255, 215, 60], [255, 140, 40]], dtype=np.float32
)
VOLCANO_FADE_MY = 60.0

# Colors of the regional metamorphic grades 1..3: greenschist, amphibolite, granulite.
META_GRADE_RGB = np.array([[0, 0, 0], [92, 176, 104], [78, 112, 224], [250, 170, 66]], dtype=np.float32)

# Colors for 1, 2, 3, and 4 or more collisions.
OROGENY_COUNT_RGB = np.array(
    [[0, 0, 0], [112, 72, 150], [196, 84, 150], [250, 140, 110], [255, 232, 160]], dtype=np.float32
)

HISTORY_LAYERS = (
    "volcanoes",
    "meta_grade",
    "orogeny_count",
    "orogeny_age",
    "shelf_cover",
    "peak_extension",
)


def _color_ramp(u: np.ndarray, stops: tuple[tuple[int, int, int], ...]) -> np.ndarray:
    """Returns the color at u in [0, 1] on evenly spaced RGB stops."""
    table = np.array(stops, dtype=np.float32)
    positions = np.linspace(0.0, 1.0, len(stops))
    return np.stack([np.interp(u, positions, table[:, c]) for c in range(3)], axis=-1).astype(np.float32)


def _quiet_ground_rgb(height_m: np.ndarray, crust: np.ndarray) -> np.ndarray:
    """Returns a dark map of ocean, flooded crust, land, and coastline, so that a sparse layer has a place to sit."""
    above_sea = height_m >= 0.0
    rgb = np.empty(height_m.shape + (3,), dtype=np.float32)
    rgb[:] = (14.0, 22.0, 38.0)
    rgb[crust] = (32.0, 42.0, 60.0)
    rgb[above_sea] = (62.0, 65.0, 72.0)

    coast = np.zeros_like(above_sea)
    coast[:, :-1] |= above_sea[:, :-1] != above_sea[:, 1:]
    coast[:-1, :] |= above_sea[:-1, :] != above_sea[1:, :]
    rgb[coast] = (128.0, 132.0, 138.0)
    return rgb


def _render_history_rgb(
    raw_fields: dict[str, np.ndarray],
    raw_meta: dict[str, Any] | None,
    frame_idx: int,
    layer_id: str,
    pix: np.ndarray,
) -> np.ndarray:
    """Draws one of HISTORY_LAYERS: what happened to the crust, painted over a dark map."""

    def field(name: str) -> np.ndarray:
        arr = raw_fields[name]
        return np.asarray(arr[max(0, min(frame_idx, arr.shape[0] - 1))])[pix]

    height_m = _compute_elevation_m(raw_fields, raw_meta, frame_idx, pix)
    crust = field("thickness_km") > 0.25
    frames_meta = (raw_meta or {}).get("frames") or [{}]
    now_my = float(frames_meta[max(0, min(frame_idx, len(frames_meta) - 1))].get("t_my", 0.0))

    if layer_id == "volcanoes":
        ground = _render_satmap_rgb(height_m).astype(np.float32) * 0.42
        source = np.rint(field("volc_source")).astype(np.int32).clip(0, 4)
        age_my = now_my - field("last_eruption_my")
        color = VOLCANO_SOURCE_RGB[source]
        active = (source > 0) & (age_my >= 0.0) & (age_my < VOLCANO_FADE_MY)
        if "volc_intensity" in raw_fields:
            brightness = 0.25 + 0.75 * field("volc_intensity").clip(0.0, 1.0)
        else:
            # Older captures have no strength, so the brightness shows the age.
            brightness = 1.0 - 0.75 * np.clip(age_my / VOLCANO_FADE_MY, 0.0, 1.0)
        cover = np.where(active, brightness, 0.0)
        return (ground * (1.0 - cover[..., None]) + color * cover[..., None]).clip(0, 255).astype(np.uint8)

    ground = _quiet_ground_rgb(height_m, crust)

    if layer_id == "meta_grade":
        grade = np.rint(field("meta_grade")).astype(np.int32).clip(0, 3)
        color = META_GRADE_RGB[grade]
        cover = np.where(grade > 0, 0.88, 0.0)
    elif layer_id == "orogeny_count":
        count = np.rint(field("orogeny_count")).astype(np.int32).clip(0, 4)
        color = OROGENY_COUNT_RGB[count]
        cover = np.where(count > 0, 0.94, 0.0)
    elif layer_id == "orogeny_age":
        last_my = field("last_orogeny_my")
        age = np.clip((now_my - last_my) / 400.0, 0.0, 1.0)
        color = _color_ramp(age, ((255, 238, 150), (236, 120, 80), (150, 60, 130), (72, 62, 140)))
        cover = np.where(last_my >= 0.0, 0.94, 0.0)
    elif layer_id == "shelf_cover":
        warm = np.maximum(field("warm_carbonate_my"), 0.0)
        cool = np.maximum(field("cool_clastic_my"), 0.0)
        total = warm + cool
        share = warm / np.maximum(total, 1.0e-6)
        color = _color_ramp(share, ((230, 132, 58), (150, 172, 128), (60, 222, 208)))
        cover = 1.0 - np.exp(-total / 40.0)
    else:
        value = field("peak_extension")
        color = _color_ramp(
            np.clip(value / 2.0, 0.0, 1.0), ((24, 70, 84), (30, 140, 140), (120, 214, 130), (250, 250, 170))
        )
        cover = _smoothstep_np(0.05, 0.25, value)

    cover = np.where(crust, cover, 0.0)[..., None]
    return (ground * (1.0 - cover) + color * cover).clip(0, 255).astype(np.uint8)


def render_raw_layer_png(
    raw_fields: dict[str, np.ndarray],
    order: int,
    frame_idx: int,
    layer_id: str,
    w: int = 768,
    h: int = 384,
    raw_meta: dict[str, Any] | None = None,
) -> bytes | None:
    if "thickness_km" not in raw_fields:
        return None

    required = LAYER_FIELDS.get(layer_id)
    if required is None or not all(name in raw_fields for name in required):
        return None

    pix = get_equirect_lut(order, w, h)

    if layer_id in HISTORY_LAYERS:
        rgb = _render_history_rgb(raw_fields, raw_meta, frame_idx, layer_id, pix)
        buf = io.BytesIO()
        Image.fromarray(rgb, mode="RGB").save(buf, format="PNG", compress_level=1)
        return buf.getvalue()

    t_arr = raw_fields["thickness_km"]
    fi_t = max(0, min(frame_idx, t_arr.shape[0] - 1))
    t_img = t_arr[fi_t][pix]
    land = t_img > 0.25
    ocean_rgb = np.array([14, 22, 38], dtype=np.uint8)
    rgb = np.zeros((h, w, 3), dtype=np.uint8)

    if layer_id == "satmap":
        h_m = _compute_elevation_m(raw_fields, raw_meta, frame_idx, pix)
        rgb = _render_satmap_rgb(h_m)
        buf = io.BytesIO()
        Image.fromarray(rgb, mode="RGB").save(buf, format="PNG", compress_level=1)
        return buf.getvalue()
    elif layer_id == "rock_family" and "rock_family" in raw_fields:
        arr = raw_fields["rock_family"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        dom = np.argmax(arr[fi], axis=-1)[pix]
        rgb = ROCK_FAMILY_RGB[dom]
    elif layer_id == "resurface_age" and "resurface_age" in raw_fields:
        arr = raw_fields["resurface_age"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        age = arr[fi][pix]
        max_age = max(float(np.percentile(age[land], 98)) if np.any(land) else 240.0, 20.0)
        u = np.clip(age / max_age, 0.0, 1.0)
        # Young = bright gold, mid = coral/violet, ancient = deep indigo
        rgb = np.stack(
            [
                250 - 200 * np.clip(u * 1.35, 0.0, 1.0),
                225 - 195 * np.clip(u * 1.45, 0.0, 1.0),
                75 + 115 * np.sin(u * math.pi) - 20 * u,
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "fold_shortening" and "fold_shortening" in raw_fields:
        arr = raw_fields["fold_shortening"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        # 1.0 = undeformed (dark), 0.2 = intense folding (bright yellow)
        u = np.clip((1.0 - arr[fi][pix]) / 0.8, 0.0, 1.0)
        rgb = np.stack(
            [
                22 + 233 * np.clip(u * 1.6, 0.0, 1.0),
                24 + 216 * np.clip(u * 1.5 - 0.35, 0.0, 1.0),
                36 + 110 * np.sin(u * math.pi) - 20 * u,
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "fold_strike" and "fold_strike" in raw_fields:
        arr = raw_fields["fold_strike"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        st = arr[fi][pix]
        u_lon = (np.arange(w, dtype=np.float32) + 0.5) / float(w)
        v_lat = (np.arange(h, dtype=np.float32) + 0.5) / float(h)
        lon_g, lat_g = np.meshgrid((u_lon - 0.5) * TWO_PI, (0.5 - v_lat) * math.pi)
        east_x, east_y = -np.sin(lon_g), np.cos(lon_g)
        north_x = -np.sin(lat_g) * np.cos(lon_g)
        north_y = -np.sin(lat_g) * np.sin(lon_g)
        north_z = np.cos(lat_g)
        se = st[..., 0] * east_x + st[..., 1] * east_y
        sn = st[..., 0] * north_x + st[..., 1] * north_y + st[..., 2] * north_z
        ang = np.arctan2(se, sn) % math.pi
        hue = ang / math.pi  # [0, 1) cyclic 180-deg strike wheel
        # HSV -> RGB
        h6 = hue * 6.0
        c = np.ones_like(hue)
        x = 1.0 - np.abs((h6 % 2.0) - 1.0)
        r = np.select([h6 < 1, h6 < 2, h6 < 3, h6 < 4, h6 < 5], [c, x, 0, 0, x], default=c)
        g = np.select([h6 < 1, h6 < 2, h6 < 3, h6 < 4, h6 < 5], [x, c, c, x, 0], default=0)
        b = np.select([h6 < 1, h6 < 2, h6 < 3, h6 < 4, h6 < 5], [0, 0, x, c, c], default=x)
        if "fold_shortening" in raw_fields:
            fs_arr = raw_fields["fold_shortening"]
            fi_fs = max(0, min(frame_idx, fs_arr.shape[0] - 1))
            mod = np.clip((1.0 - fs_arr[fi_fs][pix]) * 2.4, 0.18, 1.0)
        else:
            mod = 1.0
        rgb = np.stack([r * mod * 245, g * mod * 245, b * mod * 245], axis=-1).clip(0, 255).astype(np.uint8)
    elif layer_id == "terrane_id" and "terrane_id" in raw_fields:
        arr = raw_fields["terrane_id"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        tid = arr[fi][pix].astype(np.uint32)
        r = ((tid * np.uint32(2654435761)) >> np.uint32(16)) & np.uint32(0xFF)
        g = ((tid * np.uint32(2246822519)) >> np.uint32(16)) & np.uint32(0xFF)
        b = ((tid * np.uint32(3266489917)) >> np.uint32(16)) & np.uint32(0xFF)
        rgb = np.stack([55 + (r * 190) // 255, 55 + (g * 190) // 255, 55 + (b * 190) // 255], axis=-1).astype(np.uint8)
    elif layer_id == "peak_burial" and "peak_burial" in raw_fields:
        arr = raw_fields["peak_burial"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        u = np.clip((arr[fi][pix] - 25.0) / 55.0, 0.0, 1.0)
        rgb = np.stack(
            [
                np.clip(u * 2.0, 0.0, 1.0) * 255,
                np.clip(u * 1.4 - 0.15, 0.0, 1.0) * 255,
                np.clip(1.0 - u * 1.2 + np.maximum(u - 0.7, 0.0) * 3.0, 0.0, 1.0) * 255,
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "exhumation" and "peak_burial" in raw_fields:
        arr = raw_fields["peak_burial"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        exh = np.maximum(arr[fi][pix] - t_img, 0.0)
        u = np.clip(exh / 25.0, 0.0, 1.0)
        rgb = np.stack(
            [
                24 + 220 * np.clip(u * 1.8 - 0.6, 0.0, 1.0),
                32 + 205 * np.clip(u * 1.4, 0.0, 1.0),
                48 + 185 * np.sin(u * math.pi * 0.85),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "paleo_lat" and "paleo_lat" in raw_fields:
        arr = raw_fields["paleo_lat"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        pl = arr[fi][pix]
        eq_warm = np.clip(1.0 - np.abs(pl) * 1.6, 0.0, 1.0)
        rgb = np.stack(
            [
                40 + 210 * eq_warm + 40 * np.clip(pl, 0.0, 1.0),
                80 + 140 * eq_warm + 60 * np.clip(-pl, 0.0, 1.0),
                210 - 160 * eq_warm + 30 * np.clip(-pl, 0.0, 1.0),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "peak_damage" and "peak_damage" in raw_fields:
        arr = raw_fields["peak_damage"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        u = np.clip(arr[fi][pix] / 1.5, 0.0, 1.0)
        rgb = np.stack(
            [
                42 + 213 * np.clip(u * 1.8, 0.0, 1.0),
                48 + 200 * np.clip(u * 1.6 - 0.45, 0.0, 1.0),
                60 - 38 * np.clip(u * 2.0, 0.0, 1.0),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "basin_fill" and "basin_fill_km" in raw_fields:
        arr = raw_fields["basin_fill_km"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        u = np.clip(arr[fi][pix] / 6.0, 0.0, 1.0)
        rgb = np.stack(
            [
                32 + 218 * np.clip(u * 1.5, 0.0, 1.0),
                36 + 185 * np.clip(u * 1.35, 0.0, 1.0),
                44 + 85 * np.clip(u * 1.2, 0.0, 1.0) - 20 * np.clip(u * 2.0 - 1.0, 0.0, 1.0),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "depression_depth" and "depression_depth_km" in raw_fields:
        arr = raw_fields["depression_depth_km"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        u = np.clip(arr[fi][pix] / 2.5, 0.0, 1.0)
        rgb = np.stack(
            [
                24 + 52 * np.clip(u * 1.6, 0.0, 1.0),
                32 + 195 * np.clip(u * 1.3, 0.0, 1.0),
                46 + 205 * np.clip(u * 1.6, 0.0, 1.0),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "lip" and "lip_km" in raw_fields:
        arr = raw_fields["lip_km"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        u = np.clip(arr[fi][pix] / 8.0, 0.0, 1.0)
        rgb = np.stack(
            [
                32 + 223 * np.clip(u * 2.0, 0.0, 1.0),
                36 + 175 * np.clip(u * 1.4 - 0.15, 0.0, 1.0),
                46 - 20 * np.clip(u * 1.5, 0.0, 1.0),
            ],
            axis=-1,
        ).clip(0, 255).astype(np.uint8)
    elif layer_id == "dynamic_topo" and "dynamic_topo_km" in raw_fields:
        arr = raw_fields["dynamic_topo_km"]
        fi = max(0, min(frame_idx, arr.shape[0] - 1))
        dyn_km = arr[fi][pix]
        # Match Atlas sea-level coastline using the unified elevation law and per-frame sea level
        above_sea = _compute_elevation_m(raw_fields, raw_meta, frame_idx, pix) >= 0.0
        coast = np.zeros_like(above_sea)
        coast[:, :-1] |= (above_sea[:, :-1] != above_sea[:, 1:])
        coast[:-1, :] |= (above_sea[:-1, :] != above_sea[1:, :])
        dt = np.clip(dyn_km / 1.5, -1.0, 1.0)
        pos = np.clip(dt, 0.0, 1.0)
        neg = np.clip(-dt, 0.0, 1.0)
        base = np.where(above_sea, 1.0, 0.62)
        r = (58 + 194 * pos - 38 * neg) * base
        g = (64 + 128 * pos - 14 * neg) * base
        b = (74 - 46 * pos + 172 * neg) * base
        rgb = np.stack([r, g, b], axis=-1).clip(0, 255).astype(np.uint8)
        rgb[coast] = np.array([235, 232, 220], dtype=np.uint8)
        buf = io.BytesIO()
        Image.fromarray(rgb, mode="RGB").save(buf, format="PNG", compress_level=1)
        return buf.getvalue()
    else:
        return None

    rgb[~land] = ocean_rgb
    buf = io.BytesIO()
    Image.fromarray(rgb, mode="RGB").save(buf, format="PNG", compress_level=1)
    return buf.getvalue()


_PCON_MAGIC = b"DDPCON01"
_PCON_HEADER_STRUCT = struct.Struct("<8s8I3Q")
_PCON_ENTRY_STRUCT = struct.Struct("<32s2I3Q")
_PCON_CHANNEL_MAP = {
    "T": "thickness_km",
    "elevation": "elevation_km",
    "ocean_elev": "ocean_elev_km",
    "flexure_offset": "flexure_offset_km",
    "volc": "volc_km",
    "trait": "trait",
    "damage": "damage",
    "lip": "lip_km",
    "basin_fill": "basin_fill_km",
    "depression_depth": "depression_depth_km",
    "dynamic_topo": "dynamic_topo_km",
    "edot": "edot",
    "resurface_age": "resurface_age",
    "fold_shortening": "fold_shortening",
    "terrane_id": "terrane_id",
    "peak_burial": "peak_burial",
    "paleo_lat": "paleo_lat",
    "peak_damage": "peak_damage",
    "rock_family": "rock_family",
    "fold_strike": "fold_strike",
    "connected_ocean": "connected_ocean",
    "vel_east": "vel_east",
    "vel_north": "vel_north",
    "vel_div": "vel_div",
    "volc_source": "volc_source",
    "last_eruption_my": "last_eruption_my",
}


# The raw fields that each marker layer reads. A run offers a layer only when it has all of them.
LAYER_FIELDS: dict[str, tuple[str, ...]] = {
    "satmap": ("thickness_km",),
    "volcanoes": ("thickness_km", "volc_source", "last_eruption_my"),
    "rock_family": ("thickness_km", "rock_family"),
    "terrane_id": ("thickness_km", "terrane_id"),
    "fold_shortening": ("thickness_km", "fold_shortening"),
    "fold_strike": ("thickness_km", "fold_strike"),
    "resurface_age": ("thickness_km", "resurface_age"),
    "peak_burial": ("thickness_km", "peak_burial"),
    "exhumation": ("thickness_km", "peak_burial"),
    "paleo_lat": ("thickness_km", "paleo_lat"),
    "peak_damage": ("thickness_km", "peak_damage"),
    "lip": ("thickness_km", "lip_km"),
    "basin_fill": ("thickness_km", "basin_fill_km"),
    "depression_depth": ("thickness_km", "depression_depth_km"),
    "dynamic_topo": ("thickness_km", "dynamic_topo_km"),
    "meta_grade": ("thickness_km", "meta_grade"),
    "orogeny_count": ("thickness_km", "orogeny_count"),
    "orogeny_age": ("thickness_km", "last_orogeny_my"),
    "shelf_cover": ("thickness_km", "warm_carbonate_my", "cool_clastic_my"),
    "peak_extension": ("thickness_km", "peak_extension"),
}


class PconChannel(NamedTuple):
    byte_offset: int
    shape: tuple[int, ...]


def _read_pcon_channels(archive_path: str) -> dict[str, PconChannel]:
    """Reads the header of a DDPCON01 archive. Returns its float channels by field name, or {} if it is not usable."""
    try:
        with open(archive_path, "rb") as f:
            header_bytes = f.read(_PCON_HEADER_STRUCT.size)
            if len(header_bytes) < _PCON_HEADER_STRUCT.size:
                return {}
            magic, version, _flags, _order, cell_count, frame_count, _max_frames, channel_count, _res0, table_off, _data_off, _total_bytes = _PCON_HEADER_STRUCT.unpack(header_bytes)
            if magic != _PCON_MAGIC or version != 1 or frame_count == 0 or cell_count == 0:
                return {}
            f.seek(table_off)
            table_bytes = f.read(channel_count * _PCON_ENTRY_STRUCT.size)
    except OSError:
        return {}
    if len(table_bytes) < channel_count * _PCON_ENTRY_STRUCT.size:
        return {}

    channels: dict[str, PconChannel] = {}
    for i in range(channel_count):
        raw_name, components, elem_type, byte_offset, _frame_stride, _byte_length = _PCON_ENTRY_STRUCT.unpack_from(
            table_bytes, i * _PCON_ENTRY_STRUCT.size
        )
        if elem_type != 1:
            continue
        channel_name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="ignore")
        shape = (frame_count, cell_count) if components == 1 else (frame_count, cell_count, components)
        channels[_PCON_CHANNEL_MAP.get(channel_name, channel_name)] = PconChannel(byte_offset, shape)
    return channels


def _load_pcon_memmap(archive_path: str) -> dict[str, np.ndarray] | None:
    """Open a DDPCON01 continuum.pcon archive via read-only numpy.memmap views."""
    fields: dict[str, np.ndarray] = {
        name: np.memmap(archive_path, dtype=np.float32, mode="r", offset=channel.byte_offset, shape=channel.shape)
        for name, channel in _read_pcon_channels(archive_path).items()
    }
    return fields if fields else None


class RawFieldCache:
    """Thread-safe LRU cache of memmapped continuum raw float32 frame dumps."""

    def __init__(self, max_items: int = 8) -> None:
        self._lock = threading.Lock()
        self._cache: OrderedDict[str, dict[str, np.ndarray]] = OrderedDict()
        self._meta_cache: dict[str, dict[str, Any]] = {}
        self._max_items = max_items

    def get_meta(self, run_dir: str) -> dict[str, Any]:
        with self._lock:
            cached = self._meta_cache.get(run_dir)
            if cached is not None:
                return cached
        raw_dir = os.path.join(run_dir, "raw")
        search_dir = raw_dir if os.path.isdir(raw_dir) else run_dir
        meta: dict[str, Any] = {}
        meta_path = os.path.join(search_dir, "raw_frames.json")
        if os.path.isfile(meta_path):
            try:
                with open(meta_path, "r", encoding="utf-8") as mf:
                    meta = json.load(mf)
            except (OSError, json.JSONDecodeError):
                meta = {}
        with self._lock:
            self._meta_cache[run_dir] = meta
        return meta

    def get(self, run_dir: str, cell_count: int) -> dict[str, np.ndarray] | None:
        with self._lock:
            if run_dir in self._cache:
                self._cache.move_to_end(run_dir)
                return self._cache[run_dir]

        raw_dir = os.path.join(run_dir, "raw")
        search_dir = raw_dir if os.path.isdir(raw_dir) else run_dir
        fields: dict[str, np.ndarray] = {}

        raw_meta = self.get_meta(run_dir)
        archive_file = raw_meta.get("archive_file")
        archive_path = os.path.join(search_dir, archive_file) if isinstance(archive_file, str) else ""
        if not archive_path or not os.path.isfile(archive_path):
            fallback_pcon = os.path.join(search_dir, "continuum.pcon")
            if os.path.isfile(fallback_pcon):
                archive_path = fallback_pcon

        if archive_path and os.path.isfile(archive_path):
            pcon_fields = _load_pcon_memmap(archive_path)
            if pcon_fields:
                with self._lock:
                    self._cache[run_dir] = pcon_fields
                    while len(self._cache) > self._max_items:
                        self._cache.popitem(last=False)
                return pcon_fields

        scalar_specs = (
            ("thickness_km", ("T_frames.f32", "thickness.f32")),
            ("elevation_km", ("elevation_frames.f32",)),
            ("ocean_elev_km", ("ocean_elev_frames.f32",)),
            ("flexure_offset_km", ("flexure_offset_frames.f32",)),
            ("volc_km", ("volc_frames.f32", "volc.f32")),
            ("trait", ("trait_frames.f32", "trait.f32")),
            ("damage", ("damage_frames.f32",)),
            ("lip_km", ("lip_frames.f32",)),
            ("basin_fill_km", ("basin_fill_frames.f32",)),
            ("depression_depth_km", ("depression_depth_frames.f32",)),
            ("dynamic_topo_km", ("dynamic_topo_frames.f32",)),
            ("edot", ("edot_frames.f32", "edot.f32")),
            ("resurface_age", ("resurface_age_frames.f32",)),
            ("fold_shortening", ("fold_shortening_frames.f32",)),
            ("terrane_id", ("terrane_id_frames.f32",)),
            ("peak_burial", ("peak_burial_frames.f32",)),
            ("paleo_lat", ("paleo_lat_frames.f32",)),
            ("peak_damage", ("peak_damage_frames.f32",)),
        )
        for name, candidates in scalar_specs:
            for fname in candidates:
                fpath = os.path.join(search_dir, fname)
                if os.path.isfile(fpath) and cell_count > 0:
                    size_floats = os.path.getsize(fpath) // 4
                    if size_floats >= cell_count and size_floats % cell_count == 0:
                        n_frames = size_floats // cell_count
                        fields[name] = np.memmap(fpath, dtype=np.float32, mode="r", shape=(n_frames, cell_count))
                        break

        rock_stride = len(ROCK_FAMILY_NAMES)
        raw_meta_path = os.path.join(search_dir, "raw_frames.json")
        if os.path.isfile(raw_meta_path):
            try:
                with open(raw_meta_path, "r", encoding="utf-8") as mf:
                    raw_meta = json.load(mf)
                fams = raw_meta.get("rock_families")
                if isinstance(fams, list) and len(fams) > 0:
                    rock_stride = len(fams)
            except OSError:
                pass

        for name, fname, stride in (
            ("rock_family", "rock_family_frames.f32", rock_stride),
            ("fold_strike", "fold_strike_frames.f32", 3),
        ):
            fpath = os.path.join(search_dir, fname)
            if os.path.isfile(fpath) and cell_count > 0:
                size_floats = os.path.getsize(fpath) // 4
                frame_floats = cell_count * stride
                if size_floats >= frame_floats and size_floats % frame_floats == 0:
                    n_frames = size_floats // frame_floats
                    fields[name] = np.memmap(fpath, dtype=np.float32, mode="r", shape=(n_frames, cell_count, stride))
                elif name == "rock_family" and stride != 7:
                    fallback_floats = cell_count * 7
                    if size_floats >= fallback_floats and size_floats % fallback_floats == 0:
                        n_frames = size_floats // fallback_floats
                        fields[name] = np.memmap(fpath, dtype=np.float32, mode="r", shape=(n_frames, cell_count, 7))

        if not fields:
            return None

        with self._lock:
            self._cache[run_dir] = fields
            while len(self._cache) > self._max_items:
                self._cache.popitem(last=False)
            return fields


def _load_json(path: str) -> dict[str, Any]:
    try:
        with open(path, "r", encoding="utf-8") as f:
            loaded = json.load(f)
    except (OSError, json.JSONDecodeError):
        return {}
    return loaded if isinstance(loaded, dict) else {}


def _match_raw_frames(sheets: list[tuple[int, int, str]], raw_times_my: list[float], raw_frame_count: int) -> list[int | None]:
    """Returns the raw frame of each sheet, or None where the capture has no raw data for that time.

    Many captures dump raw data for fewer frames than they draw, so the two are matched by time."""
    if raw_times_my:
        times = np.array(raw_times_my, dtype=np.float64)
        matched: list[int | None] = []
        for _idx, my, _name in sheets:
            nearest = int(np.argmin(np.abs(times - my)))
            matched.append(nearest if abs(times[nearest] - my) <= 1.0 else None)
        return matched

    if raw_frame_count == len(sheets):
        return list(range(len(sheets)))
    # one frame with no time is the final state
    if raw_frame_count == 1:
        return [None] * (len(sheets) - 1) + [0]
    return [None] * len(sheets)


def _describe_raw_data(run_dir: str, filenames: list[str], cell_count: int) -> tuple[bool, list[str], list[float], int]:
    """Returns whether the run has raw fields, its marker layers, the time of each raw frame, and the frame count."""
    raw_dir = os.path.join(run_dir, "raw")
    search_dir = raw_dir if os.path.isdir(raw_dir) else run_dir
    meta = _load_json(os.path.join(search_dir, "raw_frames.json"))
    frames_meta = meta.get("frames")
    times = [float(f["t_my"]) for f in frames_meta if "t_my" in f] if isinstance(frames_meta, list) else []

    channels = _read_pcon_channels(os.path.join(search_dir, str(meta.get("archive_file") or "continuum.pcon")))
    if channels:
        fields = set(channels)
        frame_count = next(iter(channels.values())).shape[0]
    else:
        # the per-field files that the captures had before the archive
        fields = {
            _PCON_CHANNEL_MAP.get(name, name)
            for name in (fn[: -len("_frames.f32")] for fn in filenames if fn.endswith("_frames.f32"))
        }
        frame_count = 0
        for candidate in ("T_frames.f32", "thickness.f32"):
            path = os.path.join(search_dir, candidate)
            if os.path.isfile(path):
                frame_count = os.path.getsize(path) // (4 * max(cell_count, 1))
                break

    layers = [layer for layer, required in LAYER_FIELDS.items() if fields.issuperset(required)]
    return frame_count > 0, layers, times[:frame_count], frame_count


def discover_runs(captures_root: str) -> list[dict[str, Any]]:
    """Walk captures_root and return continuum runs sorted newest-first."""
    runs: list[dict[str, Any]] = []
    if not os.path.isdir(captures_root):
        return runs

    for dirpath, dirnames, filenames in os.walk(captures_root):
        # Skip heavy non-run folders
        dirnames[:] = [d for d in dirnames if d not in ("solve_dump", "after_init", "__pycache__") and not d.startswith("after_iter")]

        sheets: list[tuple[int, int, str]] = []
        for fn in filenames:
            m = _SHEET_RE.match(fn)
            if m:
                sheets.append((int(m.group("idx")), int(m.group("my")), fn))

        is_visdev = (not sheets) and ("visdev_panels.png" in filenames)
        if not sheets and not is_visdev:
            continue

        rel = os.path.relpath(dirpath, captures_root).replace("\\", "/")
        if rel == ".":
            rel = os.path.basename(os.path.abspath(captures_root))

        if is_visdev:
            vmeta: dict[str, Any] = {}
            vmeta_path = os.path.join(dirpath, "visdev_meta.json")
            if os.path.isfile(vmeta_path):
                try:
                    with open(vmeta_path, "r", encoding="utf-8") as f:
                        vmeta = json.load(f)
                except (OSError, json.JSONDecodeError):
                    vmeta = {}
            vpath = os.path.join(dirpath, "visdev_panels.png")
            sheet_w, sheet_h = _read_png_dimensions(vpath)
            mtime = os.path.getmtime(vpath)
            t_my = int(round(float(vmeta.get("t_my", 0.0))))
            runs.append(
                {
                    "id": rel,
                    "name": rel,
                    "kind": "visdev",
                    "mtime": mtime,
                    "sheet_w": sheet_w,
                    "sheet_h": sheet_h,
                    "panel_w": sheet_w // 3,
                    "panel_h": sheet_h // 2,
                    "frame_count": 1,
                    "frames": [{"idx": 0, "my": t_my, "file": "visdev_panels.png"}],
                    "has_polar": False,
                    "polar_file": None,
                    "has_raw": False,
                    "mp4s": [],
                    "gifs": [],
                    "summary": {
                        "name": f"visdev ({vmeta.get('source_run', 'steppes')})",
                        "order": vmeta.get("order", 7),
                        "visdev": vmeta,
                    },
                }
            )
            continue

        sheets.sort(key=lambda t: t[0])

        summary: dict[str, Any] = {}
        summary_path = os.path.join(dirpath, "summary.json")
        if os.path.isfile(summary_path):
            try:
                with open(summary_path, "r", encoding="utf-8") as f:
                    summary = json.load(f)
            except (OSError, json.JSONDecodeError):
                summary = {}

        first_path = os.path.join(dirpath, sheets[0][2])
        sheet_w, sheet_h = _read_png_dimensions(first_path)
        mtime = max(os.path.getmtime(os.path.join(dirpath, sheets[-1][2])), os.path.getmtime(dirpath))

        polar_file = None
        for cand in ("sheet_polar_final.png", "polar_final.png"):
            if os.path.isfile(os.path.join(dirpath, cand)):
                polar_file = cand
                break
        has_polar = polar_file is not None
        mp4s = sorted(fn for fn in filenames if fn.lower().endswith(".mp4"))
        gifs = sorted(fn for fn in filenames if fn.lower().endswith(".gif"))

        order = int(summary.get("order", 7))
        cell_count = int(summary.get("cell_count", 12 * (4 ** order)))
        has_raw, marker_layers, raw_times_my, raw_frame_count = _describe_raw_data(dirpath, filenames, cell_count)
        raw_frames = _match_raw_frames(sheets, raw_times_my, raw_frame_count)
        # order 8 has 1024 cells around the equator, more than a sheet panel has pixels
        layer_scale = 2 if order >= 8 and sheet_w // 3 < 1024 else 1

        frames = [
            {"idx": idx, "my": my, "file": fn, "raw": raw} for (idx, my, fn), raw in zip(sheets, raw_frames)
        ]
        runs.append(
            {
                "id": rel,
                "name": rel,
                "mtime": mtime,
                "sheet_w": sheet_w,
                "sheet_h": sheet_h,
                "panel_w": sheet_w // 3,
                "panel_h": sheet_h // 2,
                "frame_count": len(frames),
                "frames": frames,
                "has_polar": has_polar,
                "polar_file": polar_file,
                "has_raw": has_raw,
                "marker_layers": marker_layers,
                "layer_w": layer_scale * (sheet_w // 3),
                "layer_h": layer_scale * (sheet_h // 2),
                # part of each layer URL, so that a browser drops pictures of an older capture or older colors
                "layer_version": f"{int(mtime)}-{int(os.path.getmtime(__file__))}",
                "mp4s": mp4s,
                "gifs": gifs,
                "summary": summary,
            }
        )

    runs.sort(key=lambda r: (r["id"].split("/")[0], r["mtime"]), reverse=True)
    return runs


class InspectorState:
    def __init__(self, captures_root: str) -> None:
        self.captures_root = os.path.abspath(captures_root)
        self.raw_cache = RawFieldCache(max_items=8)
        self._lock = threading.Lock()
        self._runs: list[dict[str, Any]] = []
        self._runs_by_id: dict[str, dict[str, Any]] = {}
        self.refresh()

    def refresh(self) -> list[dict[str, Any]]:
        runs = discover_runs(self.captures_root)
        with self._lock:
            self._runs = runs
            self._runs_by_id = {r["id"]: r for r in runs}
        return runs

    def get_runs(self) -> list[dict[str, Any]]:
        with self._lock:
            return list(self._runs)

    def get_run(self, run_id: str) -> dict[str, Any] | None:
        with self._lock:
            return self._runs_by_id.get(run_id)

    def resolve_run_file(self, run_id: str, rel_file: str) -> str | None:
        run = self.get_run(run_id)
        if run is None:
            return None
        base = os.path.abspath(os.path.join(self.captures_root, run_id))
        target = os.path.abspath(os.path.join(base, rel_file))
        if not (target == base or target.startswith(base + os.sep)):
            return None
        if not os.path.isfile(target):
            return None
        return target


class ContinuumInspectorHandler(http.server.BaseHTTPRequestHandler):
    state: InspectorState

    def log_message(self, format: str, *args: Any) -> None:
        return

    def _send_json(self, obj: Any, status: int = 200) -> None:
        payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(payload)

    def _send_file(self, path: str, immutable: bool = False) -> None:
        if not os.path.isfile(path):
            self.send_error(404, "File not found")
            return

        ctype, _ = mimetypes.guess_type(path)
        if ctype is None:
            ctype = "application/octet-stream"
        file_size = os.path.getsize(path)
        range_hdr = self.headers.get("Range")

        if range_hdr and range_hdr.startswith("bytes="):
            spec = range_hdr[6:].split(",")[0].strip()
            start_s, _, end_s = spec.partition("-")
            start = int(start_s) if start_s else 0
            end = int(end_s) if end_s else file_size - 1
            start = max(0, min(start, file_size - 1))
            end = max(start, min(end, file_size - 1))
            length = end - start + 1

            self.send_response(206)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
            self.send_header("Content-Length", str(length))
            self.send_header("Accept-Ranges", "bytes")
            self.end_headers()

            with open(path, "rb") as f:
                f.seek(start)
                remaining = length
                while remaining > 0:
                    chunk = f.read(min(65536, remaining))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remaining -= len(chunk)
            return

        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(file_size))
        self.send_header("Accept-Ranges", "bytes")
        if immutable:
            self.send_header("Cache-Control", "public, max-age=86400")
        else:
            self.send_header("Cache-Control", "no-cache")
        self.end_headers()

        with open(path, "rb") as f:
            while True:
                chunk = f.read(65536)
                if not chunk:
                    break
                self.wfile.write(chunk)

    def do_GET(self) -> None:
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)

        if path in ("/", "/index.html"):
            self._send_file(HTML_PATH, immutable=False)
            return

        if path == "/api/runs":
            if qs.get("refresh", ["0"])[0] == "1":
                self.state.refresh()
            self._send_json(
                {
                    "captures_root": self.state.captures_root,
                    "runs": self.state.get_runs(),
                }
            )
            return

        if path == "/api/file":
            run_id = qs.get("run", [""])[0]
            rel_file = qs.get("file", [""])[0]
            resolved = self.state.resolve_run_file(run_id, rel_file)
            if resolved is None:
                self.send_error(404, "Capture file not found")
                return
            self._send_file(resolved, immutable=rel_file.lower().endswith(".png"))
            return

        if path == "/api/layer":
            run_id = qs.get("run", [""])[0]
            layer_id = qs.get("layer", [""])[0]
            run = self.state.get_run(run_id)
            if run is None:
                self.send_error(404, "Unknown run")
                return
            try:
                frame_idx = int(qs.get("frame", ["0"])[0])
            except ValueError:
                self.send_error(400, "Invalid frame")
                return
            summary = run.get("summary") or {}
            order = int(summary.get("order", 7))
            cell_count = int(summary.get("cell_count", 12 * (4 ** order)))
            run_dir = os.path.abspath(os.path.join(self.state.captures_root, run_id))
            raw_fields = self.state.raw_cache.get(run_dir, cell_count)
            if not raw_fields:
                self.send_error(404, "No raw frames")
                return
            raw_meta = self.state.raw_cache.get_meta(run_dir)
            w = int(run.get("layer_w", 768))
            h = int(run.get("layer_h", 384))
            png_bytes = render_raw_layer_png(raw_fields, order, frame_idx, layer_id, w=w, h=h, raw_meta=raw_meta)
            if png_bytes is None:
                self.send_error(404, "Layer unavailable")
                return
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(png_bytes)))
            self.send_header("Cache-Control", "public, max-age=86400")
            self.end_headers()
            self.wfile.write(png_bytes)
            return

        if path == "/api/probe":
            run_id = qs.get("run", [""])[0]
            run = self.state.get_run(run_id)
            if run is None:
                self._send_json({"ok": False, "error": "Unknown run"}, status=404)
                return

            try:
                u = float(qs.get("u", ["0.5"])[0])
                v = float(qs.get("v", ["0.5"])[0])
                frame_idx = int(qs.get("frame", ["0"])[0])
            except ValueError:
                self._send_json({"ok": False, "error": "Invalid query"}, status=400)
                return

            u = max(0.0, min(1.0, u))
            v = max(0.0, min(1.0, v))
            wx, wy, wz, lat_rad, lon_rad = equirect_uv_to_sphere(u, v)

            summary = run.get("summary") or {}
            order = int(summary.get("order", 7))
            cell_count = int(summary.get("cell_count", 12 * (4 ** order)))
            pix = healpix_vec_to_pix(wx, wy, wz, order)

            result: dict[str, Any] = {
                "ok": True,
                "lat_deg": round(math.degrees(lat_rad), 3),
                "lon_deg": round(math.degrees(lon_rad), 3),
                "order": order,
                "pix": pix,
                "dir": [round(wx, 5), round(wy, 5), round(wz, 5)],
                "fields": None,
            }

            run_frames = run.get("frames") or []
            raw_idx = run_frames[max(0, min(frame_idx, len(run_frames) - 1))].get("raw") if run_frames else None

            if run.get("has_raw") and raw_idx is not None:
                run_dir = os.path.abspath(os.path.join(self.state.captures_root, run_id))
                raw_fields = self.state.raw_cache.get(run_dir, cell_count)
                if raw_fields:
                    raw_meta = self.state.raw_cache.get_meta(run_dir)
                    sampled: dict[str, Any] = {}
                    if "thickness_km" in raw_fields:
                        sampled["elev_m"] = round(float(_compute_elevation_m(raw_fields, raw_meta, raw_idx, pix)), 1)
                    for fname, arr in raw_fields.items():
                        fi = max(0, min(raw_idx, arr.shape[0] - 1))
                        if arr.ndim == 2:
                            sampled[fname] = round(float(arr[fi, pix]), 4)
                        elif fname == "rock_family":
                            w_vec = arr[fi, pix]
                            dom = int(np.argmax(w_vec))
                            sampled["rock_family"] = ROCK_FAMILY_NAMES[dom] if float(w_vec.sum()) > 0.0 else "ocean"
                    if "peak_burial" in sampled and "thickness_km" in sampled:
                        sampled["exhumation_km"] = round(max(float(sampled["peak_burial"]) - float(sampled["thickness_km"]), 0.0), 3)
                    if "paleo_lat" in sampled:
                        sampled["paleo_lat_deg"] = round(math.degrees(math.asin(max(-1.0, min(1.0, float(sampled["paleo_lat"]))))), 1)
                    result["fields"] = sampled

            self._send_json(result)
            return

        self.send_error(404, "Not found")


class ThreadedTCPServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True
    # the page loads many pictures at once, and the default queue of 5 refuses connections
    request_queue_size = 128

    def handle_error(self, request: Any, client_address: Any) -> None:
        # a browser drops the pictures that it no longer needs, which is not a fault
        if not isinstance(sys.exc_info()[1], ConnectionError):
            super().handle_error(request, client_address)


def main() -> None:
    parser = argparse.ArgumentParser(description="PlanetContinuumSphere Capture & Telemetry Inspector")
    default_root = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "..", "..", "..", "build", "planetgen_captures"))
    parser.add_argument("captures_root", nargs="?", default=default_root, help="Root directory containing capture runs")
    parser.add_argument("--port", type=int, default=8766, help="HTTP port (default 8766)")
    parser.add_argument("--no-browser", action="store_true", help="Do not auto-open the web browser")
    args = parser.parse_args()

    state = InspectorState(args.captures_root)
    handler_cls = functools.partial(ContinuumInspectorHandler)
    ContinuumInspectorHandler.state = state

    url = f"http://127.0.0.1:{args.port}/"
    print(f"Continuum Inspector: {url}")
    print(f"Captures root:       {state.captures_root} ({len(state.get_runs())} continuum runs found)")

    with ThreadedTCPServer(("127.0.0.1", args.port), handler_cls) as httpd:
        if not args.no_browser:
            threading.Timer(0.35, lambda: webbrowser.open(url)).start()
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nShutting down Continuum Inspector.")


if __name__ == "__main__":
    main()
