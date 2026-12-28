"""Fetch Copernicus DEM tiles and resample to PlanetErosionPatch metric grids.

Downloads public Copernicus GLO-90 (default) or GLO-30 Cloud-Optimized GeoTIFF
tiles from AWS Open Data S3 (no credentials required), mosaics them onto a local
ellipsoidal metric tangent plane centered on (lat, lon), applies anti-aliased
resampling, and writes:
  <out_dir>/<name>/level_0/height_m.npy  (128x128 @ 1000 m/px = 128 km)
  <out_dir>/<name>/level_1/height_m.npy  (512x512 @  250 m/px = 128 km)
  <out_dir>/<name>/level_2/height_m.npy  (512x512 @  125 m/px =  64 km)
  <out_dir>/<name>/meta.json
"""

from __future__ import annotations

import argparse
import json
import math
import os
import urllib.error
import urllib.request
from typing import Dict, List, Tuple

import numpy as np
from scipy.ndimage import gaussian_filter, map_coordinates
import tifffile

# WGS84 ellipsoid constants.
WGS84_A = 6378137.0
WGS84_E2 = 6.69437999014e-3

# PlanetErosionPatch target levels: (level_idx, size_px, dx_m).
LEVEL_SPECS: List[Tuple[int, int, float]] = [
    (0, 128, 1000.0),
    (1, 512, 250.0),
    (2, 512, 125.0),
]

DATASET_CONFIG = {
    "glo90": {
        "bucket": "https://copernicus-dem-90m.s3.amazonaws.com",
        "prefix": "Copernicus_DSM_COG_30",
        "approx_res_m": 90.0,
    },
    "glo30": {
        "bucket": "https://copernicus-dem-30m.s3.amazonaws.com",
        "prefix": "Copernicus_DSM_COG_10",
        "approx_res_m": 30.0,
    },
}


def tile_key(lat_floor: int, lon_floor: int, dataset: str) -> str:
    ns = "N" if lat_floor >= 0 else "S"
    ew = "E" if lon_floor >= 0 else "W"
    prefix = DATASET_CONFIG[dataset]["prefix"]
    return f"{prefix}_{ns}{abs(lat_floor):02d}_00_{ew}{abs(lon_floor):03d}_00_DEM"


def tile_url(lat_floor: int, lon_floor: int, dataset: str) -> str:
    key = tile_key(lat_floor, lon_floor, dataset)
    bucket = DATASET_CONFIG[dataset]["bucket"]
    return f"{bucket}/{key}/{key}.tif"


def download_tile(lat_floor: int, lon_floor: int, dataset: str, cache_dir: str) -> str | None:
    """Download a 1x1 deg Copernicus DEM tile. Returns local path, or None if 404 (ocean)."""
    key = tile_key(lat_floor, lon_floor, dataset)
    os.makedirs(cache_dir, exist_ok=True)
    local_path = os.path.join(cache_dir, f"{key}.tif")
    if os.path.exists(local_path) and os.path.getsize(local_path) > 0:
        return local_path

    url = tile_url(lat_floor, lon_floor, dataset)
    tmp_path = local_path + ".part"
    req = urllib.request.Request(url, headers={"User-Agent": "PlanetGen-dem-baseline/1.0"})
    try:
        print(f"Downloading {url} ...")
        with urllib.request.urlopen(req, timeout=120) as resp, open(tmp_path, "wb") as out:
            while True:
                chunk = resp.read(1024 * 1024)
                if not chunk:
                    break
                out.write(chunk)
        os.replace(tmp_path, local_path)
        return local_path
    except urllib.error.HTTPError as exc:
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        if exc.code == 404:
            print(f"  Tile {key} not found (404); treating as 0 m ocean.")
            return None
        raise
    except Exception:
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        raise


def read_geotiff(path: str) -> Tuple[np.ndarray, float, float, float, float, bool]:
    """Read float32 elevation array and WGS84 tie/scale metadata from a GeoTIFF.

    Returns (data, lon0, lat0, dlon, dlat, pixel_is_point).
    """
    with tifffile.TiffFile(path) as tif:
        page = tif.pages[0]
        data = page.asarray().astype(np.float32)
        tags = page.tags
        scale = tags[33550].value  # ModelPixelScaleTag: (sx, sy, sz)
        tie = tags[33922].value  # ModelTiepointTag: (i, j, k, x, y, z)
        dlon = float(scale[0])
        dlat = float(scale[1])
        lon0 = float(tie[3]) - float(tie[0]) * dlon
        lat0 = float(tie[4]) + float(tie[1]) * dlat

        pixel_is_point = True
        if 34735 in tags:
            gkd = tags[34735].value
            # GeoKeyDirectoryTag entries are (KeyID, TIFFTagLocation, Count, Value_Offset).
            num_keys = int(gkd[3])
            for k in range(num_keys):
                base = 4 + 4 * k
                if base + 3 < len(gkd) and int(gkd[base]) == 1025:  # GTRasterTypeGeoKey
                    # 1 = RasterPixelIsArea, 2 = RasterPixelIsPoint
                    pixel_is_point = int(gkd[base + 3]) == 2
                    break

    return data, lon0, lat0, dlon, dlat, pixel_is_point


