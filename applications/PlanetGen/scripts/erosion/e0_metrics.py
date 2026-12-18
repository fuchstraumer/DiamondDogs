"""E0 erosion metrics: compare eroded patches by statistics, not by pixels (docs/planetgen-gpu-erosion-plan.md, section 7).

Reads one or more result folders of e0_reference.py (or of the GPU erosion later, in the same layout: height_m.npy,
area_m2.npy, run.json with the patch path) and prints and plots four measures for each:

- Hypsometry: the fraction of land above each relative height. Shows how much of the land is high plateau against
  low valley.
- Slope against drainage area: real river networks follow S = k_s A^-theta (Flint's law) with theta about 0.4 to
  0.6. With m = 0.5 and n = 1 the steady state of stream power gives theta = m / n = 0.5. The fit is over the channel
  pixels (area above the channel threshold).
- P(A > a): the fraction of pixels whose drainage area is above a. In real networks it is a power law with an
  exponent of about 0.4 to 0.45 over several decades.
- Drainage density: the channel length per land area (km per km^2), with the channel threshold.

Usage:
  python e0_metrics.py --channel-km2 <threshold> --out <file.png> <result dir> [<result dir> ...]
"""

from __future__ import annotations

import argparse
import json
import os

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

import strata  # noqa: E402


def load(result_dir):
    run = json.load(open(os.path.join(result_dir, "run.json")))
    patch = np.load(run["patch"])
    margin = int(patch["margin_px"]) if "margin_px" in patch else 0
    ocean = patch["ocean"][margin:patch["ocean"].shape[0] - margin, margin:patch["ocean"].shape[1] - margin]
    strata_path = run.get("strata", "none")
    theta_eff = strata.effective_talus_deg(strata.load_model(strata_path)) if strata_path and strata_path != "none" else float("nan")
    return {
        "name": os.path.basename(os.path.normpath(result_dir)),
        "h": np.load(os.path.join(result_dir, "height_m.npy")).astype(np.float64),
        "area": np.load(os.path.join(result_dir, "area_m2.npy")).astype(np.float64),
        "land": ocean == 0,
        "dx": float(patch["dx_m"]),
        "theta_eff_deg": theta_eff,
    }


def measure(result, channel_m2):
    h, area, land, dx = result["h"], result["area"], result["land"], result["dx"]
    gy, gx = np.gradient(h, dx)
    slope = np.hypot(gx, gy)
    heights = np.sort(h[land])
    relative = (heights - heights[0]) / max(heights[-1] - heights[0], 1e-9)
    hyps_frac = 1.0 - np.arange(relative.size) / relative.size

    channel = land & (area >= channel_m2) & (slope > 1e-6)
    log_a, log_s = np.log10(area[channel]), np.log10(slope[channel])
    theta = -np.polyfit(log_a, log_s, 1)[0] if channel.sum() > 10 else float("nan")

    a_sorted = np.sort(area[land])
    exceed = 1.0 - np.arange(a_sorted.size) / a_sorted.size
    fit_range = (a_sorted > 10.0 * dx * dx) & (a_sorted < a_sorted[-1] / 10.0)
    tau = -np.polyfit(np.log10(a_sorted[fit_range]), np.log10(exceed[fit_range]), 1)[0] if fit_range.sum() > 10 else float("nan")

    density = channel.sum() * dx / 1000.0 / (land.sum() * dx * dx / 1e6)
    slope_p99_deg = float(np.degrees(np.arctan(np.percentile(slope[land], 99.0)))) if land.any() else float("nan")
    return {
        "relative": relative, "hyps_frac": hyps_frac, "log_a": log_a, "log_s": log_s, "theta": theta,
        "a_sorted": a_sorted, "exceed": exceed, "tau": tau, "density_km": density,
        "relief_m": heights[-1] - heights[0], "mean_m": heights.mean(), "hi": relative.mean(),
        "slope_p99_deg": slope_p99_deg,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--channel-km2", type=float, required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("results", nargs="+")
    args = parser.parse_args()

    figure, axes = plt.subplots(1, 3, figsize=(15, 4.5))

    for result_dir in args.results:
        result = load(result_dir)
        m = measure(result, args.channel_km2 * 1e6)
        cliff_str = f", p99 slope {m['slope_p99_deg']:.1f} deg"
        if np.isfinite(result["theta_eff_deg"]):
            cliff_str += f" (theta_eff {result['theta_eff_deg']:.1f} deg)"

        print(f"{result['name']}: relief {m['relief_m']:.0f} m, mean {m['mean_m']:.0f} m, hypsometric integral "
              f"{m['hi']:.3f}, concavity theta {m['theta']:.3f}, P(A>a) exponent {m['tau']:.3f}, drainage density "
              f"{m['density_km']:.3f} km/km^2{cliff_str}")
        axes[0].plot(m["hyps_frac"], m["relative"], label=result["name"])
        step = max(1, m["log_a"].size // 4000)
        axes[1].scatter(m["log_a"][::step], m["log_s"][::step], s=2, alpha=0.4, label=f"{result['name']} (theta {m['theta']:.2f})")
        axes[2].loglog(m["a_sorted"] / 1e6, m["exceed"], label=f"{result['name']} (exponent {m['tau']:.2f})")

    axes[0].set(title="Hypsometry", xlabel="fraction of land above", ylabel="relative height")
    axes[1].set(title=f"Slope against area (channels, A > {args.channel_km2} km^2)", xlabel="log10 A (m^2)", ylabel="log10 S")
    axes[2].set(title="P(A > a)", xlabel="a (km^2)", ylabel="fraction of land pixels")

    for axis in axes:
        axis.legend(fontsize=8)
        axis.grid(alpha=0.3)

    figure.tight_layout()
    figure.savefig(args.out, dpi=110)
    print(f"-> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
