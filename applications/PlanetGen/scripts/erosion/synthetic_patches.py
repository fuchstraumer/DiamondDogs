"""Reusable synthetic patch builders for PlanetErosionPatch validation tests.

Each builder produces float32 2D [H, W] arrays matching ErosionIo.cpp::LoadPatchDirectory:
- start_m.npy (required)
- optional: U_m_per_yr.npy, K_mult.npy, precip.npy, ocean.npy
  (ocean.npy uses 0.0 for land, 1.0 for ocean; ErosionIo.cpp sets ocean_base_m internally)
- optional: patch_meta.json (dx_m, origin_x_m, origin_y_m, wind_x, wind_y, sea_level_temp_c)
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import numpy as np

LAND_OCEAN_BASE_SENTINEL = np.float32(-1.0e30)


def write_patch(
    out_dir: str | Path,
    start_m: np.ndarray,
    *,
    dx_m: float = 1000.0,
    uplift_m_yr: np.ndarray | None = None,
    k_mult: np.ndarray | None = None,
    precip: np.ndarray | None = None,
    ocean_base_m: np.ndarray | None = None,
    origin_x_m: float = 0.0,
    origin_y_m: float = 0.0,
    wind_x: float = 1.0,
    wind_y: float = 0.0,
    sea_level_temp_c: float = 15.0,
) -> Path:
    """Write a synthetic patch directory readable by PlanetErosionPatch."""
    patch_dir = Path(out_dir)
    patch_dir.mkdir(parents=True, exist_ok=True)

    start_arr = np.asarray(start_m, dtype=np.float32)
    if start_arr.ndim != 2:
        raise ValueError(f"start_m must be 2D [H, W], got shape {start_arr.shape}")
    np.save(patch_dir / "start_m.npy", start_arr)

    ocean_flag = None
    if ocean_base_m is not None:
        ocean_arr = np.asarray(ocean_base_m, dtype=np.float32)
        if ocean_arr.shape != start_arr.shape:
            raise ValueError(f"ocean_base_m shape {ocean_arr.shape} does not match start_m {start_arr.shape}")
        # Convert ocean_base_m (-1e30 = land, 0 = ocean) to ocean.npy (0 = land, 1 = ocean)
        ocean_flag = np.where(ocean_arr > -1.0e20, np.float32(1.0), np.float32(0.0))

    optional_arrays = {
        "U_m_per_yr.npy": uplift_m_yr,
        "K_mult.npy": k_mult,
        "precip.npy": precip,
        "ocean.npy": ocean_flag,
    }
    for filename, arr in optional_arrays.items():
        target = patch_dir / filename
        if arr is None:
            if target.exists():
                target.unlink()
            continue
        arr_f32 = np.asarray(arr, dtype=np.float32)
        if arr_f32.shape != start_arr.shape:
            raise ValueError(f"{filename} shape {arr_f32.shape} does not match start_m {start_arr.shape}")
        np.save(target, arr_f32)

    meta: dict[str, Any] = {
        "dx_m": float(dx_m),
        "origin_x_m": float(origin_x_m),
        "origin_y_m": float(origin_y_m),
        "wind_x": float(wind_x),
        "wind_y": float(wind_y),
        "sea_level_temp_c": float(sea_level_temp_c),
    }
    (patch_dir / "patch_meta.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    return patch_dir


def tilted_plane(
    ny: int = 128,
    nx: int = 128,
    *,
    base_m: float = 10.0,
    slope_x: float = 0.01,
    slope_y: float = 0.0,
) -> np.ndarray:
    """Plane z(x, y) = base_m + slope_x * x + slope_y * y (in pixels; draining west for slope_x > 0)."""
    y, x = np.indices((ny, nx), dtype=np.float64)
    return (base_m + slope_x * x + slope_y * y).astype(np.float32)


def pitted_plane(
    ny: int = 128,
    nx: int = 128,
    *,
    base_m: float = 100.0,
    slope_x: float = 0.005,
    pit_depth_m: float = 50.0,
    pit_radius_px: float = 10.0,
    center_xy: tuple[float, float] | None = None,
) -> np.ndarray:
    """Tilted plane with a circular flat-bottomed pit at the center."""
    z = tilted_plane(ny, nx, base_m=base_m, slope_x=slope_x).astype(np.float64)
    cx, cy = center_xy if center_xy is not None else ((nx - 1) * 0.5, (ny - 1) * 0.5)
    y, x = np.indices((ny, nx), dtype=np.float64)
    dist = np.hypot(x - cx, y - cy)
    z[dist <= pit_radius_px] -= pit_depth_m
    return z.astype(np.float32)


def block_uplift(
    ny: int = 64,
    nx: int = 64,
    *,
    base_m: float = 10.0,
    uplift_rate: float = 1.0e-3,
    k_mult_val: float = 1.0,
    precip_val: float = 1.0,
    border_px: int = 1,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Uniform block uplift on interior pixels with zero uplift on a fixed-edge border."""
    start_m = np.full((ny, nx), base_m, dtype=np.float32)
    uplift = np.zeros((ny, nx), dtype=np.float32)
    if border_px > 0:
        uplift[border_px : ny - border_px, border_px : nx - border_px] = np.float32(uplift_rate)
    else:
        uplift[:, :] = np.float32(uplift_rate)
    k_mult = np.full((ny, nx), k_mult_val, dtype=np.float32)
    precip = np.full((ny, nx), precip_val, dtype=np.float32)
    return start_m, uplift, k_mult, precip