def meters_per_degree(lat_deg: float) -> Tuple[float, float]:
    """Return (m_per_deg_lat, m_per_deg_lon) on the WGS84 ellipsoid at lat_deg."""
    phi = math.radians(lat_deg)
    sin_phi = math.sin(phi)
    denom = 1.0 - WGS84_E2 * sin_phi * sin_phi
    m_radius = WGS84_A * (1.0 - WGS84_E2) / (denom ** 1.5)
    n_radius = WGS84_A / math.sqrt(denom)
    deg = math.pi / 180.0
    return m_radius * deg, n_radius * math.cos(phi) * deg


def local_xy_to_latlon(
    x_m: np.ndarray,
    y_m: np.ndarray,
    center_lat: float,
    center_lon: float,
) -> Tuple[np.ndarray, np.ndarray]:
    """Map local metric tangent coordinates (x east, y north) to WGS84 lat/lon.

    Uses ellipsoidal meridional/parallel radii at each row latitude for high
    accuracy over 128 km windows (sub-meter distortion across typical ranges).
    """
    m_lat, _ = meters_per_degree(center_lat)
    lat = center_lat + y_m / m_lat
    phi = np.radians(lat)
    sin_phi = np.sin(phi)
    denom = 1.0 - WGS84_E2 * sin_phi * sin_phi
    n_radius = WGS84_A / np.sqrt(denom)
    m_lon = n_radius * np.cos(phi) * (math.pi / 180.0)
    lon = center_lon + x_m / m_lon
    return lat, lon


def sample_mosaic(
    lat_grid: np.ndarray,
    lon_grid: np.ndarray,
    tiles: Dict[Tuple[int, int], Tuple[np.ndarray, float, float, float, float, bool]],
) -> np.ndarray:
    """Sample elevation at (lat_grid, lon_grid) from loaded 1x1 deg tiles using bilinear interpolation."""
    out = np.zeros(lat_grid.shape, dtype=np.float32)
    lat_tiles = np.floor(lat_grid).astype(np.int32)
    lon_tiles = np.floor(lon_grid).astype(np.int32)

    unique_pairs = set(zip(lat_tiles.ravel().tolist(), lon_tiles.ravel().tolist()))
    for lt, ln in unique_pairs:
        tile = tiles.get((lt, ln))
        if tile is None:
            continue
        data, lon0, lat0, dlon, dlat, pixel_is_point = tile
        mask = (lat_tiles == lt) & (lon_tiles == ln)
        if not np.any(mask):
            continue
        lats = lat_grid[mask]
        lons = lon_grid[mask]
        # Pixel center offset: 0.0 for PixelIsPoint, 0.5 for PixelIsArea.
        offset = 0.0 if pixel_is_point else 0.5
        col = (lons - lon0) / dlon - offset
        row = (lat0 - lats) / dlat - offset
        vals = map_coordinates(data, [row, col], order=1, mode="nearest")
        vals = np.where(np.isfinite(vals), vals, 0.0)
        out[mask] = vals.astype(np.float32)

    return out


def resample_from_fine(
    fine: np.ndarray,
    fine_dx: float,
    target_size: int,
    target_dx: float,
) -> np.ndarray:
    """Anti-alias filter and resample a centered square grid from fine_dx to target_dx."""
    ratio = target_dx / fine_dx
    if ratio > 1.05:
        sigma = 0.5 * math.sqrt(ratio * ratio - 1.0)
        filtered = gaussian_filter(fine, sigma=sigma, mode="nearest")
    else:
        filtered = fine

    fine_n = fine.shape[0]
    fine_extent = fine_n * fine_dx
    target_extent = target_size * target_dx

    # Coordinates of target pixel centers in meters relative to center (y north-up -> row 0 is north).
    half_t = 0.5 * target_extent
    coords_1d = -half_t + (np.arange(target_size, dtype=np.float64) + 0.5) * target_dx
    # Convert to fine array indices.
    idx_1d = (coords_1d + 0.5 * fine_extent) / fine_dx - 0.5
    yy, xx = np.meshgrid(idx_1d, idx_1d, indexing="ij")
    out = map_coordinates(filtered, [yy, xx], order=1, mode="nearest")
    return out.astype(np.float32)


