"""Physics tests (C1 to C7) for PlanetContinuumSphere: mass, water, a rigid turn, the assembly of the solver's matrix, wear, strain, and shelf rock.

Each test makes its own small runs and compares them with an exact answer or a second derivation. Prints a table, and exits 0 if every
test passes or 1 otherwise. Names on the command line select tests: test_tectonics.py c1 c3
"""

from __future__ import annotations

import json
import math
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

REPO_ROOT = SCRIPT_DIR.parents[3]
BUILD_DIR = REPO_ROOT / "build" / "ninja-clang-cl" / "applications" / "PlanetGen"
EXE_PATH = Path(os.environ.get("TECTONICS_EXE", BUILD_DIR / "Release" / "PlanetContinuumSphere.exe"))
OUT_ROOT = REPO_ROOT / "build" / "planetgen_captures" / "tectonics_tests"
OUR_PLANET = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "our_planet.json"

# A run with one of these in its output fails, also with exit code 0.
VALIDATION_MESSAGE = re.compile(r"Validation Error|VUID|\bLM\d{3}\b")

k_EarthOceanKg = 1.4e21
k_RadiusKm = 6371.0


@dataclass
class TestResult:
    name: str
    passed: bool
    measured: str
    target: str
    elapsed_s: float


def run_planet(name: str, args: list[str]) -> Path:
    out_dir = OUT_ROOT / name
    out_dir.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "DISABLE_VULKAN_OBS_CAPTURE": "1"}
    command = [str(EXE_PATH), *args, "--validation=full", f"--out-dir={out_dir.as_posix()}"]
    done = subprocess.run(command, cwd=str(EXE_PATH.parent), env=env, capture_output=True, text=True)
    output = done.stdout + done.stderr

    if done.returncode != 0:
        raise RuntimeError(f"{name}: exit {done.returncode}\n{output[-1500:]}")

    messages = [line for line in output.splitlines() if VALIDATION_MESSAGE.search(line)]

    if messages:
        raise RuntimeError(f"{name}: {len(messages)} validation messages, the first: {messages[0]}")

    return out_dir


def load_channels(out_dir: Path) -> dict[str, np.ndarray]:
    from continuum_inspector import _PCON_ENTRY_STRUCT, _PCON_HEADER_STRUCT

    path = out_dir / "continuum.pcon"
    data = path.read_bytes()
    header = _PCON_HEADER_STRUCT.unpack_from(data, 0)
    cells, frames, count, table = header[4], header[5], header[7], header[9]
    channels = {}

    for i in range(count):
        name, components, _, offset, _, _ = _PCON_ENTRY_STRUCT.unpack_from(data, table + (i * _PCON_ENTRY_STRUCT.size))

        if components == 1:
            values = np.frombuffer(data, np.float32, frames * cells, offset)
            channels[name.split(b"\0")[0].decode()] = values.reshape(frames, cells).astype(np.float64)

    return channels


def load_frames(out_dir: Path) -> dict:
    return json.loads((out_dir / "raw_frames.json").read_text(encoding="utf-8"))


def load_solve(out_dir: Path, name: str) -> np.ndarray:
    return np.fromfile(out_dir / "solve_dump" / f"{name}.f32", np.float32).reshape(-1, 4).astype(np.float64)[:, :3]


def unit(vector: list[float] | np.ndarray) -> np.ndarray:
    array = np.asarray(vector, np.float64)
    return array / np.linalg.norm(array)


