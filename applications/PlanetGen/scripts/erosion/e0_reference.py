"""E0 erosion reference: run fastscapelib on one E0 patch (docs/planetgen-gpu-erosion-plan.md, E0).

The CPU reference that the GPU erosion is compared against. It reads the patch file of e0_patch.py and runs the
erosion plan's law on it: dh/dt = U - K A^m S^n (stream power; m = 0.5, n = 1) plus hillslope diffusion. U is the
patch's uplift, K is k times the patch's erodibility multiplier, or with --strata <model.json>, k times the erodibility of
the rock layer at the surface (strata.py, the stratigraphy function s(p)). Ocean pixels are the base level at the
sea surface: K is 0 there, each step resets
them to about 0 m (SEA_SLOPE_SCALE; this fastscapelib build has no per-node status setter), and land stays at or above LAND_FLOOR_M. The
seafloor goes back into the outputs at the end.
fastscapelib (Bovy, Braun et al., GPL-3.0) is used as a library, offline only; it does not ship.

Start height (erosion plan, section 3.1): the patch's start elevation plus a small noise of a few pixels, which only
breaks the symmetry of flat areas.

Writes height_m.npy and area_m2.npy (cropped by the patch margin), height_full_m.npy (with the margin), (drainage area of the last step), run.json and a hillshade PNG beside the output.

Usage:
  python e0_reference.py --patch <file.npz> --my <duration> --dt-yr <step> --k <stream power K> --kd <m^2/yr>
                         --seed <int> --strata <none | model.json> --talus-passes <N> --out <dir>

Strata: the layers ride with the rock. s(p) is evaluated at the rock-frame elevation, the height minus the uplift
so far, so uplift carries the layers up and erosion cuts down through them. u is the pixel position in metres from
the patch centre (x east along columns, y north up the rows). Writes 2_geology.png (the layer at the surface over
the hillshade) and layer.npy.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import time

import numpy as np
from PIL import Image
from scipy import ndimage

import fastscapelib as fs

import strata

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
# The sea also falls this much per pixel of distance from land, so it is never flat: a cubic upsample (e0_refine.py)
# leaves ocean pixels at or above 0 m near the coast, which the scale alone turns into an exactly flat 0 m sea.
SEA_DISTANCE_SLOPE_M = 1e-3
# talus: the 8 neighbours, the share of the excess that moves per neighbour per pass (a cell can give to several
# neighbours in one pass, so it stays well under 1/2), and the stable slope without a strata model
TALUS_OFFSETS = [(dr, dc) for dr in (-1, 0, 1) for dc in (-1, 0, 1) if (dr, dc) != (0, 0)]
TALUS_RELAX = 0.125
UNIFORM_TALUS_DEG = 35.0


def hillshade(h, dx):
    gy, gx = np.gradient(h, dx)
    normal = np.stack([-gx, -gy, np.ones_like(h)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    light = np.array([-0.5, 0.5, 0.7])
    return np.clip(normal @ (light / np.linalg.norm(light)), 0.0, 1.0)


# Fixed absolute-elevation SatMap ramp (metres above sea level, Earth-scale stops 0..5000 m).
# Combined with slope-driven rock exposure, curvature AO, and warm/cool dual-light shading so
# elevation bands break up naturally like Gaea SatMaps rather than flat contour stripes.
SATMAP_STOPS_M = np.array([0.0, 150.0, 450.0, 900.0, 1450.0, 2000.0, 2700.0, 3400.0, 4100.0, 4800.0])
SATMAP_VEG_COLORS = np.array([
    [0.10, 0.27, 0.14],  # 0 m: deep coastal forest green
    [0.16, 0.35, 0.16],  # 150 m: rich lowland verdant green
    [0.29, 0.43, 0.21],  # 450 m: sunlit meadow / olive green
    [0.48, 0.50, 0.26],  # 900 m: warm dry grass / foothills
    [0.62, 0.54, 0.34],  # 1450 m: arid steppe / ochre upland
    [0.54, 0.49, 0.39],  # 2000 m: subalpine sage / buff scree
    [0.46, 0.45, 0.44],  # 2700 m: cool alpine lichen / grey scree
    [0.36, 0.37, 0.40],  # 3400 m: high alpine slate
    [0.74, 0.77, 0.81],  # 4100 m: snowline transition
    [0.95, 0.96, 0.98],  # 4800 m+: permanent snow
])
SATMAP_ROCK_STOPS_M = np.array([0.0, 800.0, 1800.0, 3000.0, 4500.0])
SATMAP_ROCK_COLORS = np.array([
    [0.46, 0.41, 0.35],  # warm lowland sandstone/cliff
    [0.44, 0.42, 0.40],  # mid-elevation grey-brown rock
    [0.35, 0.36, 0.39],  # cool slate grey
    [0.24, 0.25, 0.28],  # dark basalt / granite peaks
    [0.28, 0.29, 0.33],  # exposed dark alpine cliff above snowline
])


def _smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / max(edge1 - edge0, 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def hypsometric_color(h):
    h_clamped = np.clip(h, SATMAP_STOPS_M[0], SATMAP_STOPS_M[-1])
    channels = [np.interp(h_clamped, SATMAP_STOPS_M, SATMAP_VEG_COLORS[:, c]) for c in range(3)]
    return np.stack(channels, axis=-1)


def satmap_render(h, ocean, dx, area=None):
    """Gaea SatMap-inspired shading: elevation + slope-driven rock exposure + flow moisture + warm/cool relief."""
    gy, gx = np.gradient(h, dx)
    slope_mag = np.hypot(gx, gy)
    slope_deg = np.degrees(np.arctan(slope_mag))

    # Base vegetation/biome color by absolute elevation
    veg = hypsometric_color(h)

    # Moisture / alluvial darkening in concave valleys and along drainage paths
    if area is not None:
        wet = _smoothstep(0.5, 3.0, np.log10(np.maximum(area / 1e6, 0.1)))
        lush = np.array([0.11, 0.30, 0.14])
        # Valley greening fades above alpine treeline (~2600 m)
        treeline = 1.0 - _smoothstep(2200.0, 3100.0, h)
        veg = veg * (1.0 - 0.55 * wet[..., None] * treeline[..., None]) + lush * (0.55 * wet[..., None] * treeline[..., None])

    # Bare rock exposure on steep slopes (and exposed dark cliffs shedding snow above snowline)
    hc_r = np.clip(h, SATMAP_ROCK_STOPS_M[0], SATMAP_ROCK_STOPS_M[-1])
    rock = np.stack([np.interp(hc_r, SATMAP_ROCK_STOPS_M, SATMAP_ROCK_COLORS[:, c]) for c in range(3)], axis=-1)
    # Steep slopes shed soil/veg; above 3600 m, steep cliffs also shed snow
    rock_blend = _smoothstep(8.0, 24.0, slope_deg)
    snow_shed = _smoothstep(3400.0, 4200.0, h) * _smoothstep(28.0, 45.0, slope_deg)
    albedo = veg * (1.0 - rock_blend[..., None]) + rock * rock_blend[..., None]
    albedo = albedo * (1.0 - snow_shed[..., None]) + rock * snow_shed[..., None]

    # Multi-scale curvature / cavity AO (brightens ridges, subtly darkens incised valleys)
    smooth_h = ndimage.gaussian_filter(np.where(ocean, 0.0, h), sigma=2.5, mode="nearest")
    curv = np.clip((h - smooth_h) / max(0.08 * dx, 25.0), -1.0, 1.0)
    ao = 1.0 + 0.14 * curv

    # Dual-light hillshade: warm NW key sun + cool SE sky fill
    normal = np.stack([-gx, -gy, np.ones_like(h)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    sun_dir = np.array([-0.55, 0.55, 0.62])
    sun_dir /= np.linalg.norm(sun_dir)
    fill_dir = np.array([0.50, -0.45, 0.74])
    fill_dir /= np.linalg.norm(fill_dir)

    ndotl = np.clip(normal @ sun_dir, 0.0, 1.0)
    fill = np.clip(normal @ fill_dir, 0.0, 1.0)
    lighting = (ndotl[..., None] * np.array([1.05, 1.00, 0.92]) * 0.78
                + fill[..., None] * np.array([0.75, 0.85, 1.02]) * 0.28
                + 0.10) * ao[..., None]

    colour = albedo * lighting
    # Slight depth-graded sea
    sea = np.array([0.07, 0.17, 0.33])
    colour = np.where(ocean[..., None], sea, colour)
    return np.clip(colour, 0.0, 1.0)


def save_view(path, h, ocean, dx, area=None):
    colour = satmap_render(h, ocean, dx, area=area)
    Image.fromarray((colour * 255.0).astype(np.uint8)).save(path)


def dip_slope_critical_tan(base_tan, h, bedding_normal, dx):
    """Caps the stable slope at the bedding dip where beds dip toward the open slope face.

    In u-coordinates (x east along columns, y north up rows), the downhill direction of the terrain is
    (-dh/dx, -dh/dy) = (-dh/dc, +dh/dr). The bedding plane dips along the horizontal projection of its upward
    normal (nx, ny): since normal = (-s_x, -s_y, 1) / L, (nx, ny) points directly down-dip. When down-dip aligns
    with downhill (dot > 0), blocks can slide out along the bedding plane, so the critical slope is capped at
    the bedding dip tan(dip) = hypot(nx, ny) / nz."""
    dh_dr, dh_dc = np.gradient(h, dx)
    down_x = -dh_dc
    down_y = dh_dr
    down_len = np.hypot(down_x, down_y)
    nx = bedding_normal[..., 0]
    ny = bedding_normal[..., 1]
    nz = np.maximum(bedding_normal[..., 2], 1e-4)
    dip_len = np.hypot(nx, ny)
    dip_tan = dip_len / nz
    # cosine between terrain downhill and bedding down-dip; only cap where beds dip toward the face
    cos_align = (down_x * nx + down_y * ny) / np.maximum(down_len * dip_len, 1e-12)
    dip_toward = (down_len > 1e-6) & (dip_len > 1e-4) & (cos_align > 0.25)
    return np.where(dip_toward, np.minimum(base_tan, dip_tan), base_tan)


def talus_relax(h, critical_tan, land, dx, iterations):
    """Threshold hillslopes: where the drop to a neighbour is steeper than the upper cell's rock can stand
    (critical_tan, per cell), part of the excess moves down to that neighbour. Mass is conserved; the outer ring of
    the patch (fixed edges) neither gives nor takes. One call is a few relaxation passes, not a time step: the
    collapse is fast next to the My of stream power."""
    rows, cols = h.shape
    inner = np.zeros_like(land)
    inner[1:-1, 1:-1] = True
    can_give = land & inner

    for _ in range(iterations):
        delta = np.zeros_like(h)

        for dr, dc in TALUS_OFFSETS:
            # the neighbour at (r + dr, c + dc), for the cells that have one inside the array
            src = (slice(max(0, -dr), rows - max(0, dr)), slice(max(0, -dc), cols - max(0, dc)))
            dst = (slice(max(0, dr), rows - max(0, -dr)), slice(max(0, dc), cols - max(0, -dc)))
            distance = dx * math.hypot(dr, dc)
            excess = (h[src] - h[dst]) - critical_tan[src] * distance
            move = np.where(can_give[src] & inner[dst] & (excess > 0.0), TALUS_RELAX * excess, 0.0)
            delta[src] -= move
            delta[dst] += move

        h = h + delta

    return h


def save_geology(path, h, ocean, dx, colours):
    shade = hillshade(h, dx)
    colour = colours * (0.35 + 0.65 * shade[..., None])
    sea = np.array([0.10, 0.20, 0.35])
    colour = np.where(ocean[..., None], sea, colour)
    Image.fromarray((np.clip(colour, 0.0, 1.0) * 255.0).astype(np.uint8)).save(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--my", type=float, required=True, help="erosion time in My")
    parser.add_argument("--dt-yr", type=float, required=True)
    parser.add_argument("--k", type=float, required=True, help="stream power K (m^(1-2m)/yr)")
    parser.add_argument("--kd", type=float, required=True, help="hillslope diffusion (m^2/yr); with --strata, times the diffusivity of the exposed layer")
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--strata", required=True, help="none, or a strata model JSON (strata.py)")
    parser.add_argument("--talus-passes", type=int, required=True,
                        help="talus relaxation passes per step (0 = off); the stable slope is each layer's talus_deg")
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
    sea = np.minimum(seafloor, 0.0) * SEA_SLOPE_SCALE - SEA_DISTANCE_SLOPE_M * ndimage.distance_transform_edt(ocean)
    h = np.where(ocean, sea, h)
    grid = fs.RasterGrid(list(h.shape), [dx, dx], fs.NodeStatus.FIXED_VALUE)
    flow = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.MSTSinkResolver(), fs.MultiFlowRouter(MFD_EXPONENT)])
    k_field = np.where(ocean, 0.0, args.k * patch["k_mult"].astype(np.float64))
    model = None if args.strata == "none" else strata.load_model(args.strata)
    rows, cols = np.indices(h.shape)
    # a refined patch carries its centre in its parent's strata frame and the uplift its rock had before
    u_origin = patch["u_origin_m"].astype(np.float64) if "u_origin_m" in patch else np.zeros(2)
    u_x = (cols - 0.5 * (h.shape[1] - 1)) * dx + u_origin[0]
    u_y = (0.5 * (h.shape[0] - 1) - rows) * dx + u_origin[1]
    uplifted = patch["uplifted_m"].astype(np.float64) if "uplifted_m" in patch else np.zeros_like(h)

    def eval_strata(height):
        return strata.evaluate(model, u_x, u_y, height - uplifted)

    def layer_now(height):
        return eval_strata(height)["layer"]

    if model is not None:
        erodibility = strata.layer_table(model, "erodibility")
        diffusivity = strata.layer_table(model, "diffusivity")
        talus_tan = np.tan(np.radians(strata.layer_table(model, "talus_deg")))
        k_field = np.where(ocean, 0.0, args.k * erodibility[layer_now(h)])

    # edge inflow (e0_patch.py --inflow-context): accumulate multiplies the source by the cell area
    inflow = patch["inflow_m2"].astype(np.float64) if "inflow_m2" in patch else np.zeros_like(h)
    source = 1.0 + inflow / (dx * dx)
    spl = fs.SPLEroder(flow, k_field, M_EXPONENT, N_EXPONENT, 1e-5)
    diffusion = fs.DiffusionADIEroder(grid, args.kd)
    steps = int(round(args.my * 1e6 / args.dt_yr))
    started = time.perf_counter()
    area = np.zeros_like(h)

    for step in range(steps):
        h = h + uplift * args.dt_yr
        uplifted = uplifted + uplift * args.dt_yr

        if model is not None:
            exposed = layer_now(h)
            spl.k_coef = np.where(ocean, 0.0, args.k * erodibility[exposed])
            diffusion.k_coef = args.kd * diffusivity[exposed]

        flow.update_routes(h)
        area = flow.accumulate(source)
        h = h - spl.erode(h, area, args.dt_yr)
        h = h - diffusion.erode(h, args.dt_yr)

        if args.talus_passes > 0:
            if model is not None:
                sample_t = eval_strata(h)
                critical = dip_slope_critical_tan(talus_tan[sample_t["layer"]], h, sample_t["normal"], dx)
            else:
                critical = np.full_like(h, math.tan(math.radians(UNIFORM_TALUS_DEG)))

            h = talus_relax(h, critical, ~ocean, dx, args.talus_passes)

        h = np.where(ocean, sea, np.maximum(h, LAND_FLOOR_M))

        if step % max(1, steps // 10) == 0:
            print(f"  step {step}/{steps}: max {h.max():.0f} m, mean land {h[~ocean].mean():.0f} m "
                  f"({time.perf_counter() - started:.1f} s)")

    h = np.where(ocean, seafloor, h)
    # the kept area: the margin is eroded with the patch, then cropped (e0_patch.py)
    np.save(os.path.join(args.out, "height_full_m.npy"), h.astype(np.float32))
    np.save(os.path.join(args.out, "uplifted_full_m.npy"), uplifted.astype(np.float32))
    np.save(os.path.join(args.out, "area_full_m2.npy"), area.astype(np.float32))
    np.save(os.path.join(args.out, "height_m.npy"), crop(h).astype(np.float32))
    np.save(os.path.join(args.out, "area_m2.npy"), crop(area).astype(np.float32))
    save_view(os.path.join(args.out, "1_eroded.png"), crop(h), crop(ocean), dx, area=crop(area))

    if model is not None:
        layer = layer_now(h)
        np.save(os.path.join(args.out, "layer.npy"), crop(layer).astype(np.int16))
        colours = np.array(strata.layer_table(model, "color").tolist())
        save_geology(os.path.join(args.out, "2_geology.png"), crop(h), crop(ocean), dx, colours[crop(layer)])

    json.dump({"patch": os.path.abspath(args.patch), "my": args.my, "dt_yr": args.dt_yr, "k": args.k, "kd": args.kd,
               "seed": args.seed, "strata": args.strata, "talus_passes": args.talus_passes, "m": M_EXPONENT, "n": N_EXPONENT, "mfd": MFD_EXPONENT,
               "seconds": time.perf_counter() - started}, open(os.path.join(args.out, "run.json"), "w"), indent=2)
    print(f"done in {time.perf_counter() - started:.1f} s -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