def fetch_region(
    name: str,
    center_lat: float,
    center_lon: float,
    out_dir: str,
    dataset: str = "glo90",
    cache_dir: str | None = None,
) -> str:
    region_dir = os.path.join(out_dir, name)
    os.makedirs(region_dir, exist_ok=True)
    if cache_dir is None:
        cache_dir = os.path.join(out_dir, "_tiles", dataset)

    # Full L0/L1 extent is 128 km. Build a slightly padded fine grid (132 km) at 125 m or 62.5 m.
    fine_extent_m = 132000.0
    fine_dx_m = 62.5 if dataset == "glo30" else 125.0
    fine_n = int(round(fine_extent_m / fine_dx_m))
    half = 0.5 * fine_extent_m
    x_1d = -half + (np.arange(fine_n, dtype=np.float64) + 0.5) * fine_dx_m
    # North is row 0 (decreasing y with increasing row index).
    y_1d = half - (np.arange(fine_n, dtype=np.float64) + 0.5) * fine_dx_m
    y_m, x_m = np.meshgrid(y_1d, x_1d, indexing="ij")
    lat_grid, lon_grid = local_xy_to_latlon(x_m, y_m, center_lat, center_lon)

    lat_min = int(math.floor(float(lat_grid.min())))
    lat_max = int(math.floor(float(lat_grid.max())))
    lon_min = int(math.floor(float(lon_grid.min())))
    lon_max = int(math.floor(float(lon_grid.max())))

    tiles: Dict[Tuple[int, int], Tuple[np.ndarray, float, float, float, float, bool]] = {}
    tile_names: List[str] = []
    for lt in range(lat_min, lat_max + 1):
        for ln in range(lon_min, lon_max + 1):
            local_path = download_tile(lt, ln, dataset, cache_dir)
            if local_path is not None:
                tiles[(lt, ln)] = read_geotiff(local_path)
                tile_names.append(os.path.basename(local_path))

    print(f"Mosaicking {name} ({center_lat:.3f}, {center_lon:.3f}) from {len(tiles)} tile(s) onto {fine_n}x{fine_n} @ {fine_dx_m} m/px ...")
    fine_dem = sample_mosaic(lat_grid, lon_grid, tiles)

    levels_meta = {}
    for level_idx, size_px, dx_m in LEVEL_SPECS:
        lvl_dir = os.path.join(region_dir, f"level_{level_idx}")
        os.makedirs(lvl_dir, exist_ok=True)
        grid = resample_from_fine(fine_dem, fine_dx_m, size_px, dx_m)
        out_path = os.path.join(lvl_dir, "height_m.npy")
        np.save(out_path, grid)
        levels_meta[f"level_{level_idx}"] = {
            "path": os.path.relpath(out_path, region_dir).replace("\\", "/"),
            "shape": [int(grid.shape[0]), int(grid.shape[1])],
            "dx_m": dx_m,
            "extent_km": size_px * dx_m / 1000.0,
            "min_m": float(np.min(grid)),
            "max_m": float(np.max(grid)),
            "mean_m": float(np.mean(grid)),
        }
        print(f"  L{level_idx}: {size_px}x{size_px} @ {dx_m:.0f} m/px ({size_px*dx_m/1000:.0f} km) -> "
              f"min {grid.min():.1f} m, max {grid.max():.1f} m, mean {grid.mean():.1f} m")

    meta = {
        "name": name,
        "center_lat": center_lat,
        "center_lon": center_lon,
        "dataset": dataset,
        "projection": "WGS84 local ellipsoidal tangent plane (north-up, row 0 = north)",
        "source_tiles": tile_names,
        "levels": levels_meta,
    }
    meta_path = os.path.join(region_dir, "meta.json")
    with open(meta_path, "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)
    print(f"Saved {meta_path}")
    return region_dir


def main() -> int:
    parser = argparse.ArgumentParser(description="Fetch Copernicus DEM tiles and resample to PlanetErosionPatch grids.")
    parser.add_argument("--name", required=True, help="Region folder name (e.g. nz_southern_alps).")
    parser.add_argument("--lat", type=float, required=True, help="Center latitude in degrees (north positive).")
    parser.add_argument("--lon", type=float, required=True, help="Center longitude in degrees (east positive).")
    parser.add_argument("--out-dir", required=True, help="Output base directory.")
    parser.add_argument("--dataset", choices=sorted(DATASET_CONFIG.keys()), default="glo90", help="Copernicus DEM dataset.")
    parser.add_argument("--cache-dir", default=None, help="Directory for cached raw GeoTIFF tiles.")
    args = parser.parse_args()

    fetch_region(
        name=args.name,
        center_lat=args.lat,
        center_lon=args.lon,
        out_dir=args.out_dir,
        dataset=args.dataset,
        cache_dir=args.cache_dir,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
