"""Band metrics for one or more erosion run folders (level 0), to find strike stripes.

Usage: py -3.13 band_check.py <out_dir> [<out_dir> ...]

nyq_frac: share of the height power above 0.4 cycles per cell (near the grid limit).
coherence_2_20km: structure-tensor coherence of the 2-20 km band on land. 1 is parallel stripes, 0 is no direction.
lap_std_m: std of h minus the mean of its 4 neighbours, on inner land cells.
"""
import json
import sys
from pathlib import Path

import numpy as np


def bandpass(h: np.ndarray, dx_km: float, lo_km: float, hi_km: float) -> np.ndarray:
    f = np.fft.fft2(h - h.mean())
    ky = np.fft.fftfreq(h.shape[0], d=dx_km)
    kx = np.fft.fftfreq(h.shape[1], d=dx_km)
    k = np.hypot(*np.meshgrid(kx, ky))
    keep = (k >= 1.0 / hi_km) & (k <= 1.0 / lo_km)
    return np.real(np.fft.ifft2(f * keep))


def metrics(run_dir: Path) -> dict:
    # A one-level run writes its files in the run folder, a cascade run in level_0.
    level = run_dir / "level_0" if (run_dir / "level_0").is_dir() else run_dir
    dx_km = json.loads((level / "run.json").read_text())["dx_m"] / 1000.0
    h = np.load(level / "height_m.npy").astype(np.float64)
    land = ~np.load(level / "ocean.npy").astype(bool)
    h_fill = np.where(land, h, np.median(h[land]))

    p = np.abs(np.fft.fft2(h_fill - h_fill.mean())) ** 2
    fy = np.fft.fftfreq(h.shape[0])
    fx = np.fft.fftfreq(h.shape[1])
    r = np.hypot(*np.meshgrid(fx, fy))
    nyq_frac = float(p[r > 0.4].sum() / p.sum())

    b = bandpass(h_fill, dx_km, 2.0, 20.0)
    gy, gx = np.gradient(b)
    jxx, jyy, jxy = (gx * gx)[land].mean(), (gy * gy)[land].mean(), (gx * gy)[land].mean()
    tr = jxx + jyy
    coherence = float(np.sqrt((jxx - jyy) ** 2 + 4.0 * jxy * jxy) / tr) if tr > 0 else 0.0

    lap = h - 0.25 * (np.roll(h, 1, 0) + np.roll(h, -1, 0) + np.roll(h, 1, 1) + np.roll(h, -1, 1))
    inner = np.zeros_like(land)
    inner[2:-2, 2:-2] = True
    lap_std = float(lap[land & inner].std())
    return {"nyq_frac": nyq_frac, "coherence_2_20km": coherence, "lap_std_m": lap_std}


def main() -> int:
    for d in sys.argv[1:]:
        m = metrics(Path(d))
        print(f"{Path(d).name:<16} nyq_frac {m['nyq_frac']:.4f}  coherence {m['coherence_2_20km']:.3f}  "
              f"lap_std {m['lap_std_m']:.1f} m")
    return 0


if __name__ == "__main__":
    sys.exit(main())
