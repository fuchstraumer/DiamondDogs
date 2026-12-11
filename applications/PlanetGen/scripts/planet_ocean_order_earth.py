"""Earth baseline for planet_ocean_order.py: the same metrics on Earth's present-day ocean age grid.

Input: the EarthByte age grid (Seton et al. 2020, `age.2020.1.GTS2012.6m.nc`, 0.1 degree, CC BY 4.0), converted to
three .npy files (z, lon, lat) because netCDF4 has no Python 3.15 wheel yet:

    C:\\Python313\\python.exe -c "import netCDF4 as n, numpy as np; d = n.Dataset('age_2020_6m.nc'); ..."

Each HEALPix cell takes the age of its nearest grid point. NaN (continents and shelves) becomes continental crust.
Earth has no plate IDs here, so every ocean cell is on one plate: gradients cross Earth's ridges and fracture zones.
Ridges are continuous in age (both flanks near 0 My), so that changes little; fracture-zone age steps count as real.

The grid is a reconstruction (isochrons interpolated between magnetic picks), so it is smoother than the real floor.
Read it as "what a coherent floor scores", not as ground truth.
"""

from __future__ import annotations

import argparse
import os
import sys

import numpy as np

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from planet_healpix_analysis import PGHP_CELL_DTYPE, PGHP_FLAG_ALIVE, PGHP_FLAG_CONTINENTAL, get_healpix_geometry  # noqa: E402
import planet_ocean_order as poo  # noqa: E402


def earth_cells(grid_dir: str, order: int) -> np.ndarray:
    age = np.load(os.path.join(grid_dir, "age_2020_6m.npy"))
    lon = np.load(os.path.join(grid_dir, "age_2020_6m_lon.npy"))
    lat = np.load(os.path.join(grid_dir, "age_2020_6m_lat.npy"))
    z, phi, _ = get_healpix_geometry(order)
    cell_lat = np.degrees(np.arcsin(z))
    cell_lon = np.degrees(phi)
    cell_lon = np.where(cell_lon > 180.0, cell_lon - 360.0, cell_lon)
    step_lat = lat[1] - lat[0]
    step_lon = lon[1] - lon[0]
    i = np.clip(np.rint((cell_lat - lat[0]) / step_lat).astype(np.int64), 0, lat.size - 1)
    j = np.clip(np.rint((cell_lon - lon[0]) / step_lon).astype(np.int64), 0, lon.size - 1)
    sampled = age[i, j]

    cells = np.zeros(z.size, dtype=PGHP_CELL_DTYPE)
    ocean = ~np.isnan(sampled)
    cells["flags"] = PGHP_FLAG_ALIVE | np.where(ocean, 0, PGHP_FLAG_CONTINENTAL)
    cells["crust_age_my"] = np.where(ocean, sampled, 0.0)
    return cells


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("grid_dir")
    parser.add_argument("--order", type=int, required=True)
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    args = parser.parse_args()

    order = args.order
    cells = earth_cells(args.grid_dir, order)
    ocean = poo.ocean_mask(cells)
    print(f"Earth at order {order}: ocean {ocean.mean() * 100:.1f} % of cells, "
          f"age median {np.median(cells['crust_age_my'][ocean]):.1f} My")

    np.save(os.path.join(args.grid_dir, "earth_cells.npy"), cells)

    # Inspector settings (as the order 9 run's CSV); the layers are written as *_ee_earth.png
    settings = argparse.Namespace(analysis_order=8, smooth_iters=40, band_my=10.0, small_cells=64)
    pixels = poo.equal_earth_pixel_cells(args.width, args.height, order)
    scalars = poo.render_layers(cells, order, settings, args.grid_dir, "earth", pixels)
    print("inspector settings :", {k: round(v, 4) for k, v in scalars.items()})
    print("regression settings:", {k: round(v, 4) for k, v in poo.ocean_order_cells_report(cells, order).items()})
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
