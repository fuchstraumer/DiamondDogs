"""The stratigraphy function s(p) in numpy: the twin of geo::EvaluateStrata (planet_geo) and ddStrata.slang.

The maths is in modules/PlanetGeo/README.md, "Stratigraphy". strata_check.py compares this file with the C++
reference on the samples that StrataGpuTest dumps. Change all three together.

A model file (JSON) holds the geometry and the layer stack:

  {"fold_axis": [1, 0], "dip": [0, 0], "datum_m": 0, "shortening": 0.8, "wavelength_m": 3000, "sharpness": 0,
   "phase_rad": 0, "warp_amplitude_m": 0, "warp_wavelength_m": 0, "plunge_variation": 0, "plunge_wavelength_m": 0,
   "fault_normal": [1, 0], "fault_spacing_m": 0, "fault_throw_m": 0, "seed": 1,
   "has_basement": false, "basement_depth_m": 0,
   "layers": [{"name": "basalt", "thickness_m": 40, "erodibility": 0.4, "talus_deg": 40, "family": "mafic_volcanic",
               "color": [0.18, 0.16, 0.15]}, ...],
   "basement": {...one layer...}}
"""

import json
import math
from dataclasses import dataclass

import numpy as np

FAMILIES = [
    "mafic_volcanic",
    "felsic_volcanic",
    "granitic",
    "sandstone",
    "shale_slate",
    "limestone",
    "metamorphic",
    "impact_breccia",
    "regolith",
    "ice_rich",
]
DEFAULT_SCREE_DEG = 35.0

MIN_SHORTENING = 0.05
FAULT_HASH_SCALE = 1.0 / 16777216.0
WARP_X_SALT = 0x9E3779B9
WARP_Y_SALT = 0x3C6EF372
PLUNGE_SALT = 0xDAA66D2B
FAULT_SALT = 0x78DDE6E4
RSQRT2 = 0.70710678118654752
GRADIENTS = np.array([[1.0, 0.0], [-1.0, 0.0], [0.0, 1.0], [0.0, -1.0],
                      [RSQRT2, RSQRT2], [-RSQRT2, RSQRT2], [RSQRT2, -RSQRT2], [-RSQRT2, -RSQRT2]])


@dataclass
class Layer:
    name: str
    thickness_m: float
    erodibility: float
    diffusivity: float
    talus_deg: float
    scree_deg: float
    family: str
    color: list


@dataclass
class Model:
    fold_axis: tuple
    dip: tuple
    datum_m: float
    shortening: float
    wavelength_m: float
    sharpness: float
    phase_rad: float
    warp_amplitude_m: float
    warp_wavelength_m: float
    plunge_variation: float
    plunge_wavelength_m: float
    fault_normal: tuple
    fault_spacing_m: float
    fault_throw_m: float
    seed: int
    has_basement: bool
    basement_depth_m: float
    layers: list
    basement: Layer


def _layer_from(record):
    return Layer(name=record["name"], thickness_m=float(record["thickness_m"]), erodibility=float(record["erodibility"]),
                 diffusivity=float(record["diffusivity"]),
                 talus_deg=float(record["talus_deg"]),
                 scree_deg=float(record.get("scree_deg", DEFAULT_SCREE_DEG)),
                 family=record["family"], color=list(record["color"]))


def model_from_dict(record):
    """Reads a model record; a record with only "thickness_m" (the StrataGpuTest dump) gets unnamed layers."""
    if "layers" in record:
        layers = [_layer_from(layer) for layer in record["layers"]]
    else:
        layers = [Layer(f"layer{i}", float(t), 1.0, 1.0, 35.0, DEFAULT_SCREE_DEG, "sandstone", [0.5, 0.5, 0.5])
                  for i, t in enumerate(record["thickness_m"])]

    basement = (_layer_from(record["basement"]) if "basement" in record
                else Layer("basement", 0.0, 1.0, 1.0, 35.0, DEFAULT_SCREE_DEG, "granitic", [0.5, 0.5, 0.5]))
    return Model(fold_axis=tuple(record["fold_axis"]), dip=tuple(record["dip"]), datum_m=float(record["datum_m"]),
                 shortening=float(record["shortening"]), wavelength_m=float(record["wavelength_m"]),
                 sharpness=float(record["sharpness"]), phase_rad=float(record["phase_rad"]),
                 warp_amplitude_m=float(record["warp_amplitude_m"]), warp_wavelength_m=float(record["warp_wavelength_m"]),
                 plunge_variation=float(record["plunge_variation"]), plunge_wavelength_m=float(record["plunge_wavelength_m"]),
                 fault_normal=tuple(record["fault_normal"]), fault_spacing_m=float(record["fault_spacing_m"]),
                 fault_throw_m=float(record["fault_throw_m"]), seed=int(record["seed"]),
                 has_basement=bool(record["has_basement"]), basement_depth_m=float(record["basement_depth_m"]),
                 layers=layers, basement=basement)