def test_c1_crust_is_booked() -> TestResult:
    # Our planet for 150 My. What the crust gains and loses must be what volcanoes, subduction and wear have booked. The volume at the end is
    # summed again from the archive, so the ledger cannot agree with itself alone.
    t0 = time.perf_counter()
    out_dir = run_planet("c1_mass", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=150", "--capture-every-my=10"])
    summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
    error = float(summary["ledger_rel_err"])
    moved = float(summary["subducted_vol_km3"]) + float(summary["denuded_lost_vol_km3"])
    thickness = load_channels(out_dir)["T"]
    volume = float(thickness[0].mean()) * 4.0 * math.pi * k_RadiusKm**2
    capped = int(summary["pt_steps_at_cap"])
    lost = int(summary["marker_lost"]) + int(summary["marker_overflow"])
    return TestResult(
        name="C1 Crust is booked",
        passed=error <= 1.0e-6 and moved >= 0.01 * volume and thickness.min() >= 0.0 and capped == 0 and lost == 0,
        measured=f"ledger {error:.1e}, {moved / volume:.1%} of the crust went, thinnest {thickness.min():.3f} km, solver at its limit {capped} times, markers lost {lost}",
        target="<= 1e-6, >= 1 %, >= 0, 0, 0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c2_water_is_constant() -> TestResult:
    # The water under the sea level of each frame must be the water of the planet file, whatever the land does.
    t0 = time.perf_counter()
    out_dir = run_planet("c2_water", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=100", "--capture-every-my=10"])
    oceans = float(json.loads(OUR_PLANET.read_text(encoding="utf-8"))["data"]["Water"]["Water"]["value"])
    # sea water with the salt of Earth
    want_km3 = oceans * k_EarthOceanKg / 1025.0 / 1.0e9
    elevation = load_channels(out_dir)["elevation"]
    levels = [frame["sea_level_km"] for frame in load_frames(out_dir)["frames"]]
    area = 4.0 * math.pi * k_RadiusKm**2 / elevation.shape[1]
    water = np.array([np.maximum(level - ground, 0.0).sum() * area for level, ground in zip(levels, elevation)])
    error = float(np.abs((water / want_km3) - 1.0).max())
    return TestResult(
        name="C2 Water is constant",
        passed=error <= 1.0e-4 and max(levels) - min(levels) > 0.01,
        measured=f"{water.min() / want_km3 * oceans:.5f} to {water.max() / want_km3 * oceans:.5f} oceans in {len(levels)} frames, the sea moved by {max(levels) - min(levels):.2f} km",
        target=f"{oceans} +- 0.01 %, sea moves",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c3_a_continent_turns_as_one() -> TestResult:
    # A stiff continent turns about an axis in the equator plane and covers the pole on its way. Its centre must be where the turn puts it,
    # and its volume must stay. The coast smears over some cells, so the shape is not compared.
    t0 = time.perf_counter()
    out_dir = run_planet("c3_turn", ["--scene=spin_pole", "--order=5", "--span-my=200", "--capture-every-my=20", "--wear=0", "--dump-solve-step=0"])
    thickness = load_channels(out_dir)["T"]
    times = np.array([frame["t_my"] for frame in load_frames(out_dir)["frames"]])
    place = load_solve(out_dir, "cell_pos")
    place /= np.linalg.norm(place, axis=1, keepdims=True)
    axis = unit([0.82, -0.57, 0.0])
    centres = [unit((frame[:, None] * place).sum(axis=0)) for frame in thickness]
    start = centres[0]
    speed_km_per_my = 50.0
    off_km = []

    for time_my, centre in zip(times, centres):
        angle = speed_km_per_my / k_RadiusKm * time_my
        want = (start * math.cos(angle)) + (np.cross(axis, start) * math.sin(angle)) + (axis * (axis @ start) * (1.0 - math.cos(angle)))
        off_km.append(k_RadiusKm * math.acos(min(float(centre @ want), 1.0)))

    volume = float(np.abs((thickness.sum(axis=1) / thickness[0].sum()) - 1.0).max())
    cell_km = math.sqrt(4.0 * math.pi * k_RadiusKm**2 / place.shape[0])
    pole = max(math.degrees(math.asin(centre[2])) for centre in centres)
    turned = math.degrees(speed_km_per_my / k_RadiusKm * times[-1])
    return TestResult(
        name="C3 A continent turns as one",
        passed=max(off_km) <= 0.5 * cell_km and volume <= 1.0e-6 and pole >= 80.0 and turned >= 80.0,
        measured=f"after {turned:.0f} degrees the centre is off by {max(off_km):.0f} km (cells of {cell_km:.0f} km), volume {volume:.1e}, highest latitude {pole:.0f}",
        target=f"<= {0.5 * cell_km:.0f} km, <= 1e-6, >= 80",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c4_direct_assembly_matches_probes() -> TestResult:
    # The solver's coarse matrix is written straight from the formula. The slow way reads the same matrix out of the operator, one colour of
    # cells at a time. The first solve must give the same velocity both ways. Later steps drift apart, because both stop at a tolerance.
    t0 = time.perf_counter()
    velocity = {}

    for way in ("direct", "probe"):
        out_dir = run_planet(f"c4_{way}", ["--order=5", "--span-my=5", f"--gal-assemble={way}", "--dump-solve-step=0"])
        velocity[way] = load_solve(out_dir, "vel_pt")

    size = float(np.sqrt((velocity["probe"] ** 2).mean()))
    error = float(np.sqrt(((velocity["direct"] - velocity["probe"]) ** 2).mean())) / size
    return TestResult(
        name="C4 Direct assembly",
        passed=error <= 0.003 and size >= 1.0,
        measured=f"velocities differ by {error:.3%} of {size:.1f} km/My (rms)",
        target="<= 0.3 %, >= 1 km/My",
        elapsed_s=time.perf_counter() - t0,
    )


def run_guarded(test) -> TestResult:
    try:
        return test()
    except Exception as error:  # a crash is one failure, not the end of the suite
        return TestResult(name=test.__name__, passed=False, measured=str(error)[:600], target="no crash", elapsed_s=0.0)


def test_c5_steep_land_wears() -> TestResult:
    # Flat high land must keep its rock, and steep land must lose it, whatever its height. A wear that follows the height fails here.
    t0 = time.perf_counter()
    out_dir = run_planet("c5_wear", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=60", "--capture-every-my=5", "--dump-solve-step=0"])
    channels = load_channels(out_dir)
    levels = np.array([frame["sea_level_km"] for frame in load_frames(out_dir)["frames"]])[:, None]
    height = np.maximum(channels["elevation"] - levels, 0.0)
    place = load_solve(out_dir, "cell_pos")
    place /= np.linalg.norm(place, axis=1, keepdims=True)
    # the four nearest cells stand for the four neighbours
    near = nearest_four(place)
    step = np.sqrt(((height[:, near] - height[:, :, None]) ** 2).mean(axis=2)).max(axis=0)
    worn = channels["worn_km"][-1]
    high = (height.min(axis=0) > 0.8) & (channels["basin_fill"].max(axis=0) < 0.01)
    flat = high & (step < 0.1)
    steep = high & (step > 0.6)
    ratio = float(np.median(worn[steep]) / max(np.median(worn[flat]), 1.0e-3))
    return TestResult(
        name="C5 Steep land wears",
        passed=flat.sum() >= 50 and steep.sum() >= 50 and ratio >= 5.0,
        measured=f"land that stays over 0.8 km: {int(flat.sum())} flat cells lost {np.median(worn[flat]):.2f} km, {int(steep.sum())} steep cells {np.median(worn[steep]):.2f} km, {ratio:.1f} times as much",
        target=">= 50 cells each, >= 5 times",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c6_wear_takes_old_cracks() -> TestResult:
    # Strain cracks the rock at the surface, and wear brings up rock that has fewer cracks. The run is so short that rock stays in its cell,
    # so the marker must be the sum of the strain rate, less a share wear / 15 km at each step. The wear is strong, so a marker without it fails.
    t0 = time.perf_counter()
    out_dir = run_planet("c6_strain", [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=8", "--capture-every-my=1", "--wear=10"])
    channels = load_channels(out_dir)
    times = np.array([frame["t_my"] for frame in load_frames(out_dir)["frames"]])
    rate = np.where(channels["edot"] > 1.0e-3, channels["edot"], 0.0)
    want = np.zeros(rate.shape[1])
    without_wear = np.zeros(rate.shape[1])

    for i, step_my in enumerate(np.diff(times)):
        added = 0.5 * (rate[i] + rate[i + 1]) * step_my
        kept = np.exp(-np.maximum(channels["worn_km"][i + 1] - channels["worn_km"][i], 0.0) / 15.0)
        want = (want * kept) + (added * np.sqrt(kept))
        without_wear += added

    # cells with real strain, and where wear took much of it
    worn = (want > 0.02) & (want < 0.8 * without_wear) & (channels["T"].min(axis=0) > 25.0)
    marker = channels["cold_strain"][-1]
    ratio = float(np.median(marker[worn] / want[worn]))
    no_wear_ratio = float(np.median(without_wear[worn] / want[worn]))
    agree = float(np.corrcoef(marker[worn], want[worn])[0, 1])
    return TestResult(
        name="C6 Wear takes old cracks",
        passed=worn.sum() >= 50 and abs(ratio - 1.0) <= 0.1 and agree >= 0.9 and no_wear_ratio >= 1.25,
        measured=f"{int(worn.sum())} cells, marker / rule {ratio:.3f}, correlation {agree:.3f}, the rule without wear gives {no_wear_ratio:.2f}",
        target=">= 50, 1 +- 0.1, >= 0.9, >= 1.25",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c7_wear_takes_shelf_rock() -> TestResult:
    # Shelf rock lies on top of the crust, so wear takes it first. Land that lost many kilometres can only have what the sea laid down later.
    t0 = time.perf_counter()
    out_dir = run_planet("c7_shelf", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=150", "--capture-every-my=25"])
    channels = load_channels(out_dir)
    height = channels["elevation"][-1] - load_frames(out_dir)["frames"][-1]["sea_level_km"]
    shelf_km = 0.04 * (channels["warm_carbonate_my"][-1] + channels["cool_clastic_my"][-1])
    worn = channels["worn_km"][-1]
    kept = (height > 0.0) & (worn < 1.0)
    stripped = (height > 0.0) & (worn > 5.0)
    share = float(shelf_km[stripped].mean() / shelf_km[kept].mean())
    return TestResult(
        name="C7 Wear takes shelf rock",
        passed=kept.sum() >= 200 and stripped.sum() >= 200 and shelf_km[kept].mean() >= 0.05 and share <= 0.4,
        measured=f"{int(kept.sum())} cells worn under 1 km have {shelf_km[kept].mean():.2f} km, {int(stripped.sum())} worn over 5 km have {shelf_km[stripped].mean():.2f} km, a share of {share:.2f}",
        target=">= 200 cells each, >= 0.05 km, <= 0.4",
        elapsed_s=time.perf_counter() - t0,
    )


def nearest_four(place: np.ndarray) -> np.ndarray:
    from scipy.spatial import cKDTree

    return cKDTree(place).query(place, k=5)[1][:, 1:]

def main() -> int:
    if not EXE_PATH.exists():
        print(f"ERROR: PlanetContinuumSphere.exe not found at {EXE_PATH}", file=sys.stderr)
        return 1

    tests = [test_c1_crust_is_booked, test_c2_water_is_constant, test_c3_a_continent_turns_as_one, test_c4_direct_assembly_matches_probes, test_c5_steep_land_wears,
             test_c6_wear_takes_old_cracks, test_c7_wear_takes_shelf_rock]
    wanted = sys.argv[1:]

    if wanted:
        tests = [test for test in tests if test.__name__.split("_")[1] in wanted]

    start = time.perf_counter()

    with ThreadPoolExecutor(max_workers=len(tests) or 1) as pool:
        results = list(pool.map(run_guarded, tests))

    for result in results:
        print(f"{result.name:<30} {'PASS' if result.passed else 'FAIL'} {result.elapsed_s:>5.1f}s  {result.measured}  [{result.target}]")

    passed = sum(1 for result in results if result.passed)
    print(f"Summary: {passed}/{len(results)} passed in {time.perf_counter() - start:.1f}s")
    return 0 if results and passed == len(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
