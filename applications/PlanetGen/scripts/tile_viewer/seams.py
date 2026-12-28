"""seams.py <folder of a tile run>: how well do tiles agree that were eroded apart? For each pair of neighbours, in the strip both of them hold.

Height: rms difference on the line between the cores, against the relief that the ground has over the same few cells.
Rivers: of the large rivers of one tile that cross the line, how many has the other tile within 3 cells.
"""
import pathlib
import sys

import numpy as np
from scipy.ndimage import maximum_filter, uniform_filter

from tile_grid import CELLS, CORE, MARGIN, load_levels


def strip(tile, x: int, y: int, width: int, height: int, name: str) -> np.ndarray:
    return tile.load(name)[y - tile.y:y - tile.y + height, x - tile.x:x - tile.x + width].astype(np.float64)


def compare(a, b) -> dict | None:
    """a is left of b, or above it."""
    if a.y == b.y and b.x - a.x == CORE:
        box = (b.x + MARGIN - 16, a.y + MARGIN, 32, CORE)
    elif a.x == b.x and b.y - a.y == CORE:
        box = (a.x + MARGIN, b.y + MARGIN - 16, CORE, 32)
    else:
        return None

    ha, hb = (strip(t, *box, "height_m") for t in (a, b))
    land = (strip(a, *box, "ocean") < 0.5) & (strip(b, *box, "ocean") < 0.5)

    if land.mean() < 0.2:
        return None

    mean = 0.5 * (ha + hb)
    relief = np.sqrt(np.maximum(uniform_filter(mean * mean, 17) - uniform_filter(mean, 17) ** 2, 0.0))
    out = dict(land=land.mean(), rms=np.sqrt(((ha - hb)[land] ** 2).mean()), relief=np.sqrt((relief[land] ** 2).mean()), corr=np.corrcoef(ha[land], hb[land])[0, 1], kin=a.id[:-1] == b.id[:-1])
    # 200 cells of water: a river that this level draws, not a gully
    limit = 200.0 * a.dx * a.dx
    aa, ab = (np.where(land, strip(t, *box, "area_m2"), 0.0) for t in (a, b))
    found = [(aa > limit) & (maximum_filter(ab, 7) > 0.5 * aa), (ab > limit) & (maximum_filter(aa, 7) > 0.5 * ab)]
    rivers = [(aa > limit), (ab > limit)]
    count = sum(int(r.sum()) for r in rivers)
    out["rivers"] = sum(int(f.sum()) for f in found) / count if count > 40 else np.nan
    return out


def main() -> None:
    folder = pathlib.Path(sys.argv[1])

    for depth, tiles in sorted(load_levels(folder).items()):
        pairs = [r for a in tiles for b in tiles if a is not b and (r := compare(a, b)) is not None]

        for kin, label in ((True, "same parent"), (False, "two parents")):
            rows = [r for r in pairs if r["kin"] == kin]

            if rows:
                mean = {k: np.nanmean([r[k] for r in rows]) for k in ("rms", "relief", "corr", "rivers")}
                worst = max(r["rms"] for r in rows)
                print(f"{tiles[0].dx:7.1f} m, {label}: {len(rows):2d} seams, height differs {mean['rms']:6.1f} m rms (worst {worst:.0f}), relief there {mean['relief']:6.1f} m, "
                      f"ratio {mean['rms'] / mean['relief']:.2f}, corr {mean['corr']:.4f}, rivers that meet {100 * mean['rivers']:.0f} %")


if __name__ == "__main__":
    main()
