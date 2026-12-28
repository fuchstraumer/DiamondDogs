"""Topographic lake map of one erosion level: hillshaded land with a hypsometric tint and contours, lakes coloured by
depth with the bed relief fading out as the water deepens, open and closed lakes in two hues, and the ocean in its own
blues. One pixel per cell (``--scale`` enlarges it).

    py -3.13 lake_map.py <run>/level_1 --out L1_lakes.png --contour-m 100

Reads height_m.npy, water_surface_m.npy, lake_state.npy (0 dry, 1 open lake, 2 closed lake, 3 dry basin floor), ocean.npy and
run.json (dx_m). See the erosion README, "Ocean, Lakes (S2), and Inherited Lakes".
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage


def hex_rgb(code: str) -> np.ndarray:
    return np.array([int(code[i : i + 2], 16) for i in (1, 3, 5)], dtype=np.float64) / 255.0


# Land tint by height above sea (m): lowland green, foothill olive, upland tan, mountain brown, high rock, snow.
LAND_STOPS = [
    (0.0, hex_rgb("#7fa86a")),
    (300.0, hex_rgb("#a9bf7d")),
    (900.0, hex_rgb("#d9cf96")),
    (1800.0, hex_rgb("#c9a578")),
    (2800.0, hex_rgb("#a4826b")),
    (3800.0, hex_rgb("#d8d2cc")),
    (5000.0, hex_rgb("#f7f7f5")),
]
# Water: shallow to deep. Open lakes fresh blue, closed lakes saline teal, ocean darker blue.
OPEN_SHALLOW, OPEN_DEEP = hex_rgb("#a7d8ec"), hex_rgb("#1d5a8c")
CLOSED_SHALLOW, CLOSED_DEEP = hex_rgb("#a9dccd"), hex_rgb("#22706b")
OCEAN_SHALLOW, OCEAN_DEEP = hex_rgb("#8ec3dd"), hex_rgb("#13325a")
SHORE = hex_rgb("#163d5c")
CONTOUR = hex_rgb("#4a3b2e")


def ramp(values: np.ndarray, stops: list[tuple[float, np.ndarray]]) -> np.ndarray:
    xs = np.array([s[0] for s in stops])
    out = np.zeros(values.shape + (3,))
    for c in range(3):
        out[..., c] = np.interp(values, xs, [s[1][c] for s in stops])
    return out


def hillshade(h: np.ndarray, dx: float) -> np.ndarray:
    # Multi-directional shade (four azimuths, weighted to the north-west light), 0..1.
    gy, gx = np.gradient(h, dx)
    slope = np.arctan(np.hypot(gx, gy))
    aspect = np.arctan2(-gx, gy)
    alt = np.radians(45.0)
    total = np.zeros_like(h)
    for az_deg, weight in ((315.0, 0.45), (270.0, 0.2), (0.0, 0.2), (225.0, 0.15)):
        az = np.radians(az_deg)
        total += weight * (np.sin(alt) * np.cos(slope) + np.cos(alt) * np.sin(slope) * np.cos(az - aspect))
    return np.clip(total, 0.0, 1.0)


def water_colour(depth: np.ndarray, shallow: np.ndarray, deep: np.ndarray, depth_scale_m: float) -> np.ndarray:
    t = (depth / (depth + depth_scale_m))[..., None]
    return shallow * (1.0 - t) + deep * t


def render(level_dir: Path, contour_m: float, scale: int) -> Image.Image:
    h = np.load(level_dir / "height_m.npy").astype(np.float64)
    water = np.load(level_dir / "water_surface_m.npy").astype(np.float64)
    state = np.load(level_dir / "lake_state.npy")
    ocean = np.load(level_dir / "ocean.npy") > 0.5
    run = json.loads((level_dir / "run.json").read_text(encoding="utf-8"))
    dx = float(run["dx_m"])
    sea = float(run.get("sea_level_offset_m", 0.0))

    shade = hillshade(h, dx)
    rgb = ramp(h - sea, LAND_STOPS) * (0.45 + 0.65 * shade)[..., None]

    # Contours: thin lines every contour_m, index lines every 5; land only.
    band = np.floor((h - sea) / contour_m)
    edge = np.zeros_like(h, dtype=bool)
    edge[:-1, :] |= band[:-1, :] != band[1:, :]
    edge[:, :-1] |= band[:, :-1] != band[:, 1:]
    index = np.zeros_like(edge)
    band5 = np.floor((h - sea) / (5.0 * contour_m))
    index[:-1, :] |= band5[:-1, :] != band5[1:, :]
    index[:, :-1] |= band5[:, :-1] != band5[:, 1:]
    land = ~ocean & ((state < 1) | (state > 2.5))
    for mask, alpha in ((edge & land, 0.18), (index & land, 0.35)):
        rgb[mask] = rgb[mask] * (1.0 - alpha) + CONTOUR * alpha

    # Lakes and ocean: the colour deepens with depth and the bed's shading fades as exp(-depth / 25 m).
    # The water surface of a closed basin is its rim (the route for sediment), so the lake takes its highest wet cell.
    lakes, count = ndimage.label(np.abs(state - 2.0) < 0.5, structure=np.ones((3, 3)))
    if count > 0:
        level = np.concatenate(([0.0], np.atleast_1d(ndimage.maximum(h, lakes, np.arange(1, count + 1)))))
        water = np.where(lakes > 0, level[lakes], water)
    lake_depth = np.maximum(water - h, 0.0)
    bed_light = (0.55 + 0.6 * shade)[..., None]
    for code_lo, code_hi, shallow, deep in ((0.5, 1.5, OPEN_SHALLOW, OPEN_DEEP), (1.5, 2.5, CLOSED_SHALLOW, CLOSED_DEEP)):
        m = (state > code_lo) & (state < code_hi) & ~ocean
        if not m.any():
            continue
        col = water_colour(lake_depth, shallow, deep, 40.0)
        fade = np.exp(-lake_depth / 25.0)[..., None]
        lit = col * (fade * bed_light + (1.0 - fade))
        rgb[m] = lit[m]

    ocean_depth = np.maximum(sea - h, 0.0)
    col = water_colour(ocean_depth, OCEAN_SHALLOW, OCEAN_DEEP, 400.0)
    fade = np.exp(-ocean_depth / 150.0)[..., None]
    lit = col * (fade * bed_light + (1.0 - fade))
    rgb[ocean] = lit[ocean]

    # Shorelines: a thin dark line where a lake meets land.
    wet = (state >= 1) & (state <= 2) & ~ocean
    shore = np.zeros_like(wet)
    shore[1:, :] |= wet[1:, :] != wet[:-1, :]
    shore[:, 1:] |= wet[:, 1:] != wet[:, :-1]
    shore &= wet
    rgb[shore] = rgb[shore] * 0.45 + SHORE * 0.55

    img = Image.fromarray((np.clip(rgb, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8))
    if scale > 1:
        img = img.resize((img.width * scale, img.height * scale), Image.Resampling.LANCZOS)
    return add_legend(img, dx, h.shape[1], contour_m)


def add_legend(img: Image.Image, dx: float, cells: int, contour_m: float) -> Image.Image:
    pad = 34
    out = Image.new("RGB", (img.width, img.height + pad), (250, 250, 248))
    out.paste(img, (0, 0))
    d = ImageDraw.Draw(out)
    font = ImageFont.load_default()
    y0 = img.height + 8
    x = 8
    for label, shallow, deep in (("open lake", OPEN_SHALLOW, OPEN_DEEP), ("closed lake", CLOSED_SHALLOW, CLOSED_DEEP)):
        for i in range(60):
            c = water_colour(np.array([i * 2.0]), shallow, deep, 40.0)[0]
            d.line([(x + i, y0), (x + i, y0 + 10)], fill=tuple(int(v * 255) for v in c))
        d.text((x, y0 + 12), f"{label} 0-120 m", fill=(40, 40, 40), font=font)
        x += 120
    d.text((x, y0), f"{cells * dx / 1000:.0f} km across, {dx:.0f} m cells, contours {contour_m:.0f} m", fill=(40, 40, 40), font=font)
    return out


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("level_dir", type=Path)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--contour-m", type=float, default=100.0)
    p.add_argument("--scale", type=int, default=1)
    a = p.parse_args()
    render(a.level_dir, a.contour_m, a.scale).save(a.out)
    print(f"Saved {a.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
