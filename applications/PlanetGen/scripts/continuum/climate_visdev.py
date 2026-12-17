#!/usr/bin/env python3
"""
Climate, Precipitation, Bathymetry Filler, and Endless Space 2 Visdev Prototype.

Loads a PlanetContinuumSphere raw frame (T, volc, trait, damage) on nested HEALPix,
computes:
  1. Oceanic crust bathymetry filler (Pass 0) + volatile-inventory sea level
  2. Analytical obliquity insolation (P2 Legendre, 54.7 deg inversion) + diffusive EBM temperature
  3. Poincare-Hopf tangent surface wind (stream function psi + divergent potential phi)
  4. Upwind Smith-Barstad (2004) two-stage orographic precipitation & Foehn rain shadows
  5. Tier-1 Biome Cohesion (gamma) + Tier-2 Endless Space 2 Steppes 5-facies soft-RBF palette
     (keyed to Endless Space 2 Steppes key art) alongside an Earth Whittaker reference

Outputs:
  - visdev_sheet.png   : 3x2 labeled contact sheet (Temp, Wind, Precip, Bathymetry/Lithology,
                         Earth Whittaker, ES2 Steppes Facies)
  - steppes_hero.png   : high-resolution hillshaded ES2 Steppes equirectangular render

Example:
    C:\\Python313\\python.exe applications\\PlanetGen\\scripts\\continuum\\climate_visdev.py ^
        --run build\\planetgen_captures\\2026-12-08\\sweep_steppes_o7_lf55\\s3_o7_350my
"""

from __future__ import annotations

import argparse
import json
import math
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


R_EARTH_KM = 6371.0
T0_KM = 36.0
EPS_KM = 0.05
ELEV_PER_T = 1.0 - 2800.0 / 3300.0
OCEAN_FLOOR_KM = -4.0


# =============================================================================
# Vectorized Nested HEALPix (Gorski et al. 2005, matches Visual.slang)
# =============================================================================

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


def healpix_order_from_count(n_cells: int) -> int:
    if n_cells % 12 != 0:
        raise ValueError(f"Not a HEALPix cell count: {n_cells}")
    q = n_cells // 12
    order = int(round(math.log(q, 4)))
    if 12 * (4 ** order) != n_cells:
        raise ValueError(f"Not a power-of-4 HEALPix count: {n_cells}")
    return order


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

    # North polar cap
    nr_n = jr[north]
    z[north] = 1.0 - (nr_n.astype(np.float64) ** 2) / (3.0 * nside * nside)
    nr[north] = nr_n

    # Equatorial belt
    nr[eq] = nside
    z[eq] = (2 * nside - jr[eq]) * (2.0 / (3.0 * nside))
    kshift[eq] = (jr[eq] - nside) & 1

    # South polar cap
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

    # Equatorial belt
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

    # Polar caps (float64 polar-safe 1 - |z|)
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
    """Duff et al. (2017) branchless ONB on the unit sphere."""
    x = dirs[:, 0].astype(np.float64)
    y = dirs[:, 1].astype(np.float64)
    z = dirs[:, 2].astype(np.float64)
    s = np.where(z >= 0.0, 1.0, -1.0)
    a = -1.0 / (s + z)
    b = x * y * a
    b1 = np.stack([1.0 + s * x * x * a, s * b, -s * x], axis=-1).astype(np.float32)
    b2 = np.stack([b, s + y * y * a, -y], axis=-1).astype(np.float32)
    return b1, b2


def coarsen_nested(arr: np.ndarray, src_order: int, dst_order: int) -> np.ndarray:
    if dst_order >= src_order:
        return arr.copy()
    factor = 4 ** (src_order - dst_order)
    return arr.reshape(-1, factor).mean(axis=1).astype(np.float32)


def upsample_nested(arr: np.ndarray, src_order: int, dst_order: int) -> np.ndarray:
    if dst_order <= src_order:
        return arr.copy()
    factor = 4 ** (dst_order - src_order)
    return np.repeat(arr, factor).astype(np.float32)


def smooth_sphere_field(
    field: np.ndarray,
    nbrs: np.ndarray,
    sweeps: int,
    alpha: float = 0.5,
) -> np.ndarray:
    out = field.astype(np.float32).copy()
    for _ in range(sweeps):
        avg = 0.25 * (out[nbrs[:, 0]] + out[nbrs[:, 1]] + out[nbrs[:, 2]] + out[nbrs[:, 3]])
        out = (1.0 - alpha) * out + alpha * avg
    return out


def build_tangent_neighbors(dirs: np.ndarray, order: int) -> tuple[np.ndarray, np.ndarray, np.ndarray, float]:
    """Return 4 tangent-step neighbor indices (+/- b1, +/- b2), ONB (b1, b2), and step ds_km."""
    b1, b2 = duff_tangent_basis(dirs)
    cell_area = 4.0 * math.pi * (R_EARTH_KM ** 2) / len(dirs)
    dx_km = math.sqrt(cell_area)
    step_rad = 1.05 * dx_km / R_EARTH_KM

    p_xp = dirs + step_rad * b1
    p_xm = dirs - step_rad * b1
    p_yp = dirs + step_rad * b2
    p_ym = dirs - step_rad * b2
    p_xp /= np.linalg.norm(p_xp, axis=-1, keepdims=True)
    p_xm /= np.linalg.norm(p_xm, axis=-1, keepdims=True)
    p_yp /= np.linalg.norm(p_yp, axis=-1, keepdims=True)
    p_ym /= np.linalg.norm(p_ym, axis=-1, keepdims=True)

    nbrs = np.stack(
        [
            healpix_vec2pix(p_xp, order),
            healpix_vec2pix(p_xm, order),
            healpix_vec2pix(p_yp, order),
            healpix_vec2pix(p_ym, order),
        ],
        axis=-1,
    )
    return nbrs, b1, b2, dx_km


