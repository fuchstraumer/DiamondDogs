"""Unpacks an E0 .npz patch into uncompressed .npy files + patch_meta.json for PlanetErosionPatch."""

import argparse
import json
import os
import sys

import numpy as np


def build_l0_strata_json(data):
    """Builds a ddStrata JSON model from L0 fold_strike, fold_shortening, and rock_family."""
    ocean = np.asarray(data["ocean"]) > 0.5 if "ocean" in data else np.zeros(data["start_m"].shape, dtype=bool)
    land = ~ocean
    start_m = np.asarray(data["start_m"], dtype=np.float64)
    datum_m = float(np.percentile(start_m[land], 75)) if np.any(land) else 1200.0

    # Nematic mean fold strike axis
    axis = [0.8, 0.6]
    if "fold_strike" in data:
        st = np.asarray(data["fold_strike"], dtype=np.float64)[land]
        valid = np.isfinite(st)
        if np.any(valid):
            c2 = float(np.mean(np.cos(2.0 * st[valid])))
            s2 = float(np.mean(np.sin(2.0 * st[valid])))
            if c2 * c2 + s2 * s2 > 1e-6:
                ang = 0.5 * float(np.arctan2(s2, c2))
                axis = [round(float(np.cos(ang)), 4), round(float(np.sin(ang)), 4)]

    # Mean fold shortening -> fold wavelength and shortening factor
    shortening = 0.94
    wavelength_m = 18000.0
    if "fold_shortening" in data:
        fs = np.asarray(data["fold_shortening"], dtype=np.float64)[land]
        valid = np.isfinite(fs) & (fs > 0.05)
        if np.any(valid):
            med_fs = float(np.median(fs[valid]))
            # Higher L0 fold_shortening (> 1.0) -> tighter folds (lower shortening ratio toward 0.78)
            shortening = float(np.clip(1.0 - 0.12 * max(0.0, med_fs - 0.9), 0.78, 0.98))
            wavelength_m = float(np.clip(26000.0 / max(med_fs, 0.8), 10000.0, 28000.0))

    # Dominant rock family -> realistic layered stack using PlanetGenRockLayerErosionParameters defaults
    dom_family = 2
    if "rock_family" in data:
        rf = np.round(np.asarray(data["rock_family"], dtype=np.float64)[land]).astype(np.int32)
        if rf.size > 0:
            vals, counts = np.unique(rf, return_counts=True)
            dom_family = int(vals[np.argmax(counts)])

    if dom_family in (1, 5):  # mafic_volcanic / felsic_volcanic accreted terrane stack
        layers = [
            {"name": "basalt_flow_a", "thickness_m": 85.0, "erodibility": 0.30, "diffusivity": 0.15, "talus_deg": 58.0, "scree_deg": 37.0, "family": "mafic_volcanic", "color": [0.22, 0.21, 0.20]},
            {"name": "tuff_shale",    "thickness_m": 35.0, "erodibility": 2.40, "diffusivity": 1.80, "talus_deg": 28.0, "scree_deg": 30.0, "family": "shale_slate",    "color": [0.52, 0.36, 0.24]},
            {"name": "basalt_flow_b", "thickness_m": 110.0,"erodibility": 0.25, "diffusivity": 0.12, "talus_deg": 58.0, "scree_deg": 37.0, "family": "mafic_volcanic", "color": [0.16, 0.15, 0.16]},
            {"name": "volc_sandstone","thickness_m": 55.0, "erodibility": 1.10, "diffusivity": 0.80, "talus_deg": 42.0, "scree_deg": 34.0, "family": "sandstone",      "color": [0.58, 0.46, 0.32]},
        ]
        basement = {"name": "pluton_granite", "thickness_m": 0.0, "erodibility": 0.25, "diffusivity": 0.40, "talus_deg": 50.0, "scree_deg": 37.0, "family": "granitic", "color": [0.64, 0.56, 0.52]}
    elif dom_family in (2, 6):  # granitic / metamorphic cordillera with sedimentary cover
        layers = [
            {"name": "quartzite_sand", "thickness_m": 75.0, "erodibility": 0.65, "diffusivity": 0.50, "talus_deg": 46.0, "scree_deg": 35.0, "family": "sandstone",      "color": [0.62, 0.54, 0.42]},
            {"name": "shale_slate",    "thickness_m": 60.0, "erodibility": 2.50, "diffusivity": 1.80, "talus_deg": 28.0, "scree_deg": 30.0, "family": "shale_slate",    "color": [0.42, 0.40, 0.38]},
            {"name": "limestone_cap",  "thickness_m": 55.0, "erodibility": 0.80, "diffusivity": 0.60, "talus_deg": 48.0, "scree_deg": 36.0, "family": "carbonate",      "color": [0.72, 0.69, 0.62]},
            {"name": "metabasalt",     "thickness_m": 80.0, "erodibility": 0.32, "diffusivity": 0.20, "talus_deg": 56.0, "scree_deg": 37.0, "family": "mafic_volcanic", "color": [0.24, 0.23, 0.22]},
        ]
        basement = {"name": "craton_granite", "thickness_m": 0.0, "erodibility": 0.25, "diffusivity": 0.40, "talus_deg": 50.0, "scree_deg": 37.0, "family": "granitic", "color": [0.66, 0.58, 0.54]}
    else:  # folded clastic / carbonate forearc basin
        layers = [
            {"name": "sandstone_a", "thickness_m": 80.0, "erodibility": 0.90, "diffusivity": 0.70, "talus_deg": 44.0, "scree_deg": 34.0, "family": "sandstone",   "color": [0.64, 0.52, 0.36]},
            {"name": "shale_a",     "thickness_m": 65.0, "erodibility": 2.80, "diffusivity": 2.00, "talus_deg": 27.0, "scree_deg": 30.0, "family": "shale_slate", "color": [0.44, 0.42, 0.40]},
            {"name": "carbonate_a", "thickness_m": 55.0, "erodibility": 0.75, "diffusivity": 0.55, "talus_deg": 48.0, "scree_deg": 36.0, "family": "carbonate",   "color": [0.74, 0.70, 0.62]},
            {"name": "sandstone_b", "thickness_m": 70.0, "erodibility": 0.85, "diffusivity": 0.65, "talus_deg": 45.0, "scree_deg": 35.0, "family": "sandstone",   "color": [0.58, 0.46, 0.32]},
        ]
        basement = {"name": "metamorphic_base", "thickness_m": 0.0, "erodibility": 0.35, "diffusivity": 0.45, "talus_deg": 48.0, "scree_deg": 36.0, "family": "metamorphic", "color": [0.48, 0.46, 0.48]}

    return {
        "note": f"Auto-generated L0-driven ddStrata model (dominant rock_family={dom_family})",
        "fold_axis": axis,
        "dip": [0.008, -0.004],
        "datum_m": round(datum_m, 1),
        "shortening": round(shortening, 4),
        "wavelength_m": round(wavelength_m, 1),
        "sharpness": 0.15,
        "phase_rad": 0.0,
        "warp_amplitude_m": 1400.0,
        "warp_wavelength_m": 28000.0,
        "plunge_variation": 0.70,
        "plunge_wavelength_m": 36000.0,
        "fault_normal": [round(-axis[1], 4), round(axis[0], 4)],
        "fault_spacing_m": 16000.0,
        "fault_throw_m": 90.0,
        "seed": 42,
        "has_basement": True,
        "basement_depth_m": 1600.0,
        "layers": layers,
        "basement": basement,
    }


