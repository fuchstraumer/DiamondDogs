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
    p10_m = float(np.percentile(start_m[land], 10)) if np.any(land) else 0.0
    # Ensure the folded cover stack spans the eroded elevation range so basement only surfaces in deep exhumed cores.
    basement_depth_m = max(datum_m - p10_m + 1500.0, 5000.0)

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
            {"name": "basalt_flow_a", "thickness_m": 85.0, "erodibility": 0.65, "diffusivity": 0.60, "talus_deg": 46.0, "scree_deg": 35.0, "family": "mafic_volcanic", "color": [0.22, 0.21, 0.20]},
            {"name": "tuff_shale",    "thickness_m": 45.0, "erodibility": 1.90, "diffusivity": 1.70, "talus_deg": 30.0, "scree_deg": 30.0, "family": "shale_slate",    "color": [0.52, 0.36, 0.24]},
            {"name": "basalt_flow_b", "thickness_m": 95.0, "erodibility": 0.60, "diffusivity": 0.55, "talus_deg": 46.0, "scree_deg": 35.0, "family": "mafic_volcanic", "color": [0.16, 0.15, 0.16]},
            {"name": "volc_sandstone","thickness_m": 60.0, "erodibility": 1.25, "diffusivity": 1.20, "talus_deg": 40.0, "scree_deg": 34.0, "family": "sandstone",      "color": [0.58, 0.46, 0.32]},
        ]
        basement = {"name": "pluton_granite", "thickness_m": 0.0, "erodibility": 0.65, "diffusivity": 0.75, "talus_deg": 45.0, "scree_deg": 35.0, "family": "granitic", "color": [0.64, 0.56, 0.52]}
    elif dom_family in (2, 6):  # granitic / metamorphic cordillera with sedimentary cover
        layers = [
            {"name": "quartzite_sand", "thickness_m": 75.0, "erodibility": 0.80, "diffusivity": 0.75, "talus_deg": 44.0, "scree_deg": 34.0, "family": "sandstone",      "color": [0.62, 0.54, 0.42]},
            {"name": "shale_slate",    "thickness_m": 65.0, "erodibility": 1.85, "diffusivity": 1.70, "talus_deg": 30.0, "scree_deg": 30.0, "family": "shale_slate",    "color": [0.42, 0.40, 0.38]},
            {"name": "limestone_cap",  "thickness_m": 55.0, "erodibility": 0.90, "diffusivity": 0.85, "talus_deg": 45.0, "scree_deg": 35.0, "family": "carbonate",      "color": [0.72, 0.69, 0.62]},
            {"name": "metabasalt",     "thickness_m": 75.0, "erodibility": 0.62, "diffusivity": 0.58, "talus_deg": 46.0, "scree_deg": 35.0, "family": "mafic_volcanic", "color": [0.24, 0.23, 0.22]},
        ]
        basement = {"name": "craton_granite", "thickness_m": 0.0, "erodibility": 0.65, "diffusivity": 0.75, "talus_deg": 45.0, "scree_deg": 35.0, "family": "granitic", "color": [0.66, 0.58, 0.54]}
    else:  # folded clastic / carbonate forearc basin
        layers = [
            {"name": "sandstone_a", "thickness_m": 80.0, "erodibility": 0.85, "diffusivity": 0.85, "talus_deg": 43.0, "scree_deg": 34.0, "family": "sandstone",   "color": [0.64, 0.52, 0.36]},
            {"name": "shale_a",     "thickness_m": 70.0, "erodibility": 1.90, "diffusivity": 1.75, "talus_deg": 29.0, "scree_deg": 30.0, "family": "shale_slate", "color": [0.44, 0.42, 0.40]},
            {"name": "carbonate_a", "thickness_m": 60.0, "erodibility": 0.70, "diffusivity": 0.65, "talus_deg": 45.0, "scree_deg": 35.0, "family": "carbonate",   "color": [0.74, 0.70, 0.62]},
            {"name": "sandstone_b", "thickness_m": 70.0, "erodibility": 0.90, "diffusivity": 0.85, "talus_deg": 42.0, "scree_deg": 34.0, "family": "sandstone",   "color": [0.58, 0.46, 0.32]},
        ]
        basement = {"name": "metamorphic_base", "thickness_m": 0.0, "erodibility": 0.65, "diffusivity": 0.75, "talus_deg": 44.0, "scree_deg": 35.0, "family": "metamorphic", "color": [0.48, 0.46, 0.48]}

    # Normalize thickness-weighted geometric mean erodibility and diffusivity to 1.0 so strata add contrast without biasing BaseK.
    total_thick = sum(layer["thickness_m"] for layer in layers)
    if total_thick > 0.0:
        geo_k = float(np.exp(sum((layer["thickness_m"] / total_thick) * np.log(max(layer["erodibility"], 1e-4)) for layer in layers)))
        geo_d = float(np.exp(sum((layer["thickness_m"] / total_thick) * np.log(max(layer["diffusivity"], 1e-4)) for layer in layers)))
        for layer in layers:
            layer["erodibility"] = round(float(np.clip(layer["erodibility"] / geo_k, 0.45, 2.2)), 3)
            layer["diffusivity"] = round(float(np.clip(layer["diffusivity"] / geo_d, 0.45, 2.2)), 3)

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
        "basement_depth_m": round(basement_depth_m, 1),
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


