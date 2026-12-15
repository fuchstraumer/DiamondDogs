"""E0 erosion reference: run fastscapelib on one E0 patch (docs/planetgen-gpu-erosion-plan.md, E0).

The CPU reference that the GPU erosion is compared against. It reads the patch file of e0_patch.py and runs the
erosion plan's law on it: dh/dt = U - K A^m S^n (stream power; m = 0.5, n = 1) plus hillslope diffusion. U is the
patch's uplift, K is k times the patch's erodibility multiplier. Ocean pixels are the base level at the sea surface: K is 0 there, each step resets
them to about 0 m (SEA_SLOPE_SCALE; this fastscapelib build has no per-node status setter), and land stays at or above LAND_FLOOR_M. The
seafloor goes back into the outputs at the end.
fastscapelib (Bovy, Braun et al., GPL-3.0) is used as a library, offline only; it does not ship.

Start height (erosion plan, section 3.1): the patch's start elevation plus a small noise of a few pixels, which only
breaks the symmetry of flat areas.

Writes height_m.npy and area_m2.npy (cropped by the patch margin), height_full_m.npy (with the margin), (drainage area of the last step), run.json and a hillshade PNG beside the output.

Usage:
  python e0_reference.py --patch <file.npz> --my <duration> --dt-yr <step> --k <stream power K> --kd <m^2/yr>
                         --seed <int> --out <dir>
"""

from __future__ import annotations

import argparse
import json
import os
import time

import numpy as np
from PIL import Image
from scipy import ndimage

import fastscapelib as fs

M_EXPONENT = 0.5
N_EXPONENT = 1.0
MFD_EXPONENT = 1.1
# the symmetry-breaking noise: amplitude in metres, size in pixels
START_NOISE_M = 5.0
START_NOISE_PX = 2.0
# land stays above the sea surface: rivers grade to sea level, not below it
LAND_FLOOR_M = 0.5
# The sea in the erosion is the seafloor scaled by this factor: within a few metres of 0 m, but sloped. A flat sea
# gives NaN weights in fastscapelib's multiple-flow router.
SEA_SLOPE_SCALE = 1e-3


def hillshade(h, dx):
    gy, gx = np.gradient(h, dx)
    normal = np.stack([-gx, -gy, np.ones_like(h)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    light = np.array([-0.5, 0.5, 0.7])
    return np.clip(normal @ (light / np.linalg.norm(light)), 0.0, 1.0)


def save_view(path, h, ocean, dx):
    shade = hillshade(h, dx)
    land = np.clip(h / max(h.max(), 1.0), 0.0, 1.0)
    colour = np.stack([0.45 + 0.4 * land, 0.50 + 0.25 * land, 0.35 + 0.3 * land], axis=-1) * (0.3 + 0.7 * shade[..., None])
    sea = np.array([0.10, 0.20, 0.35])
    colour = np.where(ocean[..., None], sea, colour)
    Image.fromarray((np.clip(colour, 0.0, 1.0) * 255.0).astype(np.uint8)).save(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--my", type=float, required=True, help="erosion time in My")
    parser.add_argument("--dt-yr", type=float, required=True)
    parser.add_argument("--k", type=float, required=True, help="stream power K (m^(1-2m)/yr)")
    parser.add_argument("--kd", type=float, required=True, help="hillslope diffusion (m^2/yr)")
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    patch = np.load(args.patch)
    dx = float(patch["dx_m"])
    ocean = patch["ocean"].astype(bool)
    uplift = np.where(ocean, 0.0, patch["uplift_mm_yr"].astype(np.float64) * 1e-3)
    rng = np.random.default_rng(args.seed)
    noise = ndimage.gaussian_filter(rng.standard_normal(ocean.shape), START_NOISE_PX)
    noise *= START_NOISE_M / max(noise.std(), 1e-12)
    h = patch["start_m"].astype(np.float64) + np.where(ocean, 0.0, noise)
    margin = int(patch["margin_px"]) if "margin_px" in patch else 0

    def crop(values):
        return values[margin:values.shape[0] - margin, margin:values.shape[1] - margin]

    save_view(os.path.join(args.out, "0_start.png"), crop(h), crop(ocean), dx)

    # The erosion sees about the sea surface on ocean pixels, not the seafloor: the base level of the rivers is sea
    # level. With the seafloor there, the coast cut toward depths of kilometres, and inland valleys fell below sea level.
    seafloor = h.copy()
    sea = np.minimum(seafloor, 0.0) * SEA_SLOPE_SCALE
    h = np.where(ocean, sea, h)
    grid = fs.RasterGrid(list(h.shape), [dx, dx], fs.NodeStatus.FIXED_VALUE)
    flow = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.MSTSinkResolver(), fs.MultiFlowRouter(MFD_EXPONENT)])
    k_field = np.where(ocean, 0.0, args.k * patch["k_mult"].astype(np.float64))
    spl = fs.SPLEroder(flow, k_field, M_EXPONENT, N_EXPONENT, 1e-5)
    diffusion = fs.DiffusionADIEroder(grid, args.kd)
    steps = int(round(args.my * 1e6 / args.dt_yr))
    started = time.perf_counter()
    area = np.zeros_like(h)

    for step in range(steps):
        h = h + uplift * args.dt_yr
        flow.update_routes(h)
        area = flow.accumulate(1.0)
        h = h - spl.erode(h, area, args.dt_yr)
        h = h - diffusion.erode(h, args.dt_yr)
        h = np.where(ocean, sea, np.maximum(h, LAND_FLOOR_M))

        if step % max(1, steps // 10) == 0:
            print(f"  step {step}/{steps}: max {h.max():.0f} m, mean land {h[~ocean].mean():.0f} m "
                  f"({time.perf_counter() - started:.1f} s)")

    h = np.where(ocean, seafloor, h)
    # the kept area: the margin is eroded with the patch, then cropped (e0_patch.py)
    np.save(os.path.join(args.out, "height_full_m.npy"), h.astype(np.float32))
    np.save(os.path.join(args.out, "height_m.npy"), crop(h).astype(np.float32))
    np.save(os.path.join(args.out, "area_m2.npy"), crop(area).astype(np.float32))
    save_view(os.path.join(args.out, "1_eroded.png"), crop(h), crop(ocean), dx)
    json.dump({"patch": os.path.abspath(args.patch), "my": args.my, "dt_yr": args.dt_yr, "k": args.k, "kd": args.kd,
               "seed": args.seed, "m": M_EXPONENT, "n": N_EXPONENT, "mfd": MFD_EXPONENT,
               "seconds": time.perf_counter() - started}, open(os.path.join(args.out, "run.json"), "w"), indent=2)
    print(f"done in {time.perf_counter() - started:.1f} s -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
