"""export_place.py <folder of a tile run> <patch cut of the run> <planet run> <frame>: makes <folder>/web for the viewer.

One square per level: 5 km, 1.25 km, then the joined tiles. The outer edge of each level fades into the level around it, so the picture has no step.
Heights are raw float32, the layers are PNG. The tiles themselves are not changed: the viewer reads its numbers from them.
"""
import json
import pathlib
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image
from scipy.ndimage import map_coordinates

from tile_grid import join, level_box, load_levels

LEVEL_FADE = 40
RELIEF = [(0, (78, 118, 72)), (300, (110, 140, 84)), (900, (158, 164, 106)), (1800, (182, 158, 114)), (3000, (150, 118, 92)), (4200, (128, 112, 108)), (5400, (196, 194, 196)), (6800, (246, 247, 250))]
SEA, LAKE, RIVER, ICE = (40, 80, 125), (70, 120, 190), (62, 112, 178), (225, 236, 248)
# geo::RockFamily, then what the cover is made of
ROCKS = {0: ("basalt", (74, 78, 92)), 1: ("felsic lava", (176, 130, 150)), 2: ("granite", (214, 150, 140)), 3: ("sandstone", (222, 184, 110)), 4: ("shale", (120, 128, 118)), 5: ("limestone", (206, 212, 190)), 6: ("gneiss and slate", (150, 126, 170))}
# layer: title, unit, and the colors at values of that unit
SCALES = {
    "slope": ("Slope", "degrees", [(0, (58, 82, 120)), (10, (98, 150, 130)), (25, (214, 200, 110)), (40, (214, 110, 60)), (60, (150, 30, 40))]),
    "rivers": ("Water that flows through", "log10 km2", [(-3, (46, 44, 42)), (0, (70, 74, 78)), (1, (70, 110, 150)), (3, (90, 180, 240)), (6, (240, 250, 255))]),
    "sediment": ("Loose sediment", "m", [(0, (96, 90, 86)), (1, (140, 120, 90)), (20, (214, 180, 100)), (200, (244, 226, 150)), (2000, (255, 250, 220))]),
    "ice": ("Ice", "m", [(0, (88, 92, 90)), (5, (120, 150, 170)), (200, (170, 210, 235)), (1500, (250, 253, 255))]),
    "wear": ("Rock worn off", "m", [(0, (60, 84, 110)), (500, (110, 150, 120)), (2000, (222, 190, 100)), (6000, (190, 80, 50)), (14000, (110, 20, 60))]),
    "cracks": ("Joints in the basement", "log10 per m", [(-1, (60, 80, 170)), (0, (110, 170, 190)), (0.6, (230, 220, 150)), (1.0, (210, 100, 60)), (1.4, (150, 40, 50))]),
    "rain": ("Rain", "x the mean", [(0, (200, 170, 110)), (0.6, (190, 200, 140)), (1.2, (90, 170, 150)), (3, (40, 80, 170))]),
}
FIELDS = ("height_m", "lake_depth_m", "ice_m", "sediment_m", "wear_m", "area_m2", "precip_eff")
LABELS = ("ocean", "lake_kind", "rock_family", "rock_layer")


def ramp(value: np.ndarray, stops: list) -> np.ndarray:
    at = [s[0] for s in stops]
    return np.stack([np.interp(value, at, [s[1][i] for s in stops]) for i in range(3)], -1)


def mix(under: np.ndarray, over: tuple, share: np.ndarray) -> np.ndarray:
    return under * (1.0 - share[..., None]) + np.array(over, float) * share[..., None]


def paint(f: dict, dx: float) -> dict[str, np.ndarray]:
    """The layers of one level, without light: the viewer shades them."""
    sea, lake = f["ocean"] > 0.5, (f["lake_kind"] > 1.5) & (f["lake_depth_m"] > 1.0)
    height, area = f["height_m"], f["area_m2"]
    look = mix(ramp(height, RELIEF), ICE, np.clip(f["ice_m"] / 60.0, 0, 1) * 0.85)
    # a coarse level is seen from far: only its larger rivers, or each middling one looks like a great one
    smallest = 2.0e8 * max(dx / 625.0, 1.0) ** 2
    river = np.clip((np.log10(np.maximum(area, 1.0)) - np.log10(smallest)) / 1.6, 0, 1)
    look = mix(look, RIVER, river * (f["ice_m"] < 5.0) * 0.85)
    gy, gx = np.gradient(height, dx)
    slope = np.degrees(np.arctan(np.hypot(gx, gy)))
    rock = np.zeros(height.shape + (3,))

    for key, (_, color) in ROCKS.items():
        rock[f["rock_family"] == key] = color

    rock[f["rock_layer"] == 32] = (190, 160, 90)
    out = {
        "look": look,
        "rock": rock,
    }
    values = {"slope": slope, "rivers": np.log10(np.maximum(area, dx * dx) / 1.0e6), "sediment": f["sediment_m"], "ice": f["ice_m"], "wear": f["wear_m"], "cracks": f["cracks"], "rain": f["precip_eff"]}

    for name, (_, _, stops) in SCALES.items():
        out[name] = ramp(values[name], stops)

    for name, picture in out.items():
        picture[lake] = LAKE
        picture[sea] = SEA

    return out


