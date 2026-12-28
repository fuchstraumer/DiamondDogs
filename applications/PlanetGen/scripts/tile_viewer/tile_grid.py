"""Where the tiles of one erosion tree lie, and how they join into one picture per level.

A tile has 512 x 512 cells and answers for the 384 x 384 in the middle. Two tiles side by side share a strip 128 cells wide.
A run of whole pieces (ids w, ww, www ...) has one large tile per level, which answers for all but the same margin.
Positions are cells of the tile's own level, counted from the corner (0, 0) of the patch above the tree (level_1).
"""
import json
import pathlib
from concurrent.futures import ThreadPoolExecutor

import numpy as np

CELLS = 512
CORE = 384
MARGIN = (CELLS - CORE) // 2
# half the width of the fade across the border of two cores
FADE = 24


class Tile:
    def __init__(self, folder: pathlib.Path, tile_id: str, origin_m: tuple[float, float]) -> None:
        self.id = tile_id
        self.folder = folder / tile_id
        run = json.loads((self.folder / "run.json").read_text())
        self.dx = float(run["dx_m"])
        self.cells = int(run["width"])
        self.core = self.cells - 2 * MARGIN
        # the first cell, in metres of the patch's plane (y points south)
        self.x_m, self.y_m = float(run["origin_x_m"]), float(run["origin_y_m"])
        # the cells of one level lie on one grid
        self.x = round((self.x_m - origin_m[0]) / self.dx)
        self.y = round((self.y_m - origin_m[1]) / self.dx)

    def load(self, name: str) -> np.ndarray:
        return np.load(self.folder / f"{name}.npy")


def load_levels(folder: pathlib.Path) -> dict[int, list[Tile]]:
    """Finished tiles by depth (1 = 625 m)."""
    tree = json.loads((folder / "tree.json").read_text())
    done = [t["id"] for t in tree["tiles"] if (folder / t["id"] / "run.json").exists() and (folder / t["id"] / "height_m.npy").exists()]
    levels: dict[int, list[Tile]] = {}

    for tile_id in done:
        levels.setdefault(len(tile_id) if tile_id[0] == "w" else len(tile_id) - 1, []).append(Tile(folder, tile_id, (-480000.0, -480000.0)))

    return levels


def core_weight(cells: int, soft: bool) -> np.ndarray:
    """1 inside the core, 0 beyond the fade, a smooth step between. The weights of two neighbours sum to 1."""
    at = np.arange(cells) + 0.5
    inside = np.minimum(at - MARGIN, cells - MARGIN - at)

    if not soft:
        line = (inside > 0).astype(np.float64)
        return np.outer(line, line)

    t = np.clip(0.5 + inside / (2 * FADE), 0.0, 1.0)
    line = t * t * (3.0 - 2.0 * t)
    return np.outer(line, line)


def level_box(tiles: list[Tile]) -> tuple[int, int, int, int]:
    """x, y, width and height of the cores together, in cells."""
    x0 = min(t.x for t in tiles) + MARGIN
    y0 = min(t.y for t in tiles) + MARGIN
    x1 = max(t.x + t.cells for t in tiles) - MARGIN
    y1 = max(t.y + t.cells for t in tiles) - MARGIN
    return x0, y0, x1 - x0, y1 - y0


def join(tiles: list[Tile], name: str, fade: bool, labels: bool) -> np.ndarray:
    """One field of a level. Labels (rock, lake state) and fade=False take the tile whose core holds the cell."""
    x0, y0, width, height = level_box(tiles)
    total = np.zeros((height, width), np.float64)
    weights = np.zeros((height, width), np.float64)
    weight = core_weight(tiles[0].cells, fade and not labels)

    with ThreadPoolExecutor(8) as pool:
        fields = list(pool.map(lambda t: t.load(name).astype(np.float64), tiles))

    for tile, field in zip(tiles, fields):
        left, top = max(tile.x, x0), max(tile.y, y0)
        right, bottom = min(tile.x + tile.cells, x0 + width), min(tile.y + tile.cells, y0 + height)
        own = np.s_[top - tile.y:bottom - tile.y, left - tile.x:right - tile.x]
        out = np.s_[top - y0:bottom - y0, left - x0:right - x0]
        total[out] += field[own] * weight[own]
        weights[out] += weight[own]

    return (total / np.maximum(weights, 1e-9)).astype(np.float32)