def load_model(path):
    with open(path, "r", encoding="utf-8") as handle:
        return model_from_dict(json.load(handle))


def hash32(value):
    """lowbias32 (Chris Wellons) on uint32 arrays."""
    value = np.asarray(value, dtype=np.uint32).copy()
    value ^= value >> np.uint32(16)
    value *= np.uint32(0x7FEB352D)
    value ^= value >> np.uint32(15)
    value *= np.uint32(0x846CA68B)
    value ^= value >> np.uint32(16)
    return value


def _to_uint32(cells):
    return (np.asarray(cells, dtype=np.int64) & 0xFFFFFFFF).astype(np.uint32)


def _hash_cell(x, y, seed):
    hash_y = hash32(_to_uint32(y) ^ hash32(np.uint32(seed)))
    return hash32(_to_uint32(x) ^ hash_y)


def _channel_seed(seed, salt):
    return int(hash32(np.uint32((seed + salt) & 0xFFFFFFFF)))


def _fade(t):
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def _fade_derivative(t):
    return 30.0 * t * t * (t - 1.0) * (t - 1.0)


def noise_gradient(x, y, seed):
    """Gradient noise in [-1, 1], zero at integer points, and its derivatives: (value, d/dx, d/dy)."""
    x = np.asarray(x, dtype=np.float64)
    y = np.asarray(y, dtype=np.float64)
    cell_x = np.floor(x)
    cell_y = np.floor(y)
    ix = cell_x.astype(np.int64)
    iy = cell_y.astype(np.int64)
    fx = x - cell_x
    fy = y - cell_y

    def gradient(cx, cy):
        return GRADIENTS[(_hash_cell(cx, cy, seed) & np.uint32(7)).astype(np.int64)]

    g00 = gradient(ix, iy)
    g10 = gradient(ix + 1, iy)
    g01 = gradient(ix, iy + 1)
    g11 = gradient(ix + 1, iy + 1)
    n00 = g00[..., 0] * fx + g00[..., 1] * fy
    n10 = g10[..., 0] * (fx - 1.0) + g10[..., 1] * fy
    n01 = g01[..., 0] * fx + g01[..., 1] * (fy - 1.0)
    n11 = g11[..., 0] * (fx - 1.0) + g11[..., 1] * (fy - 1.0)

    sx = _fade(fx)
    sy = _fade(fy)
    bottom = n00 + sx * (n10 - n00)
    top = n01 + sx * (n11 - n01)

    dsx = _fade_derivative(fx)
    dsy = _fade_derivative(fy)
    bottom_x = g00[..., 0] + sx * (g10[..., 0] - g00[..., 0]) + dsx * (n10 - n00)
    bottom_y = g00[..., 1] + sx * (g10[..., 1] - g00[..., 1])
    top_x = g01[..., 0] + sx * (g11[..., 0] - g01[..., 0]) + dsx * (n11 - n01)
    top_y = g01[..., 1] + sx * (g11[..., 1] - g01[..., 1])

    root2 = math.sqrt(2.0)
    value = root2 * (bottom + sy * (top - bottom))
    d_x = root2 * (bottom_x + sy * (top_x - bottom_x))
    d_y = root2 * (bottom_y + sy * (top_y - bottom_y) + dsy * (top - bottom))
    return value, d_x, d_y


def noise(x, y, seed):
    """Gradient noise in [-1, 1], zero at integer points."""
    return noise_gradient(x, y, seed)[0]