def read_level(folder: pathlib.Path) -> tuple[dict, float, float, float]:
    run = json.loads((folder / "run.json").read_text())
    fields = {n: np.load(folder / f"{n}.npy").astype(np.float32) for n in FIELDS + LABELS}
    return fields, float(run["dx_m"]), float(run["origin_x_m"]), float(run["origin_y_m"])


def sample(level: dict, x_m: np.ndarray, y_m: np.ndarray, field: np.ndarray) -> np.ndarray:
    return map_coordinates(field, [(y_m - level["y_m"]) / level["dx"], (x_m - level["x_m"]) / level["dx"]], order=1, mode="nearest")


def sample_around(levels: list, x_m: np.ndarray, y_m: np.ndarray, pick) -> np.ndarray:
    """The finest coarser level at each place. A piece can reach over the edge of the level just above it."""
    out = sample(levels[0], x_m, y_m, pick(levels[0]))

    for level in levels[1:]:
        height, width = pick(level).shape
        inside = (x_m >= level["x_m"]) & (y_m >= level["y_m"]) & (x_m <= level["x_m"] + (width - 1) * level["dx"]) & (y_m <= level["y_m"] + (height - 1) * level["dx"])
        out = np.where(inside, sample(level, x_m, y_m, pick(level)), out)

    return out


def edge_share(height: int, width: int) -> np.ndarray:
    """0 on the outer edge of a level, 1 from LEVEL_FADE cells inward."""
    y, x = np.arange(height), np.arange(width)
    line = lambda at, n: np.clip(np.minimum(at, n - 1 - at) / LEVEL_FADE, 0, 1)
    t = np.minimum.outer(line(y, height), line(x, width))
    return (t * t * (3 - 2 * t)).astype(np.float32)


def planet_picture(run: pathlib.Path, frame: int, out: pathlib.Path) -> np.ndarray:
    """The whole planet on a grid of longitude and latitude. Returns the surface height."""
    sys.path.insert(0, str(run.parent.parent / "tools"))
    from astropy import units
    from astropy_healpix import HEALPix
    from pcon import open_pcon

    archive = open_pcon(str(run / "continuum.pcon"))
    sea_level = json.loads((run / "raw_frames.json").read_text())["frames"][frame]["sea_level_km"]
    cells = (np.asarray(archive["elevation"][frame], np.float64) - sea_level) * 1000.0
    grid = HEALPix(int(np.sqrt(cells.size / 12)), "nested")
    width, height = 4096, 2048
    lon, lat = np.meshgrid((np.arange(width) + 0.5) * 360.0 / width, 90.0 - (np.arange(height) + 0.5) * 180.0 / height)
    index, weight = grid.bilinear_interpolation_weights(lon.ravel() * units.deg, lat.ravel() * units.deg)
    ground = (cells[index] * weight).sum(0).reshape(height, width)
    picture = ramp(ground, RELIEF)
    picture[ground <= 0] = SEA
    Image.fromarray(picture.astype(np.uint8)).save(out / "planet.png")
    surface = np.maximum(ground, 0.0).astype(np.float32)
    surface[::2, ::2].tofile(out / "planet_height.bin")
    return surface


def write_level(job: tuple) -> dict:
    out, name, level, layers = job
    level["surface"].astype(np.float32).tofile(out / f"{name}_height.bin")
    level["raw_surface"].astype(np.float32).tofile(out / f"{name}_height_raw.bin")
    level["water"].astype(np.uint8).tofile(out / f"{name}_water.bin")

    for key, picture in layers.items():
        Image.fromarray(np.clip(picture, 0, 255).astype(np.uint8)).save(out / f"{name}_{key}.png", compress_level=3)

    h, w = level["surface"].shape
    return dict(name=name, dx=level["dx"], x_m=level["x_m"], y_m=level["y_m"], width=w, height=h, source=level["source"], core=level["core"])


