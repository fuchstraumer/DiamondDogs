"""Writes healpix_reference.txt for planet_geo_tests from astropy-healpix (an independent HEALPix implementation).

Run it again only when the sample set should change:
  C:\\Python313\\python.exe make_healpix_reference.py

Line formats (one sample per line, space separated):
  P order index dx dy x y z   a point at offset (dx, dy) in [0, 1] inside nested pixel `index`, as a unit vector
  N order index n0 .. n7      the 8 neighbours (W, NW, N, NE, E, SE, S, SW), -1 where missing
"""

import os

import astropy.units as u  # noqa: F401  (astropy_healpix returns astropy quantities)
import numpy as np
from astropy_healpix import HEALPix

SAMPLES_PER_ORDER = 200
NEIGHBOR_SAMPLES_PER_ORDER = 50
SEED = 20261210


def main():
    rng = np.random.default_rng(SEED)
    lines = []

    for order in range(0, 11):
        hp = HEALPix(nside=1 << order, order="nested")
        pixel_count = 12 << (2 * order)
        indices = rng.integers(0, pixel_count, SAMPLES_PER_ORDER)
        offsets = rng.random((SAMPLES_PER_ORDER, 2))
        lon, lat = hp.healpix_to_lonlat(indices, dx=offsets[:, 0], dy=offsets[:, 1])
        x = np.cos(lat.rad) * np.cos(lon.rad)
        y = np.cos(lat.rad) * np.sin(lon.rad)
        z = np.sin(lat.rad)

        for i in range(SAMPLES_PER_ORDER):
            lines.append(f"P {order} {indices[i]} {offsets[i, 0]:.17g} {offsets[i, 1]:.17g} "
                         f"{x[i]:.17g} {y[i]:.17g} {z[i]:.17g}")

        # every face corner pixel at low orders, random pixels above
        if order <= 2:
            neighbor_indices = np.arange(pixel_count)
        else:
            neighbor_indices = rng.integers(0, pixel_count, NEIGHBOR_SAMPLES_PER_ORDER)

        # astropy-healpix returns them in our order (W, NW, N, NE, E, SE, S, SW; W = -x, N = +y), -1 where missing
        ours = hp.neighbours(neighbor_indices)

        for i, index in enumerate(neighbor_indices):
            lines.append(f"N {order} {index} " + " ".join(str(int(n)) for n in ours[:, i]))

    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "healpix_reference.txt")

    with open(path, "w", newline="\n") as out:
        out.write("\n".join(lines) + "\n")

    print(f"wrote {len(lines)} lines to {path}")


if __name__ == "__main__":
    main()