def ridge_1d(
    ny: int = 64,
    nx: int = 64,
    *,
    base_m: float = 0.0,
    uplift_rate: float = 1.0e-3,
    border_x: int = 1,
) -> tuple[np.ndarray, np.ndarray]:
    """1D ridge setup with uniform uplift across x in [border_x .. nx - 1 - border_x]."""
    start_m = np.full((ny, nx), base_m, dtype=np.float32)
    uplift = np.zeros((ny, nx), dtype=np.float32)
    uplift[:, border_x : nx - border_x] = np.float32(uplift_rate)
    return start_m, uplift


def sand_pile(
    ny: int = 64,
    nx: int = 64,
    *,
    base_m: float = 10.0,
    spire_height_m: float = 2000.0,
    spire_size: int = 5,
) -> np.ndarray:
    """Flat plane with a tall central square spire for talus repose testing."""
    z = np.full((ny, nx), base_m, dtype=np.float32)
    y0 = (ny - spire_size) // 2
    x0 = (nx - spire_size) // 2
    z[y0 : y0 + spire_size, x0 : x0 + spire_size] = np.float32(base_m + spire_height_m)
    return z


def gaussian_hill(
    ny: int = 128,
    nx: int = 128,
    *,
    dx_m: float = 1000.0,
    height_m: float = 2000.0,
    sigma_m: float = 15000.0,
    precip_val: float = 1.0,
) -> tuple[np.ndarray, np.ndarray]:
    """Centered Gaussian hill with uniform precipitation field."""
    y, x = np.indices((ny, nx), dtype=np.float64)
    cx = (nx - 1) * 0.5
    cy = (ny - 1) * 0.5
    r2 = ((x - cx) * dx_m) ** 2 + ((y - cy) * dx_m) ** 2
    z = (height_m * np.exp(-0.5 * r2 / (sigma_m * sigma_m))).astype(np.float32)
    precip = np.full((ny, nx), precip_val, dtype=np.float32)
    return z, precip


def circular_island(
    ny: int = 64,
    nx: int = 64,
    *,
    dx_m: float = 1000.0,
    radius_m: float = 20000.0,
    height_m: float = 500.0,
    ocean_depth_m: float = -20.0,
) -> tuple[np.ndarray, np.ndarray]:
    """Circular island surrounded by ocean (ocean_base_m = 0 on ocean, -1e30 on land)."""
    y, x = np.indices((ny, nx), dtype=np.float64)
    cx = (nx - 1) * 0.5
    cy = (ny - 1) * 0.5
    r_m = np.hypot((x - cx) * dx_m, (y - cy) * dx_m)
    is_land = r_m <= radius_m
    start_m = np.where(is_land, height_m, ocean_depth_m).astype(np.float32)
    ocean_base_m = np.where(is_land, LAND_OCEAN_BASE_SENTINEL, np.float32(0.0)).astype(np.float32)
    return start_m, ocean_base_m