def main() -> None:
    folder, cut, planet, frame = pathlib.Path(sys.argv[1]).resolve(), sys.argv[2], pathlib.Path(sys.argv[3]).resolve(), int(sys.argv[4])
    out = folder / "web"
    out.mkdir(exist_ok=True)
    globe = planet_picture(planet, frame, out)
    meta = json.loads((pathlib.Path(cut + "_l0") / "patch_meta.json").read_text())
    levels = []

    for index, (source, crop) in enumerate((("level_0", 0), ("level_1", 96))):
        fields, dx, x_m, y_m = read_level(folder / source)
        fields["cracks"] = np.load(pathlib.Path(cut + ("_p5km" if index == 0 else "_l0")) / "log_joints_per_m.npy")
        inner = np.s_[crop:fields["height_m"].shape[0] - crop, crop:fields["height_m"].shape[1] - crop]
        levels.append(dict(source=source, dx=dx, x_m=x_m + crop * dx, y_m=y_m + crop * dx, fields={k: v[inner] for k, v in fields.items()}, raw=None))

    for depth, tiles in sorted(load_levels(folder).items()):
        x, y, width, height = level_box(tiles)
        dx = tiles[0].dx
        fields = {n: join(tiles, n, True, False) for n in FIELDS} | {n: join(tiles, n, True, True) for n in LABELS}
        level = dict(source=f"depth_{depth}", dx=dx, x_m=-480000.0 + x * dx, y_m=-480000.0 + y * dx, fields=fields, raw=join(tiles, "height_m", False, False), core=tiles[0].core)
        rows, columns = np.mgrid[0:height, 0:width]
        fields["cracks"] = sample(levels[1], level["x_m"] + columns * dx, level["y_m"] + rows * dx, levels[1]["fields"]["cracks"])
        levels.append(level)

    jobs = []

    for index, level in enumerate(levels):
        f = level["fields"]
        water = (f["ocean"] > 0.5) | ((f["lake_kind"] > 1.5) & (f["lake_depth_m"] > 1.0))
        lift = np.where(f["ocean"] > 0.5, 0.0, f["height_m"] + np.where(water, f["lake_depth_m"], 0.0) + f["ice_m"])
        raw = lift if level["raw"] is None else np.where(f["ocean"] > 0.5, 0.0, level["raw"] + np.where(water, f["lake_depth_m"], 0.0) + f["ice_m"])
        layers = paint(f, level["dx"])
        height, width = lift.shape
        rows, columns = np.mgrid[0:height, 0:width]
        x_m, y_m = level["x_m"] + columns * level["dx"], level["y_m"] + rows * level["dx"]
        share = edge_share(height, width)

        if index == 0:
            lat, lon = np.radians(meta["center_lat_deg"]), np.radians(meta["center_lon_deg"])
            center = np.array([np.cos(lat) * np.cos(lon), np.cos(lat) * np.sin(lon), np.sin(lat)])
            east = np.array([-np.sin(lon), np.cos(lon), 0.0])
            north = np.cross(center, east)
            point = center + (x_m[..., None] * east - y_m[..., None] * north) / 6371.0e3
            point /= np.linalg.norm(point, axis=-1, keepdims=True)
            col = (np.degrees(np.arctan2(point[..., 1], point[..., 0])) % 360.0) / 360.0 * globe.shape[1] - 0.5
            row = (90.0 - np.degrees(np.arcsin(point[..., 2]))) / 180.0 * globe.shape[0] - 0.5
            around = map_coordinates(globe, [row, col], order=1, mode="grid-wrap")
        else:
            above = levels[:index]
            around = sample_around(above, x_m, y_m, lambda k: k["surface"])
            layers = {k: v * share[..., None] + np.stack([sample_around(above, x_m, y_m, lambda q: q["layers"][k][..., i]) for i in range(3)], -1) * (1 - share[..., None]) for k, v in layers.items()}

        level["surface"] = lift * share + around * (1 - share)
        level["raw_surface"], level["water"], level["layers"] = raw, water * 255, layers
        slim = {k: level[k] for k in ("surface", "raw_surface", "water", "dx", "x_m", "y_m", "source")} | {"core": level.get("core", 0)}
        jobs.append((out, f"L{index}", slim, layers))

    with ProcessPoolExecutor(4) as pool:
        written = list(pool.map(write_level, jobs))

    index = dict(name=folder.name, place=json.loads((folder / "tree.json").read_text()).get("place", folder.name), lat=meta["center_lat_deg"], lon=meta["center_lon_deg"], radius_m=6371.0e3,
                 levels=written, layers=list(jobs[0][3]), rocks={v[0]: v[1] for v in ROCKS.values()} | {"basin fill": (190, 160, 90)},
                 scales={k: dict(title=t, unit=u, stops=v) for k, (t, u, v) in SCALES.items()})
    (out / "index.json").write_text(json.dumps(index, indent=1))
    print(folder.name, "levels", [(w["dx"], w["width"], w["height"]) for w in written])


if __name__ == "__main__":
    main()