def project_climate_to_patch(run_dir, frame_idx, data, out_dir):
    """Runs climate_visdev on (run_dir, frame_idx) and projects precip + local prevailing wind onto the patch."""
    from pathlib import Path
    continuum_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "continuum"))
    if continuum_dir not in sys.path:
        sys.path.insert(0, continuum_dir)
    import climate_visdev as cv

    entry, _idx, T, volc, trait, _damage = cv.load_raw_frame(Path(run_dir), frame_idx)
    order = cv.healpix_order_from_count(len(T))
    clim_order = min(order, 6)

    # Prefer unified elevation_frames.f32 when present, otherwise fall back to T
    elev_path = Path(run_dir) / entry.get("elevation_file", "elevation_frames.f32")
    if elev_path.exists():
        n_cells = len(T)
        h_hi = np.fromfile(elev_path, dtype=np.float32, count=n_cells, offset=frame_idx * n_cells * 4).astype(np.float64)
        sea_km = float(entry.get("sea_level_km", 0.0))
        h_hi = h_hi - sea_km
    else:
        dirs_hi = cv.healpix_pix2vec(order)
        nbrs_hi, _, _, _ = cv.build_tangent_neighbors(dirs_hi, order)
        _, h_hi, _ = cv.compute_bathymetry_and_sealevel(
            T, volc, trait, dirs_hi, nbrs_hi, float(entry.get("sea_level_km", -0.5)), None, 12.0, 4.2
        )

    dirs_c = cv.healpix_pix2vec(clim_order)
    nbrs_c, b1_c, b2_c, dx_c = cv.build_tangent_neighbors(dirs_c, clim_order)
    h_c = cv.coarsen_nested(h_hi, order, clim_order) if clim_order != order else h_hi
    insol_c, t_sim_c = cv.compute_temperature(dirs_c, h_c, nbrs_c, 23.5, 13.5, 0.0)
    wind_v_c, _wind_spd_c = cv.compute_wind_field(dirs_c, insol_c, h_c, nbrs_c, b1_c, b2_c, dx_c, 3, 0.0)
    precip_c = cv.compute_precipitation(dirs_c, h_c, t_sim_c, wind_v_c, clim_order)

    # Build gnomonic patch unit directions matching e0_patch.py (center_lat, center_lon, dx_m)
    H, W = data["start_m"].shape
    dx_m = float(data["dx_m"]) if "dx_m" in data else 1000.0
    lat_c = float(data["center_lat_deg"]) if "center_lat_deg" in data else 0.0
    lon_c = float(data["center_lon_deg"]) if "center_lon_deg" in data else 0.0
    lat_r, lon_r = np.radians(lat_c), np.radians(lon_c)
    center = np.array([np.cos(lat_r) * np.cos(lon_r), np.cos(lat_r) * np.sin(lon_r), np.sin(lat_r)], dtype=np.float64)
    east = np.array([-np.sin(lon_r), np.cos(lon_r), 0.0], dtype=np.float64)
    north = np.cross(center, east)
    north /= np.linalg.norm(north)

    # Image +x is east, +y is south (-north)
    xs = ((np.arange(W, dtype=np.float64) - 0.5 * (W - 1)) * dx_m) / 6371000.0
    ys = ((np.arange(H, dtype=np.float64) - 0.5 * (H - 1)) * dx_m) / 6371000.0
    gx, gy = np.meshgrid(xs, ys)
    pts = center[None, None, :] + gx[..., None] * east[None, None, :] - gy[..., None] * north[None, None, :]
    pts /= np.linalg.norm(pts, axis=-1, keepdims=True)

    pix = cv.healpix_vec2pix(pts.reshape(-1, 3), clim_order)
    precip_patch = precip_c[pix].reshape(H, W).astype(np.float32)

    # Smooth order-6 precip onto the 1 km patch and normalize mean land precip near 1.0
    from scipy.ndimage import gaussian_filter
    precip_patch = gaussian_filter(precip_patch, sigma=max(2.0, 45000.0 / dx_m))
    ocean = np.asarray(data["ocean"]) > 0.5 if "ocean" in data else np.zeros((H, W), dtype=bool)
    land_mean = float(np.mean(precip_patch[~ocean])) if np.any(~ocean) else float(np.mean(precip_patch))
    if land_mean > 1e-4:
        precip_patch = np.clip(precip_patch / land_mean, 0.0, 3.0).astype(np.float32)
    np.save(os.path.join(out_dir, "precip.npy"), precip_patch)

    # Patch-mean sea-level equivalent temperature (t_sim_c + 6.5 C/km lapse rate) for dynamic ELA
    t_sea_c = t_sim_c + 6.5 * np.maximum(h_c, 0.0)
    sea_level_temp_c = float(np.mean(t_sea_c[pix]))

    # Patch-mean prevailing wind vector projected onto (+east, +south) image axes
    w_mean = np.mean(wind_v_c[pix], axis=0)
    wx = float(np.dot(w_mean, east))
    wy = float(np.dot(w_mean, -north))
    w_norm = float(np.hypot(wx, wy))
    if w_norm > 1e-6:
        wx /= w_norm
        wy /= w_norm
    print(f"Climate projected (f={frame_idx}): precip=[{precip_patch.min():.2f}, {precip_patch.max():.2f}], wind=({wx:+.3f}, {wy:+.3f}), T_sea={sea_level_temp_c:.1f} C")
    return wx, wy, sea_level_temp_c


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--npz", required=True, help="Input E0 .npz patch")
    parser.add_argument("--out", required=True, help="Output directory for uncompressed .npy files")
    parser.add_argument("--emit-strata", action="store_true", help="Write L0-driven strata_model.json into --out")
    parser.add_argument("--keep-enclosed-ocean", action="store_true", help="Do not convert enclosed ocean ponds to land")
    parser.add_argument("--break-domes", action="store_true", help="Add 25-65 km K_mult heterogeneity to carve discrete peaks")
    parser.add_argument("--climate-run", default=None, help="Continuum run dir for climate_visdev precip + prevailing wind")
    parser.add_argument("--climate-frame", type=int, default=None, help="Raw frame index for --climate-run")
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
        "fold_strike_east": ("fold_strike_east.npy", 1.0),
        "fold_strike_north": ("fold_strike_north.npy", 1.0),
        "band_strength": ("band_strength.npy", 1.0),
        "fold_wavelength_km": ("fold_wavelength_km.npy", 1.0),
        "edot_per_my": ("edot_per_my.npy", 1.0),
        "exhumation_km": ("exhumation_km.npy", 1.0),
        "basin_fill_km": ("basin_fill_km.npy", 1.0),
        "volc_km": ("volc_km.npy", 1.0),
        "volc_growth_km_my": ("volc_growth_km_my.npy", 1.0),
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

    # Derive band_strength and fold_wavelength_km directly from raw e0_patch fields when l1_amplify was not run
    if "band_strength" not in data and "fold_shortening" in data:
        shortening = np.asarray(data["fold_shortening"], dtype=np.float64)
        coherence = np.asarray(data["fold_coherence"], dtype=np.float64) if "fold_coherence" in data else np.ones_like(shortening)
        dip_rad = np.arccos(np.clip(shortening, 0.05, 1.0))
        t0 = np.clip((dip_rad - 0.15) / (1.15 - 0.15), 0.0, 1.0)
        t1 = np.clip((coherence - 0.05) / (0.25 - 0.05), 0.0, 1.0)
        fold_strength = (t0 * t0 * (3.0 - 2.0 * t0)) * (t1 * t1 * (3.0 - 2.0 * t1))
        susc_map = {
            "mafic_volcanic": 0.20, "felsic_volcanic": 0.45, "granitic": 0.30,
            "sandstone": 1.00, "shale_slate": 1.00, "limestone": 0.90, "metamorphic": 0.85,
            "impact_breccia": 0.15, "regolith": 0.10, "ice_rich": 0.05,
        }
        wl_map = {
            "sandstone": 10.0, "shale_slate": 10.0, "limestone": 10.0,
            "metamorphic": 20.0, "felsic_volcanic": 20.0, "granitic": 35.0, "mafic_volcanic": 35.0,
        }
        if "rock_family" in data and "rock_families" in data:
            fams = json.loads(str(data["rock_families"]))
            rf = np.asarray(data["rock_family"], dtype=np.float64)
            rf_sum = np.maximum(rf.sum(axis=-1), 1e-12)
            susc_vec = np.array([susc_map.get(f, 0.5) for f in fams], dtype=np.float64)
            wl_vec = np.array([wl_map.get(f, 20.0) for f in fams], dtype=np.float64)
            susc = np.clip((rf @ susc_vec) / rf_sum, 0.05, 1.0)
            wl_km = (rf @ wl_vec) / rf_sum
        else:
            susc = np.ones_like(shortening)
            wl_km = np.full_like(shortening, 20.0)
        np.save(os.path.join(args.out, "band_strength.npy"), (fold_strength * susc).astype(np.float32))
        if "fold_wavelength_km" not in data:
            np.save(os.path.join(args.out, "fold_wavelength_km.npy"), wl_km.astype(np.float32))

    wind_x, wind_y, sea_level_temp_c = 0.0, 0.0, 15.0
    if args.climate_run is not None:
        wind_x, wind_y, sea_level_temp_c = project_climate_to_patch(args.climate_run, args.climate_frame, data, args.out)

    meta = {
        "dx_m": dx_m,
        "margin_px": int(data["margin_px"]) if "margin_px" in data else 0,
        "source_npz": os.path.abspath(args.npz),
        "origin_x_m": 0.0,
        "origin_y_m": 0.0,
        "wind_x": round(wind_x, 5),
        "wind_y": round(wind_y, 5),
        "sea_level_temp_c": round(sea_level_temp_c, 2),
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
