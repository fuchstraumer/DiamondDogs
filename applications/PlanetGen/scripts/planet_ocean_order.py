"""Ocean floor order metrics for PlanetGen .pghp dumps: isochron coherence and isochron fragmentation.

A healthy ocean floor is ordered: crust age grows steadily away from the ridges, so the isochrons (lines of equal age)
are long and parallel. Instability (fake ridges, stranded shards, bad splits) breaks that order into short isochrons
that point every way. These two metrics measure the order, not the spread of ages:

- **Isochron coherence** (0..1): the age gradient direction at each ocean cell, compared with its neighborhood
  (a structure tensor, the same measure that fingerprint software uses for ridge flow). 1 = parallel isochrons,
  0 = directions everywhere. Computed at a coarser analysis order, only between cells of one plate (age jumps at
  plate boundaries are not isochrons), then smoothed over about --smooth-iters neighbor steps.
- **Isochron fragmentation**: ocean age is cut into bands of --band-my. Each band splits into connected pieces. A clean
  floor has a few long bands; buzz makes many small pieces. Pieces smaller than --small-cells are "fragments".

- **Defect alignment**: defects are cells with coherence below 0.5. Earth's defects are fracture zones, straight
  flowlines along the spreading direction, so they run parallel to the age gradient. The alignment is |cos| between a
  defect line and the background age gradient: Earth 0.76, random directions 0.64 (2/pi).

CLI: writes `coherence_ee_NNNN.png`, `isochron_ee_NNNN.png` and `defects_ee_NNNN.png` next to each `state_NNNN.pghp` in a run folder (the
inspector finds them by name), plus `ocean_order.csv` with one row of scalars per dump.

    python planet_ocean_order.py <run_dir> --width 4096 --height 2048 --analysis-order 8 --smooth-iters 40
        --band-my 10 --small-cells 64 --jobs 6
"""

from __future__ import annotations

import argparse
import csv
import math
import os
import re
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from typing import Any

import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from planet_healpix_analysis import (  # noqa: E402
    PGHP_FLAG_ALIVE,
    PGHP_FLAG_CONTINENTAL,
    get_healpix_geometry,
    load_pghp,
)

EARTH_RADIUS_KM = 6370.0

# Gradient weight: w = |g| / (|g| + GRADIENT_SOFT). 0.01 My/km is a half rate of 100 km/My, so normal spreading
# gradients (0.02-0.1 My/km) count almost fully and flat old crust counts little.
GRADIENT_SOFT_MY_PER_KM = 0.01

# Below this mean weight, a neighborhood has no usable gradient (flat crust): coherence is undefined there.
MIN_MEAN_WEIGHT = 0.1

_PGHP_RE = re.compile(r"^state_(?P<idx>\d{3,6})\.pghp$")


# ----------------------------------------------------------------------------------------------------------------------
# Geometry


def unit_vectors(order: int) -> np.ndarray:
    z, phi, _ = get_healpix_geometry(order)
    s = np.sqrt(np.maximum(0.0, 1.0 - z * z))
    return np.stack([s * np.cos(phi), s * np.sin(phi), z], axis=1)


def _spread_bits(v: np.ndarray) -> np.ndarray:
    v = v.astype(np.uint64)
    v = (v | (v << np.uint64(8))) & np.uint64(0x00FF00FF)
    v = (v | (v << np.uint64(4))) & np.uint64(0x0F0F0F0F)
    v = (v | (v << np.uint64(2))) & np.uint64(0x33333333)
    v = (v | (v << np.uint64(1))) & np.uint64(0x55555555)
    return v


def vec_to_pix(d: np.ndarray, order: int) -> np.ndarray:
    """Vectorized HealpixVecToPix (HEALPix.slang; the same branches as planet_inspector.healpix_vec_to_pix)."""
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
    return (face << np.uint64(2 * order)) | _spread_bits(fx) | (_spread_bits(fy) << np.uint64(1))


