"""Option A cascade calibration: fit the effective stream power K and hillslope D of a coarse grid from a fine run.

A fine block-uplift patch (the truth) runs to steady state at the finest cascade dx with the physical inputs. Each
coarse dx then runs the same patch with K scaled by s and diffusivity D, over a grid of (s, D). The fit is the K scale
at which the mean of the coarse heights equals the mean of the truth's block means (zero bias, interpolated in log s),
at the fine D. The rms against the block means is reported but not fitted: about 165 m of it is cell texture. One class per call:
one rock K, one uplift rate. All levels share one K since 2026-12-22, so
the result is not used now (erosion HISTORY.md, E-FLUV-01).

Usage: py -3.13 calibrate_coarse.py --out <dir> [--uplift 1e-3] [--base-k 6e-6] [--fine-diffusivity 0.002]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import synthetic_patches as sp  # noqa: E402
from test_erosion_passes import run_patch  # noqa: E402

DOMAIN_M = 80000.0
FINE_DX_M = 156.25
COARSE_DX_M = (1250.0, 625.0, 312.5)
K_SCALES = (0.25, 0.35, 0.5, 0.7, 1.0, 1.4)
COARSE_DIFFUSIVITIES = (0.002, 0.03, 0.3, 3.0)
DURATION_YR = 10.0e6
LAYERS = "uplift,fluvial,diffuse,talus"


def make_patch(out_dir: Path, dx_m: float, uplift_rate: float, seed: int) -> Path:
    n = int(round(DOMAIN_M / dx_m))
    start_m, uplift, k_mult, precip = sp.block_uplift(n, n, base_m=10.0, uplift_rate=uplift_rate, border_px=1)
    rng = np.random.default_rng(seed)
    noise = rng.uniform(0.0, 2.0, size=(n, n)).astype(np.float32)
    noise[0, :] = noise[-1, :] = noise[:, 0] = noise[:, -1] = 0.0
    return sp.write_patch(out_dir, (start_m + noise).astype(np.float32), dx_m=dx_m, uplift_m_yr=uplift, k_mult=k_mult,
                          precip=precip)


def run_level(patch_dir: Path, out_dir: Path, dx_m: float, k: float, diffusivity: float) -> np.ndarray:
    dt_yr = 15000.0 if dx_m >= 1000.0 else (10000.0 if dx_m >= 500.0 else 5000.0)
    steps = int(round(DURATION_YR / dt_yr))
    run_patch("calibrate", [f"--layers={LAYERS}", f"--base-k={k}", f"--diffusivity={diffusivity}", f"--steps={steps}",
                            f"--dt-yr={dt_yr}", "--perturb-m=0", "--channel-head-km2=1", "--channel-head-c-m2=4500"],
              patch_dir, out_dir)
    return np.load(out_dir / "height_m.npy").astype(np.float64)


def block_mean(h: np.ndarray, factor: int) -> np.ndarray:
    n = h.shape[0] // factor
    return h[: n * factor, : n * factor].reshape(n, factor, n, factor).mean(axis=(1, 3))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--uplift", type=float, default=1.0e-3)
    parser.add_argument("--base-k", type=float, default=6.0e-6)
    parser.add_argument("--fine-diffusivity", type=float, default=0.002)
    args = parser.parse_args()

    truth_dir = args.out / "truth"
    truth = run_level(make_patch(truth_dir / "patch", FINE_DX_M, args.uplift, 1), truth_dir / "out", FINE_DX_M,
                      args.base_k, args.fine_diffusivity)
    result = {"uplift_m_yr": args.uplift, "base_k": args.base_k, "fine_dx_m": FINE_DX_M,
              "fine_diffusivity": args.fine_diffusivity, "truth_mean_m": float(truth.mean()), "levels": []}
    print(f"truth {FINE_DX_M} m: mean {truth.mean():.0f} m, max {truth.max():.0f} m")

    for dx in COARSE_DX_M:
        factor = int(round(dx / FINE_DX_M))
        target = block_mean(truth, factor)
        inner = np.s_[2:-2, 2:-2]
        patch_dir = make_patch(args.out / f"dx{int(dx)}" / "patch", dx, args.uplift, 2)
        rows = []

        for s in K_SCALES:
            for d in COARSE_DIFFUSIVITIES:
                h = run_level(patch_dir, args.out / f"dx{int(dx)}" / f"s{s}_d{d}", dx, args.base_k * s, d)
                diff = h[inner] - target[inner]
                rows.append({"k_scale": s, "diffusivity": d, "bias_m": float(diff.mean()),
                             "rms_m": float(np.sqrt(np.mean(diff * diff)))})
                print(f"dx {dx:7.1f}  s {s:4.2f}  D {d:6.3f}  bias {rows[-1]['bias_m']:+7.0f} m  rms {rows[-1]['rms_m']:6.0f} m")

        at_fine_d = sorted((r for r in rows if r["diffusivity"] == COARSE_DIFFUSIVITIES[0]), key=lambda r: r["k_scale"])
        k_scale = None

        for lo, hi in zip(at_fine_d, at_fine_d[1:]):
            if lo["bias_m"] >= 0.0 >= hi["bias_m"]:
                t = lo["bias_m"] / (lo["bias_m"] - hi["bias_m"])
                k_scale = float(np.exp(np.log(lo["k_scale"]) + t * (np.log(hi["k_scale"]) - np.log(lo["k_scale"]))))

        spread = [r["bias_m"] for r in rows if r["k_scale"] == 1.0]
        print(f"dx {dx}: zero-bias K scale {k_scale}, bias spread over D at s=1: {min(spread):+.0f}..{max(spread):+.0f} m")
        result["levels"].append({"dx_m": dx, "k_scale": k_scale, "grid": rows})

    (args.out / "calibration.json").write_text(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