def sea_connected_ocean(ocean_mask):
    """Keeps only ocean cells connected to the patch's outer border; enclosed basins become land."""
    from collections import deque
    H, W = ocean_mask.shape
    src = ocean_mask > 0.5
    keep = np.zeros_like(src)
    q = deque()
    for x in range(W):
        if src[0, x]:
            keep[0, x] = True
            q.append((0, x))
        if src[H - 1, x] and not keep[H - 1, x]:
            keep[H - 1, x] = True
            q.append((H - 1, x))
    for y in range(1, H - 1):
        if src[y, 0] and not keep[y, 0]:
            keep[y, 0] = True
            q.append((y, 0))
        if src[y, W - 1] and not keep[y, W - 1]:
            keep[y, W - 1] = True
            q.append((y, W - 1))
    while q:
        y, x = q.popleft()
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            ny, nx = y + dy, x + dx
            if 0 <= ny < H and 0 <= nx < W and src[ny, nx] and not keep[ny, nx]:
                keep[ny, nx] = True
                q.append((ny, nx))
    removed = int(np.count_nonzero(src & ~keep))
    return keep.astype(np.float32), removed


def add_multiscale_k_heterogeneity(k_mult, dx_m, seed=42):
    """Adds 25-70 km warped rock-resistance heterogeneity to break smooth L0 domes into discrete peaks."""
    from scipy.ndimage import gaussian_filter
    H, W = k_mult.shape
    rng = np.random.default_rng(seed)
    acc = np.zeros((H, W), dtype=np.float32)
    for wl_km, amp in ((65.0, 0.55), (32.0, 0.35), (14.0, 0.22)):
        sigma_px = max(1.0, (wl_km * 1000.0) / (dx_m * 3.0))
        n = gaussian_filter(rng.standard_normal((H, W)).astype(np.float32), sigma=sigma_px)
        std = float(np.std(n)) + 1e-6
        acc += (n / std) * amp
    mult = np.exp(np.clip(acc * 0.55, -1.1, 1.1)).astype(np.float32)
    return np.clip(k_mult * mult, 0.08, 3.0).astype(np.float32)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--npz", required=True, help="Input E0 .npz patch")
    parser.add_argument("--out", required=True, help="Output directory for uncompressed .npy files")
    parser.add_argument("--emit-strata", action="store_true", help="Write L0-driven strata_model.json into --out")
    parser.add_argument("--keep-enclosed-ocean", action="store_true", help="Do not convert enclosed ocean ponds to land")
    parser.add_argument("--break-domes", action="store_true", help="Add 25-65 km K_mult heterogeneity to carve discrete peaks")
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    data = np.load(args.npz)
    dx_m = float(data["dx_m"]) if "dx_m" in data else 1000.0

    field_map = {
        "start_m": ("start_m.npy", 1.0),
        "U_m_per_yr": ("U_m_per_yr.npy", 1.0),
        "uplift_mm_yr": ("U_m_per_yr.npy", 1.0e-3),
        "K_mult": ("K_mult.npy", 1.0),
        "k_mult": ("K_mult.npy", 1.0),
        "ocean": ("ocean.npy", 1.0),
        "edge_inflow_m2": ("edge_inflow_m2.npy", 1.0),
        "inflow_m2": ("edge_inflow_m2.npy", 1.0),
        "precip": ("precip.npy", 1.0),
    }

    for key, (filename, scale) in field_map.items():
        if key in data:
            arr = np.asarray(data[key], dtype=np.float32) * np.float32(scale)
            if filename == "ocean.npy" and not args.keep_enclosed_ocean:
                arr, removed = sea_connected_ocean(arr)
                if removed > 0:
                    print(f"Converted {removed} enclosed below-sea cells from ocean -> inland basin")
            if filename == "K_mult.npy" and args.break_domes:
                arr = add_multiscale_k_heterogeneity(arr, dx_m)
                print(f"Applied multi-scale K_mult heterogeneity -> [{arr.min():.2f}, {arr.max():.2f}]")
            np.save(os.path.join(args.out, filename), arr)

    meta = {
        "dx_m": float(data["dx_m"]) if "dx_m" in data else 1000.0,
        "margin_px": int(data["margin_px"]) if "margin_px" in data else 0,
        "source_npz": os.path.abspath(args.npz),
        "origin_x_m": 0.0,
        "origin_y_m": 0.0,
    }
    with open(os.path.join(args.out, "patch_meta.json"), "w", encoding="utf-8") as handle:
        json.dump(meta, handle, indent=2)

    if args.emit_strata:
        strata_path = os.path.join(args.out, "strata_model.json")
        with open(strata_path, "w", encoding="utf-8") as handle:
            json.dump(build_l0_strata_json(data), handle, indent=2)
        print(f"Wrote L0-driven strata model -> {strata_path}")

    print(f"Unpacked {args.npz} -> {args.out} (shape={data['start_m'].shape}, dx_m={meta['dx_m']:.2f})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