def datum(model, ux, uy):
    """The folded, tilted and faulted datum: elevation (m), distance to the nearest fault plane (m), and the slope
    (d elevation / du.x, d elevation / du.y)."""
    ux = np.asarray(ux, dtype=np.float64)
    uy = np.asarray(uy, dtype=np.float64)
    wx = ux
    wy = uy
    # the warp's Jacobian: j_rc = d warped[r] / du[c]
    j_xx = np.ones_like(ux)
    j_xy = np.zeros_like(ux)
    j_yx = np.zeros_like(ux)
    j_yy = np.ones_like(ux)

    if model.warp_amplitude_m > 0.0 and model.warp_wavelength_m > 0.0:
        px = ux / model.warp_wavelength_m
        py = uy / model.warp_wavelength_m
        nx, nx_x, nx_y = noise_gradient(px, py, _channel_seed(model.seed, WARP_X_SALT))
        ny, ny_x, ny_y = noise_gradient(px, py, _channel_seed(model.seed, WARP_Y_SALT))
        scale = model.warp_amplitude_m / model.warp_wavelength_m
        wx = ux + model.warp_amplitude_m * nx
        wy = uy + model.warp_amplitude_m * ny
        j_xx = 1.0 + scale * nx_x
        j_xy = scale * nx_y
        j_yx = scale * ny_x
        j_yy = 1.0 + scale * ny_y

    axis_x, axis_y = model.fold_axis
    across = wy * axis_x - wx * axis_y
    wave_number = 2.0 * math.pi / model.wavelength_m
    limb_dip = math.acos(min(max(model.shortening, MIN_SHORTENING), 1.0))
    slope_per_amplitude = wave_number * ((1.0 - model.sharpness) + model.sharpness * 2.0 / math.pi)
    base_amplitude = math.tan(limb_dip) / slope_per_amplitude
    amplitude = np.full_like(ux, base_amplitude)
    amplitude_x = np.zeros_like(ux)
    amplitude_y = np.zeros_like(ux)

    if model.plunge_variation > 0.0 and model.plunge_wavelength_m > 0.0:
        plunge, plunge_x, plunge_y = noise_gradient(wx / model.plunge_wavelength_m, wy / model.plunge_wavelength_m,
                                                    _channel_seed(model.seed, PLUNGE_SALT))
        amplitude = base_amplitude * (1.0 - model.plunge_variation * (0.5 - 0.5 * plunge))
        scale = base_amplitude * model.plunge_variation * 0.5 / model.plunge_wavelength_m
        amplitude_x = scale * plunge_x
        amplitude_y = scale * plunge_y

    angle = wave_number * across + model.phase_rad
    sine = np.sin(angle)
    cosine = np.cos(angle)
    chevron = (2.0 / math.pi) * np.arcsin(sine)
    wave = (1.0 - model.sharpness) * sine + model.sharpness * chevron
    fold = amplitude * wave

    # a chevron hinge has no slope, so it takes 0 there
    chevron_slope = np.sign(cosine) * (2.0 / math.pi)
    wave_slope = wave_number * ((1.0 - model.sharpness) * cosine + model.sharpness * chevron_slope)
    fold_wx = amplitude * wave_slope * -axis_y + wave * amplitude_x
    fold_wy = amplitude * wave_slope * axis_x + wave * amplitude_y
    slope_x = model.dip[0] + fold_wx * j_xx + fold_wy * j_yx
    slope_y = model.dip[1] + fold_wx * j_xy + fold_wy * j_yy

    throw = np.zeros_like(ux)
    fault_distance = np.full_like(ux, np.inf)

    if model.fault_spacing_m > 0.0:
        blocks = (wx * model.fault_normal[0] + wy * model.fault_normal[1]) / model.fault_spacing_m
        block = np.floor(blocks)
        hashed = _hash_cell(block.astype(np.int64), np.zeros_like(block, dtype=np.int64), _channel_seed(model.seed, FAULT_SALT))
        unit = (hashed >> np.uint32(8)).astype(np.float64) * FAULT_HASH_SCALE
        throw = model.fault_throw_m * (2.0 * unit - 1.0)
        within = blocks - block
        fault_distance = np.minimum(within, 1.0 - within) * model.fault_spacing_m

    elevation = model.datum_m + model.dip[0] * ux + model.dip[1] * uy + fold + throw
    return elevation, fault_distance, slope_x, slope_y

def evaluate(model, ux, uy, z):
    """s(p): returns datum_m, depth_m, layer (int; len(layers) is the basement), contact_m, fault_m, and normal
    (N x 3: the unit bedding normal, up; x and y along u, z up)."""
    elevation, fault_distance, slope_x, slope_y = datum(model, ux, uy)
    length = np.sqrt(slope_x * slope_x + slope_y * slope_y + 1.0)
    normal = np.stack([-slope_x / length, -slope_y / length, 1.0 / length], axis=-1)
    depth = elevation - np.asarray(z, dtype=np.float64)
    thickness = np.array([layer.thickness_m for layer in model.layers])
    bottoms = np.cumsum(thickness)
    tops = bottoms - thickness
    period = bottoms[-1]
    in_period = depth - period * np.floor(depth / period)

    layer = np.searchsorted(bottoms, in_period, side="right")
    layer = np.minimum(layer, len(model.layers) - 1)
    contact = np.minimum(in_period - tops[layer], bottoms[layer] - in_period)

    if model.has_basement:
        below = depth >= model.basement_depth_m
        contact = np.where(below, depth - model.basement_depth_m, np.minimum(contact, model.basement_depth_m - depth))
        layer = np.where(below, len(model.layers), layer)

    return {"datum_m": elevation, "depth_m": depth, "layer": layer, "contact_m": contact, "fault_m": fault_distance,
            "normal": normal}


def layer_table(model, key):
    """One value per layer index (the basement last), for a lookup such as table[result["layer"]]."""
    return np.array([getattr(layer, key) for layer in model.layers] + [getattr(model.basement, key)])


def effective_talus_deg(model):
    """Effective cliff angle (degrees) for a layered stack whose beds are thinner than a cell:
    tan(theta_eff) = sum(t_i) / sum(t_i / tan(theta_i))."""
    total_t = sum(layer.thickness_m for layer in model.layers)
    total_run = sum(layer.thickness_m / max(math.tan(math.radians(layer.talus_deg)), 1e-6) for layer in model.layers)

    if total_t <= 0.0 or total_run <= 0.0:
        return 35.0

    return math.degrees(math.atan(total_t / total_run))
