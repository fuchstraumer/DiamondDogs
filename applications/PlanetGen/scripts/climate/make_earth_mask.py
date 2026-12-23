#!/usr/bin/env python3
"""Generate a coarse order-6 nested HEALPix Earth land/elevation/connected-ocean mask.

Outputs (default: build/planetgen_captures/2026-12-22/earth_mask_o6/):
  - elev_km.f32          : float32 array of length 49,152 (km relative to sea level)
  - connected_ocean.u8   : uint8 array of length 49,152 (1 = connected global ocean, 0 = land/enclosed)
  - earth_mask_meta.json : metadata and summary stats
  - earth_mask_preview.png : quick equirectangular sanity preview

Pure numpy / scipy / matplotlib (zero network dependency, deterministic).
Matches Gorski et al. (2005) nested HEALPix ordering used by Visual.slang and climate_visdev.py.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.path import Path as MplPath
from scipy.ndimage import gaussian_filter


ORDER = 6
NSIDE = 1 << ORDER
N_CELLS = 12 * NSIDE * NSIDE  # 49,152
R_EARTH_KM = 6371.0


def _compact_bits16(v: np.ndarray) -> np.ndarray:
    v = v & 0x55555555
    v = (v | (v >> 1)) & 0x33333333
    v = (v | (v >> 2)) & 0x0F0F0F0F
    v = (v | (v >> 4)) & 0x00FF00FF
    v = (v | (v >> 8)) & 0x0000FFFF
    return v


def _spread_bits16(v: np.ndarray) -> np.ndarray:
    v = v.astype(np.uint32) & 0x0000FFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def healpix_pix2vec(order: int) -> np.ndarray:
    """Return (N, 3) unit vectors for all nested HEALPix cells at `order`."""
    nside = 1 << order
    n_face = nside * nside
    n_pix = 12 * n_face
    pix = np.arange(n_pix, dtype=np.uint32)

    face = (pix >> (2 * order)).astype(np.int32)
    in_face = pix & (n_face - 1)
    ix = _compact_bits16(in_face).astype(np.int32)
    iy = _compact_bits16(in_face >> 1).astype(np.int32)

    jrll = np.array([2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4], dtype=np.int32)
    jpll = np.array([1, 3, 5, 7, 0, 2, 4, 6, 1, 3, 5, 7], dtype=np.int32)

    jr = jrll[face] * nside - ix - iy - 1
    nl4 = 4 * nside

    z = np.empty(n_pix, dtype=np.float64)
    kshift = np.zeros(n_pix, dtype=np.int32)
    nr = np.empty(n_pix, dtype=np.int32)

    north = jr < nside
    south = jr > 3 * nside
    eq = ~(north | south)

    nr_n = jr[north]
    z[north] = 1.0 - (nr_n.astype(np.float64) ** 2) / (3.0 * nside * nside)
    nr[north] = nr_n

    nr[eq] = nside
    z[eq] = (2 * nside - jr[eq]) * (2.0 / (3.0 * nside))
    kshift[eq] = (jr[eq] - nside) & 1

    nr_s = nl4 - jr[south]
    z[south] = -1.0 + (nr_s.astype(np.float64) ** 2) / (3.0 * nside * nside)
    nr[south] = nr_s

    jp = (jpll[face] * nr + ix - iy + 1 + kshift) // 2
    jp = np.where(jp > nl4, jp - nl4, jp)
    jp = np.where(jp < 1, jp + nl4, jp)

    phi = (jp - 0.5 * (kshift + 1)) * (0.5 * math.pi / nr)
    sin_theta = np.sqrt(np.maximum(0.0, 1.0 - z * z))

    out = np.empty((n_pix, 3), dtype=np.float32)
    out[:, 0] = (sin_theta * np.cos(phi)).astype(np.float32)
    out[:, 1] = (sin_theta * np.sin(phi)).astype(np.float32)
    out[:, 2] = z.astype(np.float32)
    return out


def healpix_vec2pix(dirs: np.ndarray, order: int) -> np.ndarray:
    """Polar-safe nested HEALPix lookup matching Visual.slang HealpixVecToPix."""
    x = dirs[..., 0].astype(np.float64)
    y = dirs[..., 1].astype(np.float64)
    z = dirs[..., 2].astype(np.float64)

    nside = 1 << order
    max_coord = nside - 1
    abs_z = np.abs(z)

    phi = np.arctan2(y, x)
    phi = np.where(phi < 0.0, phi + 2.0 * math.pi, phi)
    quarter_turns = np.minimum(phi * (2.0 / math.pi), 3.9999995)

    eq = abs_z <= (2.0 / 3.0)

    belt_along = nside * (0.5 + quarter_turns)
    belt_across = nside * z * 0.75
    diag_desc = np.floor(belt_along - belt_across).astype(np.int32)
    diag_asc = np.floor(belt_along + belt_across).astype(np.int32)
    desc_band = diag_desc >> order
    asc_band = diag_asc >> order

    base_eq = np.where(
        desc_band == asc_band,
        desc_band | 4,
        np.where(desc_band < asc_band, desc_band, asc_band + 8),
    )
    fx_eq = diag_asc & max_coord
    fy_eq = nside - (diag_desc & max_coord) - 1

    quad = np.minimum(quarter_turns.astype(np.int32), 3)
    q_frac = quarter_turns - quad
    one_minus_abs_z = (x * x + y * y) / (1.0 + abs_z)
    polar_r = nside * np.sqrt(np.maximum(0.0, 3.0 * one_minus_abs_z))
    cw = np.minimum(np.floor(q_frac * polar_r).astype(np.int32), max_coord)
    ccw = np.minimum(np.floor((1.0 - q_frac) * polar_r).astype(np.int32), max_coord)

    north = z >= 0.0
    base_pol = np.where(north, quad, quad + 8)
    fx_pol = np.where(north, nside - ccw - 1, cw)
    fy_pol = np.where(north, nside - cw - 1, ccw)

    base_face = np.where(eq, base_eq, base_pol).astype(np.uint32)
    fx = np.where(eq, fx_eq, fx_pol).astype(np.uint32)
    fy = np.where(eq, fy_eq, fy_pol).astype(np.uint32)

    return (base_face << (2 * order)) | _spread_bits16(fx) | (_spread_bits16(fy) << 1)


def duff_tangent_basis(dirs: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    x = dirs[:, 0].astype(np.float64)
    y = dirs[:, 1].astype(np.float64)
    z = dirs[:, 2].astype(np.float64)
    s = np.where(z >= 0.0, 1.0, -1.0)
    a = -1.0 / (s + z)
    b = x * y * a
    b1 = np.stack([1.0 + s * x * x * a, s * b, -s * x], axis=-1).astype(np.float32)
    b2 = np.stack([b, s + y * y * a, -y], axis=-1).astype(np.float32)
    return b1, b2


def build_neighbors_4(dirs: np.ndarray, order: int) -> np.ndarray:
    b1, b2 = duff_tangent_basis(dirs)
    cell_area = 4.0 * math.pi * (R_EARTH_KM ** 2) / len(dirs)
    dx_km = math.sqrt(cell_area)
    step_rad = 1.05 * dx_km / R_EARTH_KM
    nbrs = []
    for d in (step_rad * b1, -step_rad * b1, step_rad * b2, -step_rad * b2):
        p = dirs + d
        p /= np.linalg.norm(p, axis=-1, keepdims=True)
        nbrs.append(healpix_vec2pix(p, order))
    return np.stack(nbrs, axis=-1)


# =============================================================================
# Simplified Earth continental outlines (lon deg [-180, 180], lat deg [-90, 90])
# =============================================================================

LAND_POLYGONS: dict[str, list[tuple[float, float]]] = {
    "north_america": [
        (-168, 66), (-162, 70), (-150, 71), (-136, 69), (-124, 70), (-110, 69),
        (-95, 68), (-90, 62), (-82, 57), (-79, 52), (-77, 56), (-74, 62),
        (-66, 60), (-60, 54), (-55, 51), (-60, 46), (-67, 45), (-70, 42),
        (-74, 40), (-76, 35), (-80, 32), (-80, 25), (-82, 25), (-83, 29),
        (-89, 29), (-94, 29), (-97, 26), (-97, 21), (-92, 18), (-87, 21),
        (-87, 17), (-84, 15), (-83, 10), (-78, 8), (-80, 7), (-84, 9),
        (-92, 14), (-103, 18), (-109, 24), (-112, 31), (-110, 23), (-115, 29),
        (-118, 34), (-122, 37), (-124, 42), (-124, 49), (-129, 54), (-136, 58),
        (-145, 60), (-152, 59), (-160, 56), (-164, 59), (-162, 64), (-168, 66),
    ],
    "south_america": [
        (-78, 9), (-75, 11), (-70, 11), (-62, 10), (-54, 6), (-50, 1),
        (-42, -3), (-35, -6), (-35, -10), (-39, -15), (-40, -21), (-44, -23),
        (-49, -27), (-53, -34), (-58, -38), (-64, -41), (-66, -46), (-68, -52),
        (-66, -55), (-71, -55), (-74, -50), (-73, -43), (-72, -35), (-71, -27),
        (-70, -18), (-76, -14), (-81, -5), (-80, 1), (-78, 5), (-78, 9),
    ],
    "greenland": [
        (-52, 60), (-43, 60), (-36, 66), (-22, 70), (-18, 76), (-20, 81),
        (-36, 83), (-55, 82), (-68, 78), (-70, 75), (-58, 74), (-53, 69),
        (-52, 64), (-52, 60),
    ],
    "iceland": [
        (-24, 64), (-19, 63.5), (-14, 64.5), (-15, 66.2), (-22, 66), (-24, 64),
    ],
    "baffin_island": [
        (-86, 70), (-76, 73), (-64, 68), (-65, 63), (-72, 63), (-80, 66), (-86, 70),
    ],
    "uk_ireland": [
        (-6, 50), (1.8, 51), (1.5, 53), (-1.5, 55.5), (-2, 58.2), (-5.5, 58.5),
        (-5.5, 55), (-4.5, 52), (-6, 50),
    ],
    "ireland": [
        (-10.2, 51.8), (-6.2, 52.2), (-5.6, 54.5), (-8.5, 55), (-10.2, 53.5), (-10.2, 51.8),
    ],
    "eurasia": [
        # Iberia & Western Europe
        (-9, 37), (-9, 43), (-2, 43.5), (-4, 48), (2, 51), (8.5, 54), (10, 57),
        (12, 55), (15, 54), (20, 55), (24, 59), (28, 60), (22, 60), (21, 64),
        (25, 65.5), (19, 63.5), (17, 59), (13, 56), (11, 59), (6, 59), (5, 62),
        (12, 66), (18, 70), (28, 71), (34, 69), (41, 67), (46, 68), (58, 69),
        # Northern Siberia
        (68, 72), (82, 72), (96, 76), (112, 75), (126, 73), (140, 72), (158, 70),
        (170, 69), (179, 66),
        # Far East & Pacific coast
        (172, 61), (163, 59), (160, 52), (156, 51), (155, 58), (142, 59),
        (141, 52), (136, 45), (130, 42), (129, 35), (126, 35), (126, 39),
        (122, 40), (118, 39), (122, 37), (120, 34), (122, 30), (119, 25),
        (114, 22), (108, 21), (109, 14), (105, 9), (101, 13), (100, 6),
        (104, 1.5), (99, 7), (98, 16), (92, 22), (87, 21), (81, 15), (77.5, 8),
        (73, 16), (70, 22), (66, 25), (56, 27), (50, 29), (51, 25), (59, 22),
        (52, 16), (44, 13), (40, 21), (35, 29), (35, 36), (27, 37), (26, 40),
        # Aegean / Balkans / Italy / Mediterranean north coast
        (23, 37), (19, 41), (14, 45), (18, 40), (15.5, 38), (11, 43), (8, 44),
        (4, 43), (0, 38.5), (-5.5, 36), (-9, 37),
    ],
    "africa": [
        (-17, 15), (-16, 21), (-11, 28), (-6, 35.5), (0, 36), (9, 37),
        (11, 33), (16, 31), (20, 32), (25, 32), (32, 31.5), (34, 27),
        (37, 21), (42, 13), (51, 11), (48, 5), (41, -1), (40, -10),
        (35, -18), (33, -25), (27, -33), (18.5, -34), (15, -26), (12, -17),
        (12, -6), (9, 0), (9, 4), (4, 5), (-4, 5), (-10, 6), (-15, 11), (-17, 15),
    ],
    "madagascar": [
        (44, -25), (47, -25), (50, -15), (49, -12), (46, -15), (44, -20), (44, -25),
    ],
    "australia": [
        (114, -22), (122, -17), (130, -12), (136, -12), (136, -16), (141, -16),
        (142.5, -11), (146, -17), (153, -26), (151, -34), (149, -38), (140, -38),
        (135, -34), (128, -32), (118, -35), (114, -32), (113, -26), (114, -22),
    ],
    "tasmania": [
        (144.8, -40.8), (148.2, -41.0), (147.8, -43.4), (145.4, -43.2), (144.8, -40.8),
    ],
    "japan": [
        (130, 31.5), (132, 33), (135, 34), (140, 35.5), (141.5, 39), (141.5, 41.5),
        (145, 43.5), (142, 45), (140, 42.5), (139, 38), (136, 36.5), (131, 34.5), (130, 31.5),
    ],
    "sumatra_java": [
        (95.5, 5.5), (99, 3), (105, -5.5), (114.5, -8.5), (114, -7), (106, -5.5),
        (102, 0), (96, 4.5), (95.5, 5.5),
    ],
    "borneo": [
        (109.5, 1.5), (116, 6.5), (119, 1.5), (116, -3.5), (110, -2.5), (109.5, 1.5),
    ],
    "philippines": [
        (120, 14), (122, 18.5), (124, 14), (126, 7), (123, 6), (120, 14),
    ],
    "new_guinea": [
        (132, -2), (141, -2.5), (148, -6.5), (150, -10.5), (145, -8.5), (138, -8), (132, -4), (132, -2),
    ],
    "new_zealand_s": [
        (166.5, -46), (171, -44.5), (174, -41.5), (171.5, -41), (168, -43.5), (166.5, -46),
    ],
    "new_zealand_n": [
        (173, -35), (175, -36.5), (178, -37.5), (176, -41), (174, -39.5), (173, -35),
    ],
    "cuba": [
        (-84.5, 22), (-79, 23), (-74.5, 20.5), (-77, 19.8), (-82, 22), (-84.5, 22),
    ],
    "sri_lanka": [
        (79.8, 6.0), (81.8, 7.0), (80.5, 9.7), (79.7, 8.0), (79.8, 6.0),
    ],
}

# Enclosed basin & sea cutouts (lon, lat)
BASIN_CUTOUTS: dict[str, tuple[list[tuple[float, float]], float]] = {
    # Caspian Sea: enclosed basin (elev < 0, NOT connected to global ocean)
    "caspian_sea": (
        [
            (47.0, 46.8), (52.5, 46.8), (54.5, 43.0), (53.8, 39.0),
            (53.0, 36.7), (49.5, 37.2), (48.5, 40.5), (47.2, 43.5), (47.0, 46.8),
        ],
        -0.03,
    ),
    # Black Sea (connected loosely to Mediterranean, shallow depression)
    "black_sea": (
        [
            (27.8, 42.0), (31.0, 46.2), (37.5, 46.0), (41.6, 42.5),
            (41.0, 41.0), (35.0, 42.0), (28.5, 41.2), (27.8, 42.0),
        ],
        -1.2,
    ),
}


# Major mountain belts & ice sheets: list of (lon0, lat0, lon1, lat1, width_deg, peak_km)
RIDGE_BELTS: list[tuple[float, float, float, float, float, float]] = [
    # Himalaya / Karakoram / Tibetan Plateau
    (73, 35, 96, 28, 3.8, 5.2),
    (78, 33, 98, 32, 6.5, 3.6),   # Tibet plateau broad uplift
    (74, 39, 92, 41, 2.5, 2.6),   # Tien Shan
    # Andes
    (-76, 8, -77, -5, 2.3, 3.5),
    (-77, -5, -69, -22, 2.5, 4.2),
    (-69, -22, -71, -42, 2.2, 3.6),
    (-71, -42, -73, -53, 1.8, 2.2),
    # Rockies & Sierra Madre
    (-130, 58, -113, 45, 4.0, 2.2),
    (-113, 45, -106, 33, 4.2, 2.4),
    (-106, 30, -98, 19, 2.6, 1.9),
    # Sierra Nevada / Cascades
    (-122, 48, -118, 36, 2.0, 1.8),
    # Alps & Pyrenees & Caucasus & Zagros
    (6, 45.5, 15, 47.0, 1.8, 2.6),
    (-2, 43.0, 3, 42.3, 1.3, 1.9),
    (40, 43.5, 48, 40.8, 1.6, 2.5),
    (45, 35.0, 56, 28.0, 2.4, 2.1),
    # Iranian plateau & Anatolian plateau
    (50, 33.0, 62, 34.0, 4.0, 1.4),
    (30, 39.0, 41, 39.5, 2.5, 1.3),
    # East African Rift / Ethiopian Highlands
    (37, 13.0, 40, 6.0, 2.8, 2.4),
    (35, 2.0, 36, -12.0, 2.5, 1.4),
    # Atlas & Urals & Appalachians & Scandinavian Mts
    (-7, 31.0, 5, 35.5, 1.8, 1.9),
    (59, 64.0, 60, 52.0, 1.8, 1.2),
    (-83, 35.0, -70, 45.0, 2.2, 0.9),
    (6, 60.0, 19, 68.5, 2.0, 1.3),
    # Eastern Australian Highlands
    (147, -36.0, 151, -24.0, 2.0, 1.0),
    # Altai / Verkhoyansk
    (86, 49.0, 100, 46.0, 2.5, 2.1),
    (128, 63.0, 146, 66.0, 2.8, 1.6),
    # Greenland ice sheet spine
    (-44, 65.0, -38, 78.0, 7.0, 2.6),
]


def _seg_dist_deg(lon: np.ndarray, lat: np.ndarray, lon0: float, lat0: float, lon1: float, lat1: float) -> np.ndarray:
    """Approximate great-circle-like angular distance (deg) from points to a segment."""
    cos_m = math.cos(math.radians(0.5 * (lat0 + lat1)))
    dx = (lon1 - lon0) * cos_m
    dy = lat1 - lat0
    seg2 = dx * dx + dy * dy + 1e-12
    px = (lon - lon0) * cos_m
    py = lat - lat0
    t = np.clip((px * dx + py * dy) / seg2, 0.0, 1.0)
    ex = px - t * dx
    ey = py - t * dy
    return np.sqrt(ex * ex + ey * ey)


def _antarctica_coast_lat(lon_deg: np.ndarray) -> np.ndarray:
    """Approximate Antarctic coastline latitude (deg) with Peninsula & Ross/Weddell embayments."""
    base = -70.0 + 3.5 * np.cos(np.radians(lon_deg - 45.0))
    # East Antarctica bulges closer to 66S
    east = 3.2 * np.exp(-((lon_deg - 105.0) / 48.0) ** 2)
    # Ross Sea embayment around 175E / -175W
    dlon_ross = ((lon_deg - 178.0 + 180.0) % 360.0) - 180.0
    ross = -7.0 * np.exp(-(dlon_ross / 18.0) ** 2)
    # Weddell Sea embayment around -42W
    weddell = -6.0 * np.exp(-((lon_deg + 42.0) / 16.0) ** 2)
    # Antarctic Peninsula around -62W
    pen = 9.0 * np.exp(-((lon_deg + 63.0) / 7.5) ** 2)
    return np.clip(base + east + ross + weddell + pen, -79.0, -63.0)


def compute_connected_ocean(is_water: np.ndarray, nbrs: np.ndarray) -> np.ndarray:
    """Flood-fill the largest connected component of water cells on the 4-neighbor sphere graph."""
    n = len(is_water)
    visited = np.zeros(n, dtype=bool)
    best_comp: list[int] = []
    water_idx = np.flatnonzero(is_water)

    # Seed from largest open-ocean regions first (fast BFS)
    for start in water_idx:
        s = int(start)
        if visited[s]:
            continue
        queue = [s]
        visited[s] = True
        head = 0
        while head < len(queue):
            u = queue[head]
            head += 1
            for v in nbrs[u]:
                vi = int(v)
                if is_water[vi] and not visited[vi]:
                    visited[vi] = True
                    queue.append(vi)
        if len(queue) > len(best_comp):
            best_comp = queue

    connected = np.zeros(n, dtype=np.uint8)
    if best_comp:
        connected[np.asarray(best_comp, dtype=np.int32)] = 1
    return connected


def generate_earth_mask(out_dir: Path) -> dict:
    dirs = healpix_pix2vec(ORDER)
    lon = np.degrees(np.arctan2(dirs[:, 1].astype(np.float64), dirs[:, 0].astype(np.float64)))
    lat = np.degrees(np.arcsin(np.clip(dirs[:, 2].astype(np.float64), -1.0, 1.0)))
    pts = np.column_stack([lon, lat])

    is_land = np.zeros(N_CELLS, dtype=bool)
    for name, poly in LAND_POLYGONS.items():
        path = MplPath(np.asarray(poly, dtype=np.float64))
        is_land |= path.contains_points(pts)

    # Antarctica
    ant_coast = _antarctica_coast_lat(lon)
    is_antarctica = lat <= ant_coast
    is_land |= is_antarctica

    # Carve out basins (Caspian Sea enclosed, Black Sea shallow)
    elev = np.where(is_land, 0.35, -3.8).astype(np.float64)
    in_caspian = np.zeros(N_CELLS, dtype=bool)
    for name, (poly, depth_km) in BASIN_CUTOUTS.items():
        path = MplPath(np.asarray(poly, dtype=np.float64))
        mask = path.contains_points(pts)
        is_land[mask] = False
        elev[mask] = depth_km
        if name == "caspian_sea":
            in_caspian = mask

    # Smooth continental shelf apron on ocean & gentle interior relief on land via neighbor diffusion
    nbrs = build_neighbors_4(dirs, ORDER)
    land_f = is_land.astype(np.float32)
    apron = land_f.copy()
    for _ in range(5):
        apron = 0.5 * apron + 0.125 * (
            apron[nbrs[:, 0]] + apron[nbrs[:, 1]] + apron[nbrs[:, 2]] + apron[nbrs[:, 3]]
        )

    # Ocean floor: abyssal plain sloping up near coasts
    ocean_elev = -4.0 + 3.4 * (apron ** 1.4)
    ocean_elev = np.minimum(ocean_elev, -0.08)

    # Land baseline + mild low-frequency craton undulation + major mountain belts
    x, y, z = dirs[:, 0].astype(np.float64), dirs[:, 1].astype(np.float64), dirs[:, 2].astype(np.float64)
    undul = (
        0.16 * np.sin(4.2 * x - 2.3 * y + 1.8 * z)
        + 0.12 * np.cos(6.5 * y + 3.1 * z - 1.5 * x)
        + 0.08 * np.sin(9.0 * z - 4.0 * x + 2.7 * y)
    )
    land_elev = 0.25 + 0.35 * np.maximum(0.0, 1.0 - apron) + 0.25 * (apron) + undul
    # Antarctica broad ice dome (~2.2-3.4 km)
    land_elev = np.where(
        is_antarctica,
        0.6 + 2.6 * np.clip((-lat - 67.0) / 16.0, 0.0, 1.0) ** 0.75,
        land_elev,
    )

    # Add major orogenic belts
    ridge_add = np.zeros(N_CELLS, dtype=np.float64)
    for lon0, lat0, lon1, lat1, width_deg, peak_km in RIDGE_BELTS:
        d = _seg_dist_deg(lon, lat, lon0, lat0, lon1, lat1)
        ridge_add += peak_km * np.exp(-0.5 * (d / width_deg) ** 2)
    land_elev += ridge_add
    land_elev = np.clip(land_elev, 0.05, 6.8)

    # Combine land / ocean / Caspian
    elev = np.where(is_land, land_elev, ocean_elev)
    elev = np.where(in_caspian, -0.03, elev)
    elev_f32 = elev.astype(np.float32)

    # Compute topologically exact connected ocean on the 4-neighbor sphere graph
    is_water = elev_f32 < 0.0
    connected_ocean = compute_connected_ocean(is_water, nbrs)
    # Force Caspian Sea explicitly disconnected if a coarse diagonal cell touched Black Sea
    connected_ocean[in_caspian] = 0

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "elev_km.f32").write_bytes(elev_f32.tobytes())
    (out_dir / "connected_ocean.u8").write_bytes(connected_ocean.tobytes())

    ocean_frac = float(np.mean(connected_ocean > 0))
    land_frac = float(np.mean(elev_f32 >= 0.0))
    enclosed_water = int(np.sum((elev_f32 < 0.0) & (connected_ocean == 0)))
    meta = {
        "order": ORDER,
        "nside": NSIDE,
        "cells": N_CELLS,
        "land_fraction": round(land_frac, 4),
        "connected_ocean_fraction": round(ocean_frac, 4),
        "enclosed_water_cells": enclosed_water,
        "elev_min_km": round(float(elev_f32.min()), 3),
        "elev_max_km": round(float(elev_f32.max()), 3),
        "elev_land_mean_km": round(float(elev_f32[elev_f32 >= 0.0].mean()), 3),
        "elev_ocean_mean_km": round(float(elev_f32[connected_ocean > 0].mean()), 3),
        "files": {
            "elev_km": "elev_km.f32",
            "connected_ocean": "connected_ocean.u8",
        },
    }
    (out_dir / "earth_mask_meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")

    # Quick equirectangular preview
    w, h = 1024, 512
    xs = (np.arange(w, dtype=np.float64) + 0.5) / w
    ys = (np.arange(h, dtype=np.float64) + 0.5) / h
    lon_g, lat_g = np.meshgrid((xs - 0.5) * 2.0 * math.pi, (0.5 - ys) * math.pi)
    c_lat = np.cos(lat_g)
    gdirs = np.stack([c_lat * np.cos(lon_g), c_lat * np.sin(lon_g), np.sin(lat_g)], axis=-1)
    gpix = healpix_vec2pix(gdirs, ORDER)
    e_img = elev_f32[gpix]
    o_img = connected_ocean[gpix]

    fig, axes = plt.subplots(1, 2, figsize=(14, 4.2), facecolor="#11161d")
    extent = [-180, 180, -90, 90]
    im0 = axes[0].imshow(e_img, extent=extent, origin="upper", cmap="terrain", vmin=-4.5, vmax=5.5)
    axes[0].contour(
        np.linspace(-180, 180, w), np.linspace(90, -90, h),
        (e_img >= 0.0).astype(float), levels=[0.5], colors="black", linewidths=0.5,
    )
    axes[0].set_title(f"Earth o6 Elevation (km) | land={land_frac:.1%}", color="white", fontsize=11)
    cb0 = fig.colorbar(im0, ax=axes[0], shrink=0.82)
    cb0.ax.yaxis.set_tick_params(color="white")
    plt.setp(cb0.ax.get_yticklabels(), color="white", fontsize=8)

    im1 = axes[1].imshow(o_img, extent=extent, origin="upper", cmap="RdBu", vmin=0, vmax=1)
    axes[1].set_title(
        f"Connected Ocean Mask | ocean={ocean_frac:.1%}, enclosed={enclosed_water} cells",
        color="white", fontsize=11,
    )
    for ax in axes:
        ax.set_facecolor("#11161d")
        ax.tick_params(colors="white", labelsize=8)
        ax.set_xticks([-180, -120, -60, 0, 60, 120, 180])
        ax.set_yticks([-90, -60, -30, 0, 30, 60, 90])
        ax.grid(color="white", alpha=0.12, linewidth=0.5)
    fig.tight_layout()
    fig.savefig(out_dir / "earth_mask_preview.png", dpi=140, facecolor=fig.get_facecolor())
    plt.close(fig)
    return meta


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate coarse order-6 nested HEALPix Earth mask.")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("build/planetgen_captures/2026-12-22/earth_mask_o6"),
        help="Output directory for elev_km.f32 and connected_ocean.u8",
    )
    args = parser.parse_args()
    meta = generate_earth_mask(args.out_dir)
    print(json.dumps(meta, indent=2))


if __name__ == "__main__":
    main()