def sphere_grad_lap(
    field: np.ndarray,
    dirs: np.ndarray,
    nbrs: np.ndarray,
    b1: np.ndarray,
    b2: np.ndarray,
    dx_km: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    Exact 2x2 tangent gradient using actual neighbor chord displacements (no polar face-seam
    skew or Duff-basis aliasing), plus distance-weighted Laplacian.
    """
    f_xp = field[nbrs[:, 0]]
    f_xm = field[nbrs[:, 1]]
    f_yp = field[nbrs[:, 2]]
    f_ym = field[nbrs[:, 3]]

    # Actual chord vectors in km projected onto (b1, b2)
    dx_vec = (dirs[nbrs[:, 0]] - dirs[nbrs[:, 1]]) * R_EARTH_KM
    dy_vec = (dirs[nbrs[:, 2]] - dirs[nbrs[:, 3]]) * R_EARTH_KM

    a11 = np.sum(dx_vec * b1, axis=-1)
    a12 = np.sum(dx_vec * b2, axis=-1)
    a21 = np.sum(dy_vec * b1, axis=-1)
    a22 = np.sum(dy_vec * b2, axis=-1)
    det = a11 * a22 - a12 * a21
    inv_det = np.where(np.abs(det) > 1e-4, 1.0 / np.where(np.abs(det) > 1e-4, det, 1.0), 0.0)

    dfx = f_xp - f_xm
    dfy = f_yp - f_ym
    g1 = (a22 * dfx - a12 * dfy) * inv_det
    g2 = (-a21 * dfx + a11 * dfy) * inv_det

    grad3 = g1[:, None] * b1 + g2[:, None] * b2
    grad_mag = np.sqrt(g1 * g1 + g2 * g2)
    lap = (f_xp + f_xm + f_yp + f_ym - 4.0 * field) / ((1.05 * dx_km) ** 2)
    return grad3.astype(np.float32), grad_mag.astype(np.float32), lap.astype(np.float32)


# =============================================================================
# Pass 1: Oceanic Crust Bathymetry Filler (Pass 0) + Volatile Sea Level
# =============================================================================

def compute_bathymetry_and_sealevel(
    T: np.ndarray,
    volc: np.ndarray,
    trait: np.ndarray,
    dirs: np.ndarray,
    nbrs: np.ndarray,
    default_sea_level_km: float,
    ocean_fraction: float | None,
    shelf_trim_km: float,
    relief_max_km: float,
) -> tuple[np.ndarray, np.ndarray, float]:
    """Build continuous elevation (km) with Pass-0 oceanic filler, optional shelf trim, and relief normalization."""
    # Optional shelf trim: drop ultra-thin detached shelf smears (< shelf_trim_km) smoothly toward abyssal floor
    t_eff = T.copy()
    if shelf_trim_km > 0.0:
        keep = smoothstep(shelf_trim_km * 0.5, shelf_trim_km * 1.6, T)
        t_eff = (T * keep).astype(np.float32)

    airy = np.where(t_eff > EPS_KM, (t_eff - T0_KM) * ELEV_PER_T, OCEAN_FLOOR_KM).astype(np.float32)

    # Low-frequency deterministic abyssal ridge/basin undulation on open ocean (T <= EPS)
    x, y, z = dirs[:, 0], dirs[:, 1], dirs[:, 2]
    ridge_wave = (
        0.55 * np.sin(3.1 * x + 2.4 * y - 1.7 * z)
        + 0.35 * np.cos(5.2 * y - 3.8 * z + 1.1 * x)
        + 0.25 * np.sin(7.4 * z + 4.3 * x - 2.9 * y)
    )
    ridge_relief = 0.65 * (1.0 - np.abs(ridge_wave)) - 0.30
    seamounts = np.minimum(volc * 0.20, 2.0)

    ocean_floor = (OCEAN_FLOOR_KM + ridge_relief + seamounts).astype(np.float32)

    # Smooth shelf-to-abyssal apron via a few diffusion sweeps of crust mask
    crust_mask = np.clip(t_eff / 16.0, 0.0, 1.0).astype(np.float32)
    apron = smooth_sphere_field(crust_mask, nbrs, sweeps=5, alpha=0.55)
    abyssal_blend = ocean_floor + 0.75 * apron * (1.0 - crust_mask)

    elev_km = np.where(t_eff > EPS_KM, airy, abyssal_blend).astype(np.float32)

    if ocean_fraction is not None:
        q = float(np.clip(ocean_fraction, 0.02, 0.95))
        sea_level_km = float(np.quantile(elev_km, q))
    else:
        sea_level_km = float(default_sea_level_km)

    h_km = (elev_km - sea_level_km).astype(np.float32)

    # Normalize & shape land relief: convex power keeps rolling Steppes plains wide and golden,
    # while lifting only the highest craton cores & orogenic spines into sharp slate inselbergs.
    if relief_max_km > 0.0:
        land = h_km > 0.0
        if np.any(land):
            p995 = max(float(np.quantile(h_km[land], 0.995)), 0.25)
            h_norm = np.clip(h_km[land] / p995, 0.0, 1.30)
            h_km[land] = (relief_max_km * (h_norm ** 1.45)).astype(np.float32)

    return elev_km, h_km, sea_level_km


# =============================================================================
# Pass 2: Analytical Obliquity Insolation + Diffusive EBM Temperature
# =============================================================================

def compute_temperature(
    dirs: np.ndarray,
    h_km: np.ndarray,
    nbrs: np.ndarray,
    obliquity_deg: float,
    t_mean_c: float,
    tidal_lock: float,
) -> tuple[np.ndarray, np.ndarray]:
    """Annual mean insolation S (normalized) and surface temperature T_sim (deg C)."""
    sin_lat = np.clip(dirs[:, 2].astype(np.float64), -1.0, 1.0)
    sin_eps = math.sin(math.radians(obliquity_deg))

    # P2 Legendre obliquity insolation (flips sign automatically above 54.7356 deg)
    p2_eps = 1.0 - 1.5 * sin_eps * sin_eps
    p2_lat = 1.0 - 3.0 * sin_lat * sin_lat
    insol_rot = 1.0 + (5.0 / 8.0) * p2_eps * p2_lat

    # Tidally locked substellar insolation (substellar point at +X)
    insol_lock = np.maximum(0.0, dirs[:, 0].astype(np.float64)) * 2.4

    w_lock = float(np.clip(tidal_lock, 0.0, 1.0))
    insol = ((1.0 - w_lock) * insol_rot + w_lock * insol_lock).astype(np.float32)

    # Radiative baseline temperature around t_mean_c (~48 C pole-to-equator raw span)
    t_raw = (t_mean_c + 24.0 * (insol - float(insol.mean()))).astype(np.float32)

    # Diffusive EBM heat transport (stronger over ocean than continental interiors)
    is_ocean = (h_km < 0.0).astype(np.float32)
    t_diff = t_raw.copy()
    for _ in range(18):
        avg = 0.25 * (t_diff[nbrs[:, 0]] + t_diff[nbrs[:, 1]] + t_diff[nbrs[:, 2]] + t_diff[nbrs[:, 3]])
        mix = 0.45 + 0.25 * is_ocean
        t_diff = (1.0 - mix) * t_diff + mix * avg

    # Standard tropospheric lapse rate (-6.5 C / km above sea level)
    t_sim = (t_diff - 6.5 * np.maximum(h_km, 0.0)).astype(np.float32)
    return insol, t_sim


# =============================================================================
# Pass 3: Poincare-Hopf Tangent Wind Field (psi + phi)
# =============================================================================

def compute_wind_field(
    dirs: np.ndarray,
    insol: np.ndarray,
    h_km: np.ndarray,
    nbrs: np.ndarray,
    b1: np.ndarray,
    b2: np.ndarray,
    dx_km: float,
    n_bands: int,
    tidal_lock: float,
) -> tuple[np.ndarray, np.ndarray]:
    """Return tangent wind vector v (m/s, shape (N,3)) and wind speed (m/s)."""
    x, y, z = dirs[:, 0], dirs[:, 1], dirs[:, 2]
    lat = np.arcsin(np.clip(z, -1.0, 1.0))

    # Zonal jet stream function: smooth trades/westerlies/polar easterlies + strong Rossby meanders
    lon = np.arctan2(y, x)
    psi_zonal = -0.82 * np.cos(2.0 * n_bands * lat) * (np.cos(lat) ** 0.55)
    psi_rossby = (
        0.42 * np.sin(3.0 * lon + 1.8 * lat) * (np.cos(lat) ** 1.4)
        + 0.26 * np.cos(5.0 * lon - 2.4 * lat) * (np.cos(lat) ** 1.6)
        + 0.18 * np.sin(2.5 * x - 3.5 * y + 2.2 * z)
    )
    # Smooth Coriolis-weighted topographic deflection around high plateaus (no equator discontinuity)
    h_smooth = smooth_sphere_field(np.maximum(h_km, 0.0), nbrs, sweeps=6, alpha=0.5)
    psi_topo = -0.18 * h_smooth * z

    w_lock = float(np.clip(tidal_lock, 0.0, 1.0))
    psi = ((1.0 - w_lock) * (psi_zonal + psi_rossby + psi_topo)).astype(np.float32)

    # Divergent thermal potential: convergence toward warm continental interiors / substellar point
    land_heat = smooth_sphere_field((h_km > 0.0).astype(np.float32), nbrs, sweeps=10, alpha=0.5)
    phi = ((0.20 + 1.4 * w_lock) * insol + 0.28 * land_heat * (1.0 - w_lock)).astype(np.float32)

    grad_psi, _, _ = sphere_grad_lap(psi, dirs, nbrs, b1, b2, dx_km)
    grad_phi, _, _ = sphere_grad_lap(phi, dirs, nbrs, b1, b2, dx_km)

    # v = n x grad_t(psi) + grad_t(phi)
    v_rot = np.cross(dirs, grad_psi)
    v_raw = v_rot + grad_phi

    # Normalize to physical surface wind scale (~12 m/s mean, capped at 28 m/s)
    speed_raw = np.linalg.norm(v_raw, axis=-1)
    scale = 11.5 / max(float(np.mean(speed_raw)), 1e-6)
    v = (v_raw * scale).astype(np.float32)

    # Topographic friction slightly slows surface wind over rugged mountains
    drag = 1.0 / (1.0 + 0.18 * np.maximum(h_km, 0.0))
    v *= drag[:, None]
    speed = np.linalg.norm(v, axis=-1).astype(np.float32)
    return v, speed


# =============================================================================
# Pass 4: Upwind Smith-Barstad (2004) Orographic Precipitation & Rain Shadows
# =============================================================================

def compute_precipitation(
    dirs: np.ndarray,
    h_km: np.ndarray,
    t_sim: np.ndarray,
    wind_v: np.ndarray,
    order: int,
    n_steps: int = 36,
    step_km: float = 155.0,
) -> np.ndarray:
    """
    Two-stage upwind moisture/cloud advection along HEALPix wind streamlines.
    Captures ocean evaporation, continental interior drying, windward orographic
    condensation (tau_c), fallout (tau_f), and leeward Foehn rain shadows.
    """
    n_cells = len(dirs)
    speed = np.linalg.norm(wind_v, axis=-1, keepdims=True)
    v_dir = wind_v / np.maximum(speed, 1e-4)

    # Trace upwind streamline indices back `n_steps` steps from every cell
    trace_idx = np.empty((n_steps + 1, n_cells), dtype=np.uint32)
    trace_idx[0] = np.arange(n_cells, dtype=np.uint32)
    pos = dirs.astype(np.float32).copy()
    step_rad = np.float32(step_km / R_EARTH_KM)

    for k in range(1, n_steps + 1):
        idx_prev = trace_idx[k - 1]
        pos = pos - step_rad * v_dir[idx_prev]
        pos /= np.linalg.norm(pos, axis=-1, keepdims=True)
        trace_idx[k] = healpix_vec2pix(pos, order)

    # Clausius-Clapeyron relative saturation capacity normalized around 15 C
    q_sat = np.exp(0.062 * np.clip(t_sim - 15.0, -40.0, 30.0)).astype(np.float32)
    is_ocean = (h_km < 0.0).astype(np.float32)
    h_land = np.maximum(h_km, 0.0).astype(np.float32)

    # Integrate forward from the farthest upwind point (k = n_steps) down to k = 0
    start = trace_idx[n_steps]
    q = (0.55 * q_sat[start] * (0.4 + 0.6 * is_ocean[start])).astype(np.float32)
    q_cloud = np.zeros(n_cells, dtype=np.float32)
    precip = np.zeros(n_cells, dtype=np.float32)

    # Dimensionless step weights corresponding to tau_c, tau_f, and ocean recharge
    # Tuned for deeper inland maritime penetration + broad leeward rain shadows
    k_evap = 0.22
    k_bg_rain = 0.032
    k_oro_lift = 0.52
    k_foehn = 0.58
    k_fallout = 0.24

    for k in range(n_steps - 1, -1, -1):
        prev_c = trace_idx[k + 1]
        cur_c = trace_idx[k]

        dh = h_land[cur_c] - h_land[prev_c]
        sat = q_sat[cur_c]
        ocn = is_ocean[cur_c]

        # Ocean moisture recharge + weak evapotranspiration on land
        recharge = (k_evap * ocn + 0.025 * (1.0 - ocn)) * np.maximum(0.0, sat - q)
        q = q + recharge

        # Orographic uplift condenses vapor into cloud water; downslope Foehn re-evaporates cloud water
        upslope = np.maximum(dh, 0.0)
        downslope = np.maximum(-dh, 0.0)
        cond_oro = q * (1.0 - np.exp(-k_oro_lift * upslope))
        cond_bg = k_bg_rain * np.maximum(0.0, q - 0.18 * sat)

        q = np.maximum(0.0, q - cond_oro - cond_bg)
        q_cloud = q_cloud + cond_oro + cond_bg

        # Downslope warming dries cloud water (Foehn rain shadow)
        foehn_evap = q_cloud * (1.0 - np.exp(-k_foehn * downslope))
        q_cloud = np.maximum(0.0, q_cloud - foehn_evap)
        q = np.minimum(sat * 1.15, q + 0.5 * foehn_evap)

        # Hydrometeor fallout (tau_f)
        fallout = k_fallout * q_cloud
        q_cloud = q_cloud - fallout
        precip = fallout

    # Normalize precipitation to [0, 1] using 96th percentile on land (or global)
    scale = max(float(np.quantile(precip, 0.96)), 1e-5)
    return np.clip(precip / scale, 0.0, 1.0).astype(np.float32)


# =============================================================================
# Pass 5: Tier-1 Cohesion + Tier-2 Steppes 5-Facies & Whittaker Reference
# =============================================================================

def smoothstep(edge0: float, edge1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - edge0) / max(edge1 - edge0, 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def render_steppes_facies(
    h_km: np.ndarray,
    t_eff: np.ndarray,
    m_eff: np.ndarray,
    slope: np.ndarray,
    lap: np.ndarray,
    wind_speed: np.ndarray,
    trait: np.ndarray,
    volc: np.ndarray,
    T: np.ndarray,
) -> np.ndarray:
    """
    Two-tier Endless Space 2 Steppes palette (5 local facies soft-blended by RBFs):
      1. Burnished Golden Grass Sea (plains, moderate moisture)
      2. Tawny Loess Badlands & Yardangs (dry rain-shadow + high wind)
      3. Cool Slate-Grey Inselbergs & Karst Tors (uplifted ranges / steep / stiff cratons)
      4. Alluvial & Snowmelt Corridors (wet foothills & concave valleys)
      5. Alkaline Salt Pans / Playas (low concave arid endorheic basins)
    """
    n = len(h_km)
    rgb = np.zeros((n, 3), dtype=np.float32)

    # Normalize local physical drivers
    h_norm = np.clip(h_km / 4.2, 0.0, 1.0)
    slope_norm = np.clip(slope / 0.018, 0.0, 1.0)
    concavity = np.clip(lap * 1.6e4, -1.0, 1.0)  # >0 in basins/valleys, <0 on ridges
    wind_norm = np.clip((wind_speed - 5.0) / 14.0, 0.0, 1.0)
    m = np.clip(m_eff, 0.0, 1.0)
    cold = smoothstep(2.0, -10.0, t_eff)

    # Soft facies weights (Gaussian / smoothstep RBFs — no hard if/else seams)
    # 1. Golden Grass Sea (dominant rolling plains)
    w_grass = (
        0.65
        + 1.35 * np.exp(-((m - 0.40) / 0.28) ** 2) * (1.0 - 0.85 * h_norm) * (1.0 - 0.55 * slope_norm)
    )
    # 2. Loess Dust Badlands & Yardangs (rain-shadow dry + windy)
    w_badlands = (
        1.75 * smoothstep(0.36, 0.10, m) * (0.50 + 0.50 * wind_norm) * (1.0 - 0.65 * h_norm)
    )
    # 3. Cool Slate Inselbergs & Karst Tors (only the highest ridges, steep flanks, and uplifted craton cores)
    craton_boost = np.clip(trait / np.maximum(T, 1.0), -1.0, 1.0)
    w_tors = (
        2.60 * smoothstep(0.46, 0.82, h_norm)
        + 1.15 * smoothstep(0.38, 0.82, slope_norm)
        + 0.30 * np.maximum(craton_boost, 0.0) * smoothstep(0.35, 0.68, h_norm)
    )
    # 4. Alluvial & Snowmelt Corridors (wet windward foothills & concave wet valleys)
    w_alluvial = (
        1.85 * smoothstep(0.46, 0.78, m) * (0.55 + 0.45 * np.maximum(concavity, 0.0)) * (1.0 - 0.70 * h_norm)
    )
    # 5. Alkaline Salt Pans / Playas (low, concave, very dry)
    w_playa = (
        2.10 * smoothstep(0.20, 0.05, m) * smoothstep(0.20, 0.03, h_norm) * smoothstep(0.04, 0.45, concavity)
    )

    w_sum = w_grass + w_badlands + w_tors + w_alluvial + w_playa + 1e-6

    # Key-art colors (Endless Space 2 Steppes)
    # Grass varies from burnished amber-ochre (drier) to sunlit golden wheat (moderate)
    c_grass = (
        np.array([0.65, 0.45, 0.18], dtype=np.float32) * (1.0 - m[:, None])
        + np.array([0.80, 0.66, 0.30], dtype=np.float32) * m[:, None]
    )
    # Loess badlands: warm toasted sienna-ochre / dusty clay
    c_badlands = np.array([0.68, 0.44, 0.25], dtype=np.float32)[None, :]
    # Slate tors: cool blue-charcoal flanks rising to pale chalk-lavender peaks
    peak_t = smoothstep(0.58, 0.92, h_norm)[:, None]
    c_tors = (
        np.array([0.33, 0.36, 0.42], dtype=np.float32) * (1.0 - peak_t)
        + np.array([0.76, 0.78, 0.83], dtype=np.float32) * peak_t
    )
    # Alluvial / wet meadow: muted dusty sage-olive (keeps Steppes mood, never neon green)
    c_alluvial = np.array([0.44, 0.50, 0.31], dtype=np.float32)[None, :]
    # Alkaline salt pans: pale bone-cream silt
    c_playa = np.array([0.85, 0.81, 0.72], dtype=np.float32)[None, :]

    land_rgb = (
        w_grass[:, None] * c_grass
        + w_badlands[:, None] * c_badlands
        + w_tors[:, None] * c_tors
        + w_alluvial[:, None] * c_alluvial
        + w_playa[:, None] * c_playa
    ) / w_sum[:, None]

    # Subtle weathered basalt tint from Volc
    volc_frac = np.where(T > 1.0, np.clip(volc / np.maximum(T, 1.0) * 2.2, 0.0, 1.0), 0.0)
    basalt_col = np.array([0.30, 0.24, 0.22], dtype=np.float32)
    land_rgb = land_rgb * (1.0 - 0.40 * volc_frac[:, None]) + basalt_col * (0.40 * volc_frac[:, None])

    # Subtle high-latitude / high-altitude frost dusting (keeps Steppes cohesion)
    frost_col = np.array([0.80, 0.83, 0.87], dtype=np.float32)
    land_rgb = land_rgb * (1.0 - 0.38 * cold[:, None]) + frost_col * (0.38 * cold[:, None])

    # Ocean / inland seas: cool steel-blue & deep slate-cobalt (matches key-art sky reflection)
    depth = np.clip(-h_km / 4.2, 0.0, 1.0)[:, None]
    shelf_col = np.array([0.32, 0.49, 0.61], dtype=np.float32)
    mid_col = np.array([0.14, 0.26, 0.40], dtype=np.float32)
    deep_col = np.array([0.07, 0.14, 0.25], dtype=np.float32)
    t_mid = np.clip(depth * 2.4, 0.0, 1.0)
    t_deep = np.clip((depth - 0.35) / 0.65, 0.0, 1.0)
    ocean_rgb = shelf_col * (1.0 - t_mid) + mid_col * t_mid
    ocean_rgb = ocean_rgb * (1.0 - t_deep) + deep_col * t_deep

    is_land = h_km >= 0.0
    rgb[is_land] = land_rgb[is_land]
    rgb[~is_land] = ocean_rgb[~is_land]
    return np.clip(rgb, 0.0, 1.0)


def render_whittaker_ref(h_km: np.ndarray, t_sim: np.ndarray, precip: np.ndarray) -> np.ndarray:
    """Standard Earth Whittaker biome reference (cohesion gamma = 1.0)."""
    n = len(h_km)
    rgb = np.zeros((n, 3), dtype=np.float32)

    is_land = h_km >= 0.0
    depth = np.clip(-h_km / 4.2, 0.0, 1.0)[:, None]
    ocean = (
        np.array([0.18, 0.46, 0.62], dtype=np.float32) * (1.0 - depth)
        + np.array([0.04, 0.12, 0.26], dtype=np.float32) * depth
    )
    rgb[~is_land] = ocean[~is_land]

    t = t_sim[is_land]
    p = precip[is_land]
    col = np.empty((t.size, 3), dtype=np.float32)
    # Default temperate grassland
    col[:] = [0.64, 0.68, 0.34]
    col[t < -4.0] = [0.88, 0.91, 0.94]                               # Ice / polar
    col[(t >= -4.0) & (t < 3.0)] = [0.58, 0.62, 0.56]                # Tundra
    col[(t >= 3.0) & (t < 10.0) & (p >= 0.35)] = [0.22, 0.40, 0.28]  # Boreal / Taiga
    col[(t >= 10.0) & (t < 20.0) & (p >= 0.45)] = [0.24, 0.50, 0.24] # Temperate forest
    col[(t >= 20.0) & (p >= 0.55)] = [0.12, 0.42, 0.18]              # Tropical rainforest
    col[(t >= 18.0) & (p >= 0.25) & (p < 0.55)] = [0.72, 0.64, 0.30] # Savanna
    col[(t >= 10.0) & (p < 0.25)] = [0.84, 0.72, 0.48]               # Hot desert
    col[(t >= 3.0) & (t < 10.0) & (p < 0.25)] = [0.70, 0.62, 0.46]   # Cold steppe / desert
    rgb[is_land] = col
    return rgb


# =============================================================================
# Colormaps & Equirectangular Projection
# =============================================================================

def colormap_ramp(val: np.ndarray, stops: list[tuple[float, tuple[float, float, float]]]) -> np.ndarray:
    v = np.clip(val, 0.0, 1.0)
    out = np.zeros((v.size, 3), dtype=np.float32)
    for i in range(len(stops) - 1):
        x0, c0 = stops[i]
        x1, c1 = stops[i + 1]
        mask = (v >= x0) & (v <= x1 if i == len(stops) - 2 else v < x1)
        if np.any(mask):
            f = ((v[mask] - x0) / max(x1 - x0, 1e-6))[:, None]
            out[mask] = np.array(c0, dtype=np.float32) * (1.0 - f) + np.array(c1, dtype=np.float32) * f
    return out


def make_equirect_lookup(width: int, height: int, order: int) -> tuple[np.ndarray, np.ndarray]:
    xs = (np.arange(width, dtype=np.float64) + 0.5) / width
    ys = (np.arange(height, dtype=np.float64) + 0.5) / height
    lon = (xs - 0.5) * 2.0 * math.pi
    lat = (0.5 - ys) * math.pi
    lon_g, lat_g = np.meshgrid(lon, lat)
    cos_lat = np.cos(lat_g)
    dirs = np.stack([cos_lat * np.cos(lon_g), cos_lat * np.sin(lon_g), np.sin(lat_g)], axis=-1)
    pix = healpix_vec2pix(dirs, order)
    return pix, dirs.astype(np.float32)


def project_rgb(cell_rgb: np.ndarray, eq_pix: np.ndarray) -> Image.Image:
    img_arr = np.clip(cell_rgb[eq_pix] * 255.0, 0.0, 255.0).astype(np.uint8)
    return Image.fromarray(img_arr, mode="RGB")


def apply_hillshade(cell_rgb: np.ndarray, h_km: np.ndarray, grad3: np.ndarray, dirs: np.ndarray, nbrs: np.ndarray) -> np.ndarray:
    """Gentle NW directional hillshade on land using a lightly smoothed gradient to suppress cell faceting."""
    # 1-pass vector smoothing removes nearest-cell HEALPix stair-stepping without blurring mountain ranges
    g_smooth = grad3.copy()
    for _ in range(2):
        g_avg = 0.25 * (g_smooth[nbrs[:, 0]] + g_smooth[nbrs[:, 1]] + g_smooth[nbrs[:, 2]] + g_smooth[nbrs[:, 3]])
        g_smooth = 0.5 * g_smooth + 0.5 * g_avg

    up = np.array([0.0, 0.0, 1.0], dtype=np.float32)[None, :]
    east = np.cross(up, dirs)
    e_norm = np.linalg.norm(east, axis=-1, keepdims=True)
    east = np.where(e_norm > 1e-4, east / np.maximum(e_norm, 1e-4), np.array([1.0, 0.0, 0.0], dtype=np.float32))
    north = np.cross(dirs, east)

    gx = np.sum(g_smooth * east, axis=-1) * 55.0
    gy = np.sum(g_smooth * north, axis=-1) * 55.0
    n_surf = np.stack([-gx, -gy, np.ones_like(gx)], axis=-1)
    n_surf /= np.linalg.norm(n_surf, axis=-1, keepdims=True)

    light = np.array([-0.55, 0.55, 0.63], dtype=np.float32)
    light /= np.linalg.norm(light)
    ndotl = np.clip(np.sum(n_surf * light[None, :], axis=-1), 0.25, 1.15)
    shade = np.where(h_km >= 0.0, 0.62 + 0.48 * ndotl, 1.0).astype(np.float32)
    return np.clip(cell_rgb * shade[:, None], 0.0, 1.0)


def draw_wind_arrows(img: Image.Image, wind_v: np.ndarray, order: int, step_px: int = 24) -> Image.Image:
    out = img.copy()
    draw = ImageDraw.Draw(out)
    w, h = out.size
    for py in range(step_px // 2, h, step_px):
        lat = (0.5 - (py + 0.5) / h) * math.pi
        cos_l, sin_l = math.cos(lat), math.sin(lat)
        for px in range(step_px // 2, w, step_px):
            lon = ((px + 0.5) / w - 0.5) * 2.0 * math.pi
            cos_p, sin_p = math.cos(lon), math.sin(lon)
            d = np.array([[cos_l * cos_p, cos_l * sin_p, sin_l]], dtype=np.float32)
            pix = int(healpix_vec2pix(d, order)[0])
            v = wind_v[pix]
            sx = float(-sin_p * v[0] + cos_p * v[1])
            sy = float(-(-sin_l * cos_p * v[0] - sin_l * sin_p * v[1] + cos_l * v[2]))
            spd = math.hypot(sx, sy)
            if spd < 1.5:
                continue
            length = min(step_px * 0.42, spd * 0.65)
            ux, uy = sx / spd, sy / spd
            x0, y0 = px - 0.5 * length * ux, py - 0.5 * length * uy
            x1, y1 = px + 0.5 * length * ux, py + 0.5 * length * uy
            draw.line([(x0, y0), (x1, y1)], fill=(240, 244, 248), width=1)
            # Small arrowhead
            ah = max(2.5, length * 0.35)
            ax = x1 - ah * (0.85 * ux + 0.45 * (-uy))
            ay = y1 - ah * (0.85 * uy + 0.45 * ux)
            bx = x1 - ah * (0.85 * ux - 0.45 * (-uy))
            by = y1 - ah * (0.85 * uy - 0.45 * ux)
            draw.line([(x1, y1), (ax, ay)], fill=(240, 244, 248), width=1)
            draw.line([(x1, y1), (bx, by)], fill=(240, 244, 248), width=1)
    return out


# =============================================================================
# Main
# =============================================================================

def load_raw_frame(run_dir: Path, frame_idx: int | None) -> tuple[dict, int, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    meta_path = run_dir / "raw_frames.json"
    if not meta_path.exists():
        raise FileNotFoundError(
            f"No raw_frames.json in {run_dir}. Re-run PlanetContinuumSphere with --dump-raw or --dump-raw-window."
        )
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    frames = meta.get("frames", [])
    if not frames:
        raise ValueError(f"raw_frames.json in {run_dir} has no frames.")
    n_cells = int(meta["cells"])
    idx = (len(frames) - 1) if frame_idx is None else frame_idx
    if idx < 0:
        idx += len(frames)
    if idx < 0 or idx >= len(frames):
        raise IndexError(f"Frame index {frame_idx} out of range (0..{len(frames) - 1}).")
    entry = frames[idx]
    offset_bytes = idx * n_cells * 4

    def _read_slice(name: str, required: bool = True) -> np.ndarray:
        path = run_dir / name
        if not path.exists():
            if required:
                raise FileNotFoundError(f"Missing raw buffer: {path}")
            return np.zeros(n_cells, dtype=np.float32)
        return np.fromfile(path, dtype=np.float32, count=n_cells, offset=offset_bytes)

    T = _read_slice("T_frames.f32", required=True)
    volc = _read_slice("volc_frames.f32", required=False)
    trait = _read_slice("trait_frames.f32", required=False)
    damage = _read_slice("damage_frames.f32", required=False)
    return entry, idx, T, volc, trait, damage


def main() -> int:
    parser = argparse.ArgumentParser(description="Climate, precipitation, bathymetry filler & ES2 Steppes visdev.")
    parser.add_argument("--run", type=Path, required=True, help="PlanetContinuumSphere capture directory with raw frames")
    parser.add_argument("--frame", type=int, default=None, help="Raw frame index (default: latest raw frame)")
    parser.add_argument("--out-dir", type=Path, default=None, help="Output directory (default: <run>/visdev_steppes)")
    parser.add_argument("--ocean-fraction", type=float, default=-1.0, help="Target ocean fraction via volatile inventory (default: -1 = use sim sea level + offset)")
    parser.add_argument("--sea-level-offset-km", type=float, default=-0.35, help="Sea-level drop in km relative to sim sea level when --ocean-fraction < 0 (default: -0.35)")
    parser.add_argument("--shelf-trim-km", type=float, default=12.0, help="Trim detached ocean-crust smears thinner than this km into abyssal floor (default: 12.0; 0 disables)")
    parser.add_argument("--relief-max-km", type=float, default=4.2, help="Normalize land p99.5 peak height to this km for visdev relief (default: 4.2; 0 = raw Airy)")
    parser.add_argument("--obliquity", type=float, default=23.5, help="Axial obliquity in degrees (default: 23.5; >54.7 inverts poles/equator)")
    parser.add_argument("--t-mean", type=float, default=13.5, help="Archetype temperature centroid T0 in C (default: 13.5)")
    parser.add_argument("--m-mean", type=float, default=0.34, help="Archetype moisture centroid M0 in 0..1 (default: 0.34)")
    parser.add_argument("--cohesion", type=float, default=0.40, help="Tier-1 Biome Cohesion gamma in 0..1 (default: 0.40)")
    parser.add_argument("--bands", type=int, default=3, help="Rhines zonal wind bands per hemisphere (default: 3)")
    parser.add_argument("--tidal-lock", type=float, default=0.0, help="Tidal lock blend 0..1 (default: 0.0)")
    parser.add_argument("--panel-width", type=int, default=768, help="Panel width in visdev_sheet.png (default: 768)")
    args = parser.parse_args()

    t0 = time.perf_counter()
    entry, idx, T, volc, trait, _damage = load_raw_frame(args.run, args.frame)
    order = healpix_order_from_count(len(T))
    clim_order = min(order, 6)
    ocean_frac = None if args.ocean_fraction < 0.0 else args.ocean_fraction

    out_dir = args.out_dir or (args.run / "visdev_steppes")
    out_dir.mkdir(parents=True, exist_ok=True)

    # Full-resolution geometry & bathymetry filler
    dirs_hi = healpix_pix2vec(order)
    nbrs_hi, b1_hi, b2_hi, dx_hi = build_tangent_neighbors(dirs_hi, order)
    _elev_hi, h_hi, sea_level_km = compute_bathymetry_and_sealevel(
        T,
        volc,
        trait,
        dirs_hi,
        nbrs_hi,
        float(entry.get("sea_level_km", -0.5)) + args.sea_level_offset_km,
        ocean_frac,
        args.shelf_trim_km,
        args.relief_max_km,
    )
    grad_hi, slope_hi, lap_hi = sphere_grad_lap(h_hi, dirs_hi, nbrs_hi, b1_hi, b2_hi, dx_hi)

    # Climate at HEALPix order 6 (49,152 cells — equal area, ~100 km/cell)
    dirs_c = healpix_pix2vec(clim_order) if clim_order != order else dirs_hi
    nbrs_c, b1_c, b2_c, dx_c = (
        build_tangent_neighbors(dirs_c, clim_order) if clim_order != order else (nbrs_hi, b1_hi, b2_hi, dx_hi)
    )
    h_c = coarsen_nested(h_hi, order, clim_order)

    insol_c, t_sim_c = compute_temperature(dirs_c, h_c, nbrs_c, args.obliquity, args.t_mean, args.tidal_lock)
    wind_v_c, wind_spd_c = compute_wind_field(
        dirs_c, insol_c, h_c, nbrs_c, b1_c, b2_c, dx_c, args.bands, args.tidal_lock
    )
    precip_c = compute_precipitation(dirs_c, h_c, t_sim_c, wind_v_c, clim_order)

    # Smoothly upsample climate fields to full resolution
    t_sim_hi = smooth_sphere_field(upsample_nested(t_sim_c, clim_order, order), nbrs_hi, sweeps=2, alpha=0.5)
    precip_hi = smooth_sphere_field(upsample_nested(precip_c, clim_order, order), nbrs_hi, sweeps=2, alpha=0.5)
    wind_spd_hi = smooth_sphere_field(upsample_nested(wind_spd_c, clim_order, order), nbrs_hi, sweeps=2, alpha=0.5)

    # Tier-1 Archetype Cohesion compression around (T0, M0)
    gamma = float(np.clip(args.cohesion, 0.0, 1.0))
    land_mask = h_hi >= 0.0
    t_bar = float(t_sim_hi[land_mask].mean()) if np.any(land_mask) else float(t_sim_hi.mean())
    m_bar = float(precip_hi[land_mask].mean()) if np.any(land_mask) else float(precip_hi.mean())
    t_eff = (args.t_mean + gamma * (t_sim_hi - t_bar)).astype(np.float32)
    m_eff = np.clip(args.m_mean + gamma * (precip_hi - m_bar), 0.0, 1.0).astype(np.float32)

    # Render all 6 diagnostic / visdev layers
    # 1. Temperature (-25 C .. +35 C)
    temp_rgb = colormap_ramp(
        (t_sim_hi + 25.0) / 60.0,
        [
            (0.00, (0.12, 0.22, 0.56)),
            (0.32, (0.26, 0.62, 0.78)),
            (0.55, (0.86, 0.88, 0.52)),
            (0.78, (0.88, 0.44, 0.18)),
            (1.00, (0.58, 0.08, 0.12)),
        ],
    )
    # 2. Wind speed + arrows
    wind_rgb = colormap_ramp(
        wind_spd_hi / 24.0,
        [
            (0.00, (0.08, 0.12, 0.22)),
            (0.40, (0.18, 0.42, 0.58)),
            (0.75, (0.52, 0.76, 0.64)),
            (1.00, (0.95, 0.88, 0.52)),
        ],
    )
    # 3. Orographic Precipitation & Rain Shadow (brown arid -> cream -> teal -> deep blue wet)
    precip_rgb = colormap_ramp(
        precip_hi,
        [
            (0.00, (0.56, 0.36, 0.18)),
            (0.22, (0.82, 0.72, 0.46)),
            (0.48, (0.52, 0.76, 0.66)),
            (0.78, (0.16, 0.50, 0.74)),
            (1.00, (0.08, 0.20, 0.52)),
        ],
    )
    # Dim ocean slightly on precip panel so land rain shadows pop
    precip_rgb[~land_mask] *= 0.45

    # 4. Bathymetry Filler & Lithology (ocean depth + craton/terrane/volc on land)
    bathy_rgb = np.zeros_like(temp_rgb)
    ocean_norm = np.clip((h_hi + 5.0) / 5.0, 0.0, 1.0)
    bathy_rgb[~land_mask] = colormap_ramp(
        ocean_norm[~land_mask],
        [
            (0.00, (0.03, 0.08, 0.18)),
            (0.50, (0.08, 0.22, 0.42)),
            (0.85, (0.20, 0.48, 0.64)),
            (1.00, (0.48, 0.74, 0.80)),
        ],
    )
    craton = np.clip(trait / np.maximum(T, 1.0), -1.0, 1.0)
    bathy_rgb[land_mask] = colormap_ramp(
        0.5 + 0.5 * craton[land_mask],
        [
            (0.00, (0.38, 0.52, 0.64)),
            (0.50, (0.74, 0.68, 0.56)),
            (1.00, (0.76, 0.44, 0.38)),
        ],
    )
    volc_m = np.where(T > 1.0, np.clip(volc / np.maximum(T, 1.0) * 2.5, 0.0, 1.0), 0.0)
    bathy_rgb[land_mask] = (
        bathy_rgb[land_mask] * (1.0 - 0.6 * volc_m[land_mask, None])
        + np.array([0.18, 0.14, 0.16], dtype=np.float32) * (0.6 * volc_m[land_mask, None])
    )
    bathy_rgb = apply_hillshade(bathy_rgb, h_hi, grad_hi, dirs_hi, nbrs_hi)

    # 5. Earth Whittaker Reference
    whittaker_rgb = apply_hillshade(render_whittaker_ref(h_hi, t_sim_hi, precip_hi), h_hi, grad_hi, dirs_hi, nbrs_hi)

    # 6. Endless Space 2 Steppes Facies (hillshaded)
    steppes_rgb = apply_hillshade(
        render_steppes_facies(h_hi, t_eff, m_eff, slope_hi, lap_hi, wind_spd_hi, trait, volc, T),
        h_hi,
        grad_hi,
        dirs_hi,
        nbrs_hi,
    )

    # Project 6-panel contact sheet
    pw = args.panel_width
    ph = pw // 2
    eq_pix, _ = make_equirect_lookup(pw, ph, order)

    panels = [
        ("1. Temperature (EBM + Lapse)", project_rgb(temp_rgb, eq_pix)),
        ("2. Surface Wind (psi + phi)", draw_wind_arrows(project_rgb(wind_rgb, eq_pix), wind_v_c, clim_order)),
        ("3. Orographic Precip & Rain Shadow", project_rgb(precip_rgb, eq_pix)),
        ("4. Bathymetry Filler & Lithology", project_rgb(bathy_rgb, eq_pix)),
        ("5. Earth Whittaker Ref (gamma=1.0)", project_rgb(whittaker_rgb, eq_pix)),
        (f"6. ES2 Steppes Facies (gamma={gamma:.2f})", project_rgb(steppes_rgb, eq_pix)),
    ]

    pad = 8
    header_h = 34
    label_h = 22
    sheet = Image.new("RGB", (pad + 3 * (pw + pad), header_h + pad + 2 * (ph + label_h + pad)), (16, 18, 22))
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.load_default()
    land_pct = float(land_mask.mean() * 100.0)
    header = (
        f"Visdev Steppes | run={args.run.name} | frame={idx} (t={entry.get('t_my', 0.0):.1f} My) | "
        f"o{order} | land={land_pct:.1f}% (sea={sea_level_km:+.2f} km) | "
        f"obliq={args.obliquity:.1f} deg | T0={args.t_mean:.1f} C | M0={args.m_mean:.2f} | gamma={gamma:.2f}"
    )
    draw.text((pad, 9), header, fill=(235, 232, 220), font=font)

    for i, (label, pimg) in enumerate(panels):
        r, c = i // 3, i % 3
        x = pad + c * (pw + pad)
        y = header_h + pad + r * (ph + label_h + pad)
        sheet.paste(pimg, (x, y))
        draw.rectangle([x, y + ph, x + pw, y + ph + label_h], fill=(26, 28, 34))
        draw.text((x + 8, y + ph + 5), label, fill=(230, 224, 210), font=font)

    sheet_path = out_dir / "visdev_sheet.png"
    sheet.save(sheet_path)

    # Borderless 3x2 panel sheet for continuum_inspector.py (exact 3x2 grid, zero padding)
    raw_sheet = Image.new("RGB", (3 * pw, 2 * ph), (0, 0, 0))
    for i, (_label, pimg) in enumerate(panels):
        raw_sheet.paste(pimg, ((i % 3) * pw, (i // 3) * ph))
    raw_sheet.save(out_dir / "visdev_panels.png")
    (out_dir / "visdev_meta.json").write_text(
        json.dumps(
            {
                "t_my": float(entry.get("t_my", 0.0)),
                "order": int(order),
                "land_pct": round(land_pct, 2),
                "sea_level_km": round(sea_level_km, 3),
                "obliquity_deg": float(args.obliquity),
                "t_mean_c": float(args.t_mean),
                "m_mean": float(args.m_mean),
                "cohesion": float(gamma),
                "source_run": args.run.name,
            },
            indent=2,
        ),
        encoding="utf-8",
    )

    # Full-res hero render of ES2 Steppes
    hero_w, hero_h = 1536, 768
    hero_pix, _ = make_equirect_lookup(hero_w, hero_h, order)
    hero_img = project_rgb(steppes_rgb, hero_pix)
    hero_path = out_dir / "steppes_hero.png"
    hero_img.save(hero_path)

    dt_s = time.perf_counter() - t0
    print(f"Done in {dt_s:.2f} s | land={land_pct:.1f}% | sea_level={sea_level_km:+.2f} km")
    print(f"  sheet: {sheet_path}")
    print(f"  hero : {hero_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
