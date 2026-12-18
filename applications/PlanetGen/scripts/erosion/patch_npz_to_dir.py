"""Unpacks an E0 .npz patch into uncompressed .npy files + patch_meta.json for PlanetErosionPatch."""

import argparse
import json
import os
import sys

import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--npz", required=True, help="Input E0 .npz patch")
    parser.add_argument("--out", required=True, help="Output directory for uncompressed .npy files")
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    data = np.load(args.npz)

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

    print(f"Unpacked {args.npz} -> {args.out} (shape={data['start_m'].shape}, dx_m={meta['dx_m']:.2f})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