def equal_earth_pixel_cells(width: int, height: int, order: int) -> np.ndarray:
    """HEALPix cell under each pixel of an Equal Earth map (RenderMap.slang ProjectUvToSphere, center 0), -1 off-globe.

    Pixel centers: u = (x + 0.5) / width, v = (y + 0.5) / height, as the inspector probes them.
    """
    a1, a2, a3, a4 = 1.340264, -0.081106, 0.000893, 0.003796
    m_factor = 0.8660254037844386
    max_theta = math.pi / 3.0
    mt2 = max_theta * max_theta
    mt6 = mt2 * mt2 * mt2
    y_max = max_theta * (a1 + a2 * mt2 + mt6 * (a3 + a4 * mt2))
    x_max = (4.0 * m_factor * math.pi) / (3.0 * a1)
    proj_aspect = x_max / y_max
    map_aspect = float(width) / float(height)

    u = (np.arange(width) + 0.5) / width
    v = (np.arange(height) + 0.5) / height
    uu, vv = np.meshgrid(u, v)
    nx = (uu - 0.5) * 2.0
    ny = (0.5 - vv) * 2.0

    if map_aspect > proj_aspect:
        nx = nx * (map_aspect / proj_aspect)
    else:
        ny = ny * (proj_aspect / map_aspect)

    x = nx * x_max
    y = ny * y_max
    valid = np.abs(y) <= y_max
    theta = np.clip(y / a1, -max_theta, max_theta)

    for _ in range(6):
        t2 = theta * theta
        t6 = t2 * t2 * t2
        f_val = theta * (a1 + a2 * t2 + t6 * (a3 + a4 * t2)) - y
        df_val = a1 + 3.0 * a2 * t2 + t6 * (7.0 * a3 + 9.0 * a4 * t2)
        theta = np.clip(theta - f_val / df_val, -max_theta, max_theta)

    t2 = theta * theta
    t6 = t2 * t2 * t2
    df_val = a1 + 3.0 * a2 * t2 + t6 * (7.0 * a3 + 9.0 * a4 * t2)
    delta_lon = (3.0 * x * df_val) / (4.0 * m_factor * np.maximum(np.cos(theta), 1.0e-6))
    valid &= np.abs(delta_lon) <= math.pi
    sin_lat = np.clip(np.sin(theta) / m_factor, -1.0, 1.0)
    lon = delta_lon - 2.0 * math.pi * np.floor((delta_lon + math.pi) / (2.0 * math.pi))
    cos_lat = np.sqrt(np.maximum(1.0 - sin_lat * sin_lat, 0.0))
    d = np.stack([cos_lat * np.cos(lon), cos_lat * np.sin(lon), sin_lat], axis=-1)
    cells = vec_to_pix(d, order).astype(np.int64)
    return np.where(valid, cells, -1)


# ----------------------------------------------------------------------------------------------------------------------
# Metrics


def ocean_mask(cells: np.ndarray) -> np.ndarray:
    flags = cells["flags"]
    return ((flags & PGHP_FLAG_ALIVE) != 0) & ((flags & PGHP_FLAG_CONTINENTAL) == 0)


def isochron_coherence(cells: np.ndarray, order: int, analysis_order: int, smooth_iters: int) -> np.ndarray:
    """Coherence per cell at `order` (NaN on land and on flat crust), computed at `analysis_order` and expanded."""
    parent = parent_fields(cells, order, analysis_order)
    coherence, _ = age_coherence(parent, smooth_iters)
    return expand_to_cells(cells, coherence, parent["children"])


def parent_fields(cells: np.ndarray, order: int, analysis_order: int) -> dict[str, Any]:
    """Ocean age, ocean mask and plate at `analysis_order` (NESTED: parent k owns children k * c .. k * c + c - 1)."""
    children = 1 << (2 * (order - analysis_order))
    ocean = ocean_mask(cells)
    ocean_kids = ocean.reshape(-1, children)
    count = ocean_kids.sum(axis=1)
    age = np.where(ocean, cells["crust_age_my"], 0.0).reshape(-1, children).sum(axis=1) / np.maximum(count, 1)
    first_ocean = np.argmax(ocean_kids, axis=1)
    _, _, nb = get_healpix_geometry(analysis_order)
    return {
        "children": children,
        "age": age,
        "ocean": count * 2 >= children,
        "plate": cells["owner_plate"].reshape(-1, children)[np.arange(count.size), first_ocean],
        "p": unit_vectors(analysis_order),
        "nb": nb,
    }


def expand_to_cells(cells: np.ndarray, parent_value: np.ndarray, children: int) -> np.ndarray:
    return np.where(ocean_mask(cells), np.repeat(parent_value, children), np.nan)


