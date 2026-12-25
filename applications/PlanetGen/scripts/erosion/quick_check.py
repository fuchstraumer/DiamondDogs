"""quick_check.py [name of this change]: run it after every change of a pass, before any map and before the suite.

Four things that must not matter, in one table: the time step, the cell size, the direction of the land, and thin soil. Each row also shows the
last run, so a change that repairs one and breaks another shows at once. EROSION_EXE selects the program, as for the suite.
"""
from __future__ import annotations

import json
import sys
import time
from concurrent.futures import ThreadPoolExecutor

import numpy as np

import synthetic_patches as sp
import test_erosion_passes as suite

FOLDER = suite.OUT_ROOT / "quick_check"
LAST = FOLDER / "last.json"
PLAIN = ["--perturb-m=0", "--start-relief-m=0"]
NO_ICE = [*PLAIN, "--layers=all", "--glacial-strength=0"]


def height(name: str, start_m: np.ndarray, dx: float, flags: list[str], uplift: np.ndarray | None, ocean_base: np.ndarray | None) -> np.ndarray:
    patch_dir = sp.write_patch(FOLDER / name / "patch", np.ascontiguousarray(start_m), dx_m=dx, uplift_m_yr=uplift, ocean_base_m=ocean_base)
    return np.load(suite.run_patch(name, flags, patch_dir, FOLDER / name / "out") / "height_m.npy").astype(np.float64)


def time_step(k: str) -> float:
    """Mean land with steps of 15 ky against 5 ky."""
    fields = suite._range_at_the_sea(256)
    land = fields[2] < -1.0e20
    mean = [height(f"step_{k}_{steps}", fields[0], 1250.0, [*NO_ICE, f"--base-k={k}", f"--steps={steps}", f"--dt-yr={3.0e6 / steps}"], fields[1], fields[2])[land].mean() for steps in (200, 600)]
    return float(100.0 * (mean[0] / mean[1] - 1.0))


def cell_size(tilt: float) -> float:
    """Wear of a wall on cells of 1250 m against 312 m (T25)."""
    lost = []

    for factor in (4, 1):
        n, dx = 256 // factor, 312.5 * factor
        start_m = suite._wall_terrain(tilt).reshape(n, factor, n, factor).mean(axis=(1, 3)).astype(np.float32)
        flags = ["--layers=uplift,fluvial,diffuse,talus,lakes", "--base-k=3e-6", "--diffusivity=0.002", "--steps=100", "--dt-yr=5000", "--perturb-m=0"]
        behind = (np.arange(n) + 0.5) * dx > 17500.0
        lost.append(float((start_m - height(f"size_{tilt}_{factor}", start_m, dx, flags, None, None))[:, behind].sum()) * dx * dx)

    return 100.0 * (lost[0] / lost[1] - 1.0)


def direction() -> float:
    """The land turned over its diagonal: rms difference after one step, mm (T44)."""
    fields = suite._range_at_the_sea(256)
    land = fields[2] < -1.0e20
    flags = [*PLAIN, "--layers=uplift,fluvial,diffuse,talus,lateral,lakes", "--steps=1"]
    plain = height("turn_0", fields[0], 1250.0, flags, fields[1], fields[2])
    turned = height("turn_1", fields[0].T, 1250.0, flags, np.ascontiguousarray(fields[1].T), np.ascontiguousarray(fields[2].T)).T
    return float(1000.0 * np.sqrt(np.mean((turned - plain)[land] ** 2)))


def thin_soil() -> float:
    """How much lower the land stands because soil wears faster than rock (T46)."""
    fields = suite._range_at_the_sea(256)
    land = fields[2] < -1.0e20
    flags = [*PLAIN, "--layers=uplift,fluvial,diffuse,talus,lakes", "--steps=200", "--base-k=7e-6"]
    mean = [height(f"soil_{factor}", fields[0], 1250.0, [*flags, f"--sediment-k-factor={factor}"], fields[1], fields[2])[land].mean() for factor in (4, 1)]
    return float(100.0 * (mean[0] / mean[1] - 1.0))


def main() -> int:
    began = time.perf_counter()
    rows = {
        "time step, K 1.4e-5": (lambda: time_step("1.4e-5"), "%", 4.0),
        "time step, K 7e-6": (lambda: time_step("7e-6"), "%", 4.0),
        "cell size, plateau falls away": (lambda: cell_size(-0.004), "%", 35.0),
        "cell size, falls to the wall": (lambda: cell_size(0.004), "%", 35.0),
        "direction": (direction, "mm", 50.0),
        "thin soil": (thin_soil, "%", 10.0),
    }

    with ThreadPoolExecutor(max_workers=4) as pool:
        futures = {name: pool.submit(row[0]) for name, row in rows.items()}
        now = {name: future.result() for name, future in futures.items()}

    last = json.loads(LAST.read_text()) if LAST.exists() else {"name": "-", "values": {}}
    title = sys.argv[1] if len(sys.argv) > 1 else "this run"
    print(f"{'must be near 0':<32}{title:>16}{last['name']:>20}{'limit':>10}")

    for name, (_, unit, limit) in rows.items():
        before = last["values"].get(name)
        mark = "" if abs(now[name]) <= limit else "  FAIL"
        print(f"{name:<32}{now[name]:>13.1f} {unit:<2}{'-' if before is None else format(before, '.1f'):>17} {unit:<2}{limit:>9.0f}{mark}")

    LAST.write_text(json.dumps({"name": title, "values": now}))
    print(f"{time.perf_counter() - began:.0f} s")
    return int(any(abs(now[name]) > row[2] for name, row in rows.items()))


if __name__ == "__main__":
    sys.exit(main())