def tangent_gradient(parent: dict[str, Any], field: np.ndarray, valid: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Gradient (per km, tangent to the sphere) of `field`, only between `valid` cells of one plate. Needs 3 of 4."""
    p = parent["p"]
    nb = parent["nb"]
    plate = parent["plate"]
    grad = np.zeros_like(p)
    norm = np.zeros(p.shape[0])
    used = np.zeros(p.shape[0], dtype=np.int32)

    for k in range(4):
        n = nb[:, k]
        ok = valid & valid[n] & (plate == plate[n])
        t = p[n] - p
        t -= np.sum(t * p, axis=1, keepdims=True) * p
        t *= EARTH_RADIUS_KM
        df = field[n] - field
        grad += np.where(ok[:, None], df[:, None] * t, 0.0)
        norm += np.where(ok, np.sum(t * t, axis=1), 0.0)
        used += ok

    # Least squares for a symmetric 4-neighbor stencil: g = 2 * sum(df * t) / sum(|t|^2)
    has = valid & (used >= 3)
    grad = np.where(has[:, None], 2.0 * grad / np.maximum(norm, 1e-12)[:, None], 0.0)
    return grad, has


def smoothed_tensor(parent: dict[str, Any], unit: np.ndarray, w: np.ndarray, keep: np.ndarray,
                    smooth_iters: int) -> tuple[np.ndarray, np.ndarray]:
    """Structure tensor sum(w * u u^T) smoothed over `keep` neighbors: (n, 3, 3) and the mean weight."""
    nb = parent["nb"]
    ux, uy, uz = unit[:, 0], unit[:, 1], unit[:, 2]
    # The last channel counts the kept cells, so the mean weight near a coast is not diluted by the land around it.
    k = keep.astype(np.float64)
    tensor = np.stack([w * ux * ux, w * ux * uy, w * ux * uz, w * uy * uy, w * uy * uz, w * uz * uz, w, k], axis=1)

    for _ in range(smooth_iters):
        tensor = (tensor + tensor[nb[:, 0]] + tensor[nb[:, 1]] + tensor[nb[:, 2]] + tensor[nb[:, 3]]) * 0.2
        tensor *= k[:, None]

    m = np.empty((unit.shape[0], 3, 3))
    m[:, 0, 0] = tensor[:, 0]
    m[:, 0, 1] = m[:, 1, 0] = tensor[:, 1]
    m[:, 0, 2] = m[:, 2, 0] = tensor[:, 2]
    m[:, 1, 1] = tensor[:, 3]
    m[:, 1, 2] = m[:, 2, 1] = tensor[:, 4]
    m[:, 2, 2] = tensor[:, 5]
    return m, tensor[:, 6] / np.maximum(tensor[:, 7], 1e-12)


def tensor_coherence(m: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """(coherence, dominant direction) of each 3x3 tangent tensor. The smallest eigenvalue is the normal (near 0)."""
    values, vectors = np.linalg.eigh(m)
    l1, l2 = values[:, 2], values[:, 1]
    return (l1 - l2) / np.maximum(l1 + l2, 1e-12), vectors[:, :, 2]


def age_coherence(parent: dict[str, Any], smooth_iters: int) -> tuple[np.ndarray, np.ndarray]:
    """Isochron coherence per parent cell (NaN on land and flat crust), and the dominant age gradient direction."""
    grad, has = tangent_gradient(parent, parent["age"], parent["ocean"])
    mag = np.linalg.norm(grad, axis=1)
    unit = grad / np.maximum(mag, 1e-12)[:, None]
    w = np.where(has, mag / (mag + GRADIENT_SOFT_MY_PER_KM), 0.0)
    m, weight = smoothed_tensor(parent, unit, w, parent["ocean"], smooth_iters)
    coherence, direction = tensor_coherence(m)
    coherence = np.where(parent["ocean"] & (weight >= MIN_MEAN_WEIGHT), coherence, np.nan)
    return coherence, direction


# Defects: cells where isochron coherence is below DEFECT_COHERENCE. Earth's defects are fracture zones: straight
# lines along the spreading direction (flowlines), so they run parallel to the age gradient. A defect line's direction
# comes from the gradient of the defect field (1 - coherence); the background age gradient from a 3x wider smoothing.
DEFECT_COHERENCE = 0.5
DEFECT_GRADIENT_SOFT_PER_KM = 0.002
ALIGNED_COS = math.cos(math.radians(30.0))


def defect_fields(parent: dict[str, Any], smooth_iters: int) -> dict[str, np.ndarray]:
    """Per parent cell: coherence, defect strength, alignment |cos| to the age gradient, defect line straightness."""
    coherence, _ = age_coherence(parent, smooth_iters)
    _, background = age_coherence(parent, 3 * smooth_iters)
    defined = ~np.isnan(coherence)
    defect = np.where(defined, 1.0 - coherence, 0.0)

    grad, has = tangent_gradient(parent, defect, defined)
    mag = np.linalg.norm(grad, axis=1)
    unit = grad / np.maximum(mag, 1e-12)[:, None]
    w = np.where(has, mag / (mag + DEFECT_GRADIENT_SOFT_PER_KM), 0.0)
    m, _ = smoothed_tensor(parent, unit, w, defined, max(smooth_iters // 4, 1))
    straightness, normal = tensor_coherence(m)

    # The defect line runs across its own gradient: direction = p x normal
    p = parent["p"]
    line = np.cross(p, normal)
    line /= np.maximum(np.linalg.norm(line, axis=1), 1e-12)[:, None]
    alignment = np.abs(np.sum(line * background, axis=1))
    is_defect = defined & (coherence < DEFECT_COHERENCE)
    return {
        "coherence": coherence,
        "is_defect": is_defect,
        "strength": defect,
        "alignment": np.where(is_defect, alignment, np.nan),
        "straightness": np.where(is_defect, straightness, np.nan),
    }


def defect_scalars(fields: dict[str, np.ndarray]) -> dict[str, float]:
    """Area-weighted over defect cells. Random directions give alignment 2/pi = 0.637 and aligned share 1/3."""
    is_defect = fields["is_defect"]
    defined = ~np.isnan(fields["coherence"])

    if not is_defect.any():
        return {"defect_frac": 0.0, "defect_alignment": float("nan"), "defect_aligned_share": float("nan"),
                "defect_straightness": float("nan")}

    a = fields["alignment"][is_defect]
    return {
        "defect_frac": float(is_defect.sum() / max(defined.sum(), 1)),
        "defect_alignment": float(np.mean(a)),
        "defect_aligned_share": float(np.mean(a >= ALIGNED_COS)),
        "defect_straightness": float(np.median(fields["straightness"][is_defect])),
    }


def isochron_fragments(cells: np.ndarray, order: int, band_my: float) -> tuple[np.ndarray, np.ndarray]:
    """Per cell: (band index or -1 on land, size in cells of its connected band piece or 0 on land)."""
    ocean = ocean_mask(cells)
    band = np.where(ocean, np.floor(cells["crust_age_my"] / band_my).astype(np.int64), -1)
    _, _, nb = get_healpix_geometry(order)
    rows = []
    cols = []

    for k in (1, 2):  # (0, +1) and (+1, 0): each undirected edge once
        n = nb[:, k]
        ok = ocean & (band == band[n])
        idx = np.nonzero(ok)[0]
        rows.append(idx)
        cols.append(n[idx])

    r = np.concatenate(rows)
    c = np.concatenate(cols)
    graph = coo_matrix((np.ones(r.size, dtype=np.int8), (r, c)), shape=(band.size, band.size))
    _, labels = connected_components(graph, directed=False)
    sizes = np.bincount(labels)
    size = np.where(ocean, sizes[labels], 0)
    return band, size


def ocean_order_scalars(coherence: np.ndarray, size: np.ndarray, ocean: np.ndarray, order: int,
                        small_cells: int) -> dict[str, float]:
    cell_km2 = 4.0 * math.pi * EARTH_RADIUS_KM ** 2 / (12 * 4 ** order)
    ocean_n = max(int(ocean.sum()), 1)
    defined = ~np.isnan(coherence)
    coh = coherence[defined]
    # pieces: count each connected piece once (sum of 1/size over its cells)
    pieces = float(np.sum(1.0 / size[ocean]))
    return {
        "coherence_median": float(np.median(coh)) if coh.size else float("nan"),
        "coherence_low_frac": float(np.mean(coh < 0.5)) if coh.size else float("nan"),
        "coherence_defined_frac": float(defined.sum() / ocean_n),
        "isochron_pieces_per_mkm2": pieces / (ocean_n * cell_km2 / 1.0e6),
        "isochron_fragment_frac": float(np.sum(ocean & (size < small_cells)) / ocean_n),
    }


# Settings for planet_regression.py, chosen so that orders 7, 8 and 9 give comparable numbers: coherence at order 7
# (51 km cells, ~115 km smoothing), 10 My bands, fragments below ~10,000 km^2. The inspector layers use finer settings
# (see the CLI line in the module docstring), so their CSV values differ from these.
REGRESSION_ANALYSIS_ORDER = 7
REGRESSION_SMOOTH_ITERS = 10
REGRESSION_BAND_MY = 10.0
REGRESSION_FRAGMENT_KM2 = 10000.0


def ocean_order_report(path: str) -> dict[str, float]:
    header, cells = load_pghp(path)
    return ocean_order_cells_report(cells, header["order"])


def ocean_order_cells_report(cells: np.ndarray, order: int) -> dict[str, float]:
    cell_km2 = 4.0 * math.pi * EARTH_RADIUS_KM ** 2 / (12 * 4 ** order)
    small_cells = max(int(math.ceil(REGRESSION_FRAGMENT_KM2 / cell_km2)), 1)
    parent = parent_fields(cells, order, min(order, REGRESSION_ANALYSIS_ORDER))
    fields = defect_fields(parent, REGRESSION_SMOOTH_ITERS)
    coherence = expand_to_cells(cells, fields["coherence"], parent["children"])
    _, size = isochron_fragments(cells, order, REGRESSION_BAND_MY)
    scalars = ocean_order_scalars(coherence, size, ocean_mask(cells), order, small_cells)
    scalars.update(defect_scalars(fields))
    return scalars


# ----------------------------------------------------------------------------------------------------------------------
# Rendering

LAND_RGB = np.array([72, 72, 72], dtype=np.uint8)
OFF_GLOBE_RGB = np.array([0, 0, 0], dtype=np.uint8)
FLAT_RGB = np.array([22, 28, 46], dtype=np.uint8)

# Coherence ramp: buzz (0) is bright, order (1) recedes to dark teal.
COHERENCE_STOPS = np.array([0.0, 0.3, 0.5, 0.7, 1.0])
COHERENCE_RGB = np.array([[255, 40, 120], [255, 120, 40], [235, 210, 70], [60, 140, 130], [18, 52, 70]], dtype=np.float64)

BAND_EVEN_RGB = np.array([38, 74, 118], dtype=np.uint8)
BAND_ODD_RGB = np.array([70, 118, 160], dtype=np.uint8)
FRAGMENT_RGB = np.array([255, 70, 50], dtype=np.uint8)


def coherence_colors(coherence: np.ndarray, ocean: np.ndarray) -> np.ndarray:
    rgb = np.empty(coherence.shape + (3,), dtype=np.uint8)
    value = np.nan_to_num(coherence, nan=0.0)

    for ch in range(3):
        rgb[:, ch] = np.interp(value, COHERENCE_STOPS, COHERENCE_RGB[:, ch]).astype(np.uint8)

    rgb[ocean & np.isnan(coherence)] = FLAT_RGB
    rgb[~ocean] = LAND_RGB
    return rgb


def isochron_colors(band: np.ndarray, size: np.ndarray, ocean: np.ndarray, small_cells: int) -> np.ndarray:
    rgb = np.where((band % 2 == 0)[:, None], BAND_EVEN_RGB, BAND_ODD_RGB).astype(np.uint8)
    rgb[ocean & (size < small_cells)] = FRAGMENT_RGB
    rgb[~ocean] = LAND_RGB
    return rgb


DEFECT_ALIGNED_RGB = np.array([60, 225, 255], dtype=np.float64)
DEFECT_ACROSS_RGB = np.array([255, 60, 200], dtype=np.float64)
DEFECT_NONE_RGB = np.array([20, 36, 52], dtype=np.uint8)


def defect_colors(fields: dict[str, np.ndarray], children: int, ocean: np.ndarray) -> np.ndarray:
    """Defects colored by alignment to the age gradient: cyan = along it (flowline, like a fracture zone), magenta =
    across it or folded back. Brighter = stronger defect. Ordered ocean is dark."""
    alignment = np.nan_to_num(fields["alignment"], nan=0.0)
    mix = np.clip((alignment - 0.5) / (ALIGNED_COS - 0.5), 0.0, 1.0)[:, None]
    rgb = DEFECT_ACROSS_RGB * (1.0 - mix) + DEFECT_ALIGNED_RGB * mix
    strength = np.clip((fields["strength"] - (1.0 - DEFECT_COHERENCE)) / DEFECT_COHERENCE, 0.0, 1.0)
    rgb *= (0.45 + 0.55 * strength)[:, None]
    parent_rgb = np.where(fields["is_defect"][:, None], rgb, DEFECT_NONE_RGB).astype(np.uint8)
    out = np.repeat(parent_rgb, children, axis=0)
    out[~ocean] = LAND_RGB
    return out


def write_map(path: str, cell_rgb: np.ndarray, pixel_cells: np.ndarray) -> None:
    from PIL import Image

    image = np.where((pixel_cells >= 0)[..., None], cell_rgb[np.maximum(pixel_cells, 0)], OFF_GLOBE_RGB)
    Image.fromarray(image.astype(np.uint8), "RGB").save(path, compress_level=3)


# ----------------------------------------------------------------------------------------------------------------------
# CLI

_WORKER: dict[str, Any] = {}


def _init_worker(width: int, height: int, order: int) -> None:
    _WORKER["pixels"] = equal_earth_pixel_cells(width, height, order)


def process_dump(path: str, out_dir: str, idx_text: str, args: argparse.Namespace) -> dict[str, Any]:
    header, cells = load_pghp(path)
    order = header["order"]
    row: dict[str, Any] = {"frame": int(idx_text), "time_my": header["time_my"]}
    row.update(render_layers(cells, order, args, out_dir, idx_text, _WORKER["pixels"]))
    return row


def render_layers(cells: np.ndarray, order: int, args: argparse.Namespace, out_dir: str, suffix: str,
                  pixels: np.ndarray) -> dict[str, float]:
    """Writes coherence_ee_<suffix>.png, isochron_ee_<suffix>.png and defects_ee_<suffix>.png; returns the scalars."""
    ocean = ocean_mask(cells)
    parent = parent_fields(cells, order, args.analysis_order)
    fields = defect_fields(parent, args.smooth_iters)
    coherence = expand_to_cells(cells, fields["coherence"], parent["children"])
    band, size = isochron_fragments(cells, order, args.band_my)
    scalars = ocean_order_scalars(coherence, size, ocean, order, args.small_cells)
    scalars.update(defect_scalars(fields))
    write_map(os.path.join(out_dir, f"coherence_ee_{suffix}.png"), coherence_colors(coherence, ocean), pixels)
    write_map(os.path.join(out_dir, f"isochron_ee_{suffix}.png"),
              isochron_colors(band, size, ocean, args.small_cells), pixels)
    write_map(os.path.join(out_dir, f"defects_ee_{suffix}.png"),
              defect_colors(fields, parent["children"], ocean), pixels)
    return scalars


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("run_dir")
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--analysis-order", type=int, required=True)
    parser.add_argument("--smooth-iters", type=int, required=True)
    parser.add_argument("--band-my", type=float, required=True)
    parser.add_argument("--small-cells", type=int, required=True)
    parser.add_argument("--jobs", type=int, required=True)
    parser.add_argument("--frames", default="", help="optional comma list of frame numbers; empty = all dumps")
    args = parser.parse_args()

    dumps = []

    for name in sorted(os.listdir(args.run_dir)):
        m = _PGHP_RE.match(name)

        if m:
            dumps.append((m.group("idx"), os.path.join(args.run_dir, name)))

    if args.frames:
        wanted = {int(f) for f in args.frames.split(",")}
        dumps = [d for d in dumps if int(d[0]) in wanted]

    if not dumps:
        print("no state_NNNN.pghp dumps found", file=sys.stderr)
        return 1

    order = load_pghp(dumps[0][1])[0]["order"]
    started = time.perf_counter()
    rows = []

    with ProcessPoolExecutor(max_workers=args.jobs, initializer=_init_worker,
                             initargs=(args.width, args.height, order)) as pool:
        futures = [pool.submit(process_dump, path, args.run_dir, idx, args) for idx, path in dumps]

        for done, future in enumerate(futures, start=1):
            row = future.result()
            rows.append(row)
            print(f"[{done}/{len(futures)}] frame {row['frame']} t={row['time_my']:.1f} My  "
                  f"coh_med={row['coherence_median']:.3f} coh<0.5={row['coherence_low_frac']:.3f}  "
                  f"pieces/Mkm2={row['isochron_pieces_per_mkm2']:.2f} frag={row['isochron_fragment_frac']:.4f}  "
                  f"defects={row['defect_frac']:.3f} align={row['defect_alignment']:.3f}  "
                  f"({time.perf_counter() - started:.0f} s)", flush=True)

    csv_path = os.path.join(args.run_dir, "ocean_order.csv")
    exists = os.path.exists(csv_path) and not args.frames

    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        writer.writeheader()
        writer.writerows(sorted(rows, key=lambda r: r["frame"]))

    print(f"wrote {len(rows)} rows to {csv_path}{' (replaced)' if exists else ''}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
