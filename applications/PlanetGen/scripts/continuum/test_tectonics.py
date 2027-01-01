"""Physics tests (C1 to C41) for PlanetContinuumSphere: mass, water, a rigid turn, the assembly of the solver's matrix, wear, strain, shelf rock, uplift, the ages of land, saved frames, terranes, checkpoints, a new order, desert time, the flow of the lower crust, the shape of lava piles, the weight and strength of rock, sinking roots, the rock of sediment, the places of hotspot lava, waves, sinking plates, ridges, trenches on dry land and on shelves, mud beside a low sea, mud that stays at home, cracks that soften only their own crust, rain, and energy: the sheet makes none, a turn costs none, weight gives back no more than it had. And no number that is not one.

Each test makes its own small runs and compares them with an exact answer or a second derivation. Prints a table, and exits 0 if every
test passes or 1 otherwise. Names on the command line select tests: test_tectonics.py c1 c3
"""

from __future__ import annotations

import json
import math
import os
import re
import struct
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


# For tests of one other law: height then follows thickness alone.
ALIKE_ROCK = ["--province-spread=0", "--rock-density-contrast=0"]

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
    # Flat high land must keep its rock, and steep land must lose it, whatever its height. A wear that follows the height fails here. Rivers wear flat land too, so they are off.
    # One planet says little: the ratio goes from 4.5 to 16 over six seeds.
    t0 = time.perf_counter()

    with ThreadPoolExecutor(max_workers=3) as pool:
        planets = list(pool.map(wear_of_flat_and_steep, (606, 55055, 7177)))

    ratios = sorted(steep / max(flat, 1.0e-3) for _, _, flat, steep in planets)
    cells = min(min(flat_cells, steep_cells) for flat_cells, steep_cells, _, _ in planets)
    return TestResult(
        name="C5 Steep land wears",
        passed=cells >= 50 and ratios[1] >= 5.0,
        measured=f"land that stays over 0.8 km: steep cells lose {ratios[0]:.1f}, {ratios[1]:.1f} and {ratios[2]:.1f} times as much as flat ones on three planets, at least {cells} cells each",
        target=">= 50 cells each, the middle one >= 5 times",
        elapsed_s=time.perf_counter() - t0,
    )


def wear_of_flat_and_steep(seed: int) -> tuple[int, int, float, float]:
    out_dir = run_planet(f"c5_wear_{seed}", [f"--seed={seed}", f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=60", "--capture-every-my=5", "--dump-solve-step=0",
                                     "--river-wear=0", "--river-valleys=0", *ALIKE_ROCK])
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
    return int(flat.sum()), int(steep.sum()), float(np.median(worn[flat])), float(np.median(worn[steep]))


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
    shelf_km = channels["warm_carbonate_km"][-1] + channels["cool_clastic_km"][-1]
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


def test_c8_squeezed_crust_rises() -> TestResult:
    # Crust that is squeezed gets thicker and floats higher, by 0.15 km for each km. The marker holds the mean of the last 7.5 My, before the
    # wear, so strong wear must not lower it. Cells near an arc or a coast are left out: sea floor that arrives does not squeeze a continent.
    # The run is short, so rock stays close to its cell.
    t0 = time.perf_counter()
    measured = []
    passed = True

    for wear in (0, 10):
        out_dir = run_planet(f"c8_uplift_{wear}", [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=8", "--capture-every-my=1", f"--wear={wear}"])
        channels = load_channels(out_dir)
        times = np.array([frame["t_my"] for frame in load_frames(out_dir)["frames"]])
        now = -(1.0 - (2800.0 / 3300.0)) * channels["T"] * channels["vel_div"]
        want = np.zeros(now.shape[1])

        for i, step_my in enumerate(np.diff(times)):
            kept = math.exp(-step_my / 7.5)
            want = (want * kept) + (0.5 * (now[i + 1] + (now[i] if i > 0 else now[1])) * (1.0 - kept))

        near = nearest_four(cell_places(5))
        inland = (channels["T"].min(axis=0)[near].min(axis=1) > 21.0) & (channels["volc"].max(axis=0)[near].max(axis=1) < 0.05)
        cells = inland & (channels["T"].min(axis=0) > 25.0) & (np.abs(want) > 0.003)
        marker = channels["rock_uplift"][-1]
        slope = float((marker[cells] * want[cells]).sum() / (want[cells] ** 2).sum())
        agree = float(np.corrcoef(marker[cells], want[cells])[0, 1])
        passed = passed and cells.sum() >= 200 and abs(slope - 1.0) <= 0.1 and agree >= 0.95
        measured.append(f"wear {wear}: {int(cells.sum())} cells, marker / rule {slope:.3f}, correlation {agree:.3f}")

    return TestResult(
        name="C8 Squeezed crust rises",
        passed=passed,
        measured="; ".join(measured),
        target=">= 200 cells, 1 +- 0.1, >= 0.95",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c9_ages_of_land_and_heat() -> TestResult:
    # Sea floor and flooded crust have no land age. Land has one, and it cannot be older than the run. Crust that erupted is at least as young
    # as its eruption.
    t0 = time.perf_counter()
    out_dir = run_planet("c9_ages", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=100", "--capture-every-my=5"])
    channels = load_channels(out_dir)
    frames = load_frames(out_dir)["frames"]
    levels = np.array([frame["sea_level_km"] for frame in frames])[:, None]
    now = frames[-1]["t_my"]
    height = channels["elevation"] - levels
    land_my = channels["land_my"][-1]
    # 50 m away from the sea level, which changes between the steps
    sea = height[-1] < -0.05
    land = height[-1] > 0.05
    sea_right = float((land_my[sea] < 0.0).mean())
    land_right = float(((land_my[land] >= 0.0) & (land_my[land] <= now + 1.0)).mean())
    # land that rose from the sea, against land that was never under it. Land that travels is not new, so each cell
    # follows the flow of the crust back for 10 My, and the rock was under the sea there.
    place = cell_places(6)
    east = np.cross([0.0, 0.0, 1.0], place)
    east /= np.linalg.norm(east, axis=1)[:, None]
    north = np.cross(place, east)
    origin = np.flatnonzero(land)
    point = place[origin]

    for step in (-1, -2):
        flow = (0.5 * (channels["vel_east"][step] + channels["vel_east"][step - 1])[:, None] * east) + (0.5 * (channels["vel_north"][step] + channels["vel_north"][step - 1])[:, None] * north)
        point = point - (flow[origin] * (5.0 / 6371.0))
        point /= np.linalg.norm(point, axis=1)[:, None]
        origin = np.array([int((place @ spot).argmax()) for spot in point])

    was_sea = (height[-3][origin] < -0.05) & (height[-3][nearest_four(place)[origin]].max(axis=1) < -0.05)
    risen = land_my[land][was_sea]
    young = float(np.median(risen))
    old = float(np.median(land_my[land & (height.min(axis=0) > 0.3)]))
    erupted = channels["last_eruption_my"][-1]
    crust = channels["T"][-1] > 25.0
    hot = float(np.median(channels["hot_my"][-1][crust & (erupted > now - 5.0)]))
    cold = float(np.median(channels["hot_my"][-1][crust & (erupted < 0.0) & (channels["peak_extension"][-1] < 0.01)]))
    return TestResult(
        name="C9 Ages of land and heat",
        passed=sea_right >= 0.98 and land_right >= 0.98 and young <= 12.0 and old >= 90.0 and hot <= 10.0 and cold >= 90.0,
        measured=f"no age under the sea {sea_right:.1%}, an age on land {land_right:.1%}, risen in the last 10 My: {young:.0f} My ({risen.size} cells), always land: {old:.0f} My, hot crust: {hot:.0f} My, quiet crust: {cold:.0f} My",
        target=">= 98 %, >= 98 %, <= 12, >= 90, <= 10, >= 90",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c10_saving_changes_nothing() -> TestResult:
    # The planet must not know how often its frames are saved. Every field of the frames that two runs share must be the same bit for bit.
    # Saves every 2.5 and 0.7 My fall between the updates of the sea and the basins, which come every step at this order.
    t0 = time.perf_counter()
    runs = {}

    for every in ("25", "2.5", "0.7"):
        out_dir = run_planet(f"c10_every_{every}", [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=200", f"--capture-every-my={every}"])
        frames = load_frames(out_dir)["frames"]
        runs[every] = (load_channels(out_dir), [(frame["t_my"], frame["sea_level_km"]) for frame in frames])

    seldom, seldom_frames = runs["25"]
    shared, different, sea_mm = [], set(), 0.0

    for every in ("2.5", "0.7"):
        often, often_frames = runs[every]
        often_at = {t_my: k for k, (t_my, _) in enumerate(often_frames)}
        pairs = [(k, often_at[t_my]) for k, (t_my, _) in enumerate(seldom_frames) if t_my in often_at]
        shared.append(len(pairs))
        rows, picks = [a for a, _ in pairs], [b for _, b in pairs]
        different |= {name for name in seldom if not np.array_equal(often[name][picks], seldom[name][rows], equal_nan=True)}
        sea_mm = max([sea_mm] + [1.0e6 * abs(often_frames[b][1] - seldom_frames[a][1]) for a, b in pairs])

    return TestResult(
        name="C10 Saving changes nothing",
        passed=shared[0] >= 8 and shared[1] >= 3 and not different and sea_mm == 0.0,
        measured=f"{shared[0]} and {shared[1]} shared frames, {len(seldom)} fields, different: {', '.join(sorted(different)[:4]) or 'none'}, sea level off by {sea_mm:.0f} mm",
        target=">= 8 and 3, none, 0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c11_terranes_are_pieces_of_crust() -> TestResult:
    # A terrane is one piece of crust with one origin. At the start its rock has one stiffness, and its border does not know the grid: the
    # borders must not lie on the edges of the coarse blocks of cells more often than anywhere else. Terranes made of grid blocks fail the second.
    t0 = time.perf_counter()
    order = 6
    out_dir = run_planet("c11_terranes", [f"--planet={OUR_PLANET.as_posix()}", f"--order={order}", "--span-my=5", "--capture-every-my=5"])
    channels = load_channels(out_dir)
    terrane, crust = channels["terrane_id"][0], channels["T"][0] > 25.0
    trait = channels["trait"][0] / np.maximum(channels["T"][0], 1.0)
    ids, index = np.unique(terrane[crust], return_inverse=True)
    middle = np.array([np.median(trait[crust][index == i]) for i in range(len(ids))])
    alike = float((np.abs(trait[crust] - middle[index]) < 0.25).mean())
    side, faces = 1 << order, 12
    column, row = nested_places(order)
    grid = np.zeros((2, faces, side, side))

    for face in range(faces):
        cells = slice(face * side * side, (face + 1) * side * side)
        grid[0, face, row, column] = terrane[cells]
        grid[1, face, row, column] = crust[cells]

    share = np.zeros(side - 1)
    count = np.zeros(side - 1)

    for axis in (1, 2):
        both = np.take(grid[1], range(side - 1), axis) * np.take(grid[1], range(1, side), axis)
        share += ((np.diff(grid[0], axis=axis) != 0) * both).sum(axis=(0, 3 - axis))
        count += both.sum(axis=(0, 3 - axis))

    # the edges of blocks of a quarter of a face, against all other places
    on_block = np.arange(1, side) % (side // 4) == 0
    trace = float((share[on_block].sum() / count[on_block].sum()) / (share[~on_block].sum() / count[~on_block].sum()))
    return TestResult(
        name="C11 Terranes are crust",
        passed=alike >= 0.85 and trace <= 2.0 and 20 <= len(ids) <= 400,
        measured=f"{len(ids)} terranes, {alike:.0%} of the crust as stiff as its terrane, borders on block edges {trace:.2f} times as often",
        target="20 to 400, >= 85 %, <= 2",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c12_a_checkpoint_goes_on() -> TestResult:
    # A run that stops, writes its state and goes on in a new process must be the run that never stopped, bit for bit. At this order each
    # step is a slow update, which makes the sea, the basins and the plate bending again. So this test cannot see them: that needs order 8 and a stop between two updates.
    t0 = time.perf_counter()
    start = [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=200", "--capture-every-my=5", "--rain-from-sea=1"]
    whole_dir = run_planet("c12_whole", start)
    step_my = json.loads((whole_dir / "summary.json").read_text(encoding="utf-8"))["dt_my"]
    stop_step = round(92.0 / step_my)  # between two frames

    for old in (OUT_ROOT / "c12_stop").glob("*.ckpt"):
        old.unlink()

    stop_dir = run_planet("c12_stop", [*start, f"--stop-my={stop_step * step_my:.4f}"])
    checkpoint = next(stop_dir.glob("*.ckpt"))
    on_dir = run_planet("c12_on", [*start, f"--resume={checkpoint.as_posix()}"])
    whole, whole_frames = load_channels(whole_dir), load_frames(whole_dir)["frames"]
    different, counts = set(), []

    for part_dir in (stop_dir, on_dir):
        part, part_frames = load_channels(part_dir), load_frames(part_dir)["frames"]
        whole_at = {frame["t_my"]: k for k, frame in enumerate(whole_frames)}
        picks = [whole_at[frame["t_my"]] for frame in part_frames]
        counts.append(len(picks))
        different |= {name for name in whole if not np.array_equal(whole[name][picks], part[name], equal_nan=True)}
        different |= {"sea level" for frame, k in zip(part_frames, picks) if frame["sea_level_km"] != whole_frames[k]["sea_level_km"]}

    rifts = [json.loads((folder / "summary.json").read_text(encoding="utf-8"))["heat_rifts"] for folder in (whole_dir, on_dir)]

    try:
        run_planet("c12_other_start", [*start, "--seed=5", f"--resume={checkpoint.as_posix()}"])
        refused = False
    except RuntimeError as error:
        refused = "another start" in str(error)

    return TestResult(
        name="C12 A checkpoint goes on",
        passed=sum(counts) == len(whole_frames) and not different and rifts[0] == rifts[1] and refused,
        measured=f"{counts[0]} + {counts[1]} of {len(whole_frames)} frames, {len(whole)} fields, different: {', '.join(sorted(different)[:4]) or 'none'}, rifts {'the same' if rifts[0] == rifts[1] else 'differ'}, other seed {'refused' if refused else 'accepted'}",
        target="all, none, the same, refused",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c13_a_new_order_keeps_the_planet() -> TestResult:
    # A checkpoint of order 5 goes on at order 6. The first frame is before any crust moves, so the mean of four children must be the parent.
    # After 5 My both orders must still be the same planet, and the volume must balance back to the start of the coarse run.
    t0 = time.perf_counter()
    start = [f"--planet={OUR_PLANET.as_posix()}", "--span-my=100", "--capture-every-my=5", "--rain-from-sea=1"]

    for old in (OUT_ROOT / "c13_coarse").glob("*.ckpt"):
        old.unlink()

    coarse_dir = run_planet("c13_coarse", [*start, "--order=5", "--checkpoint-every-my=50"])
    checkpoint = next(coarse_dir.glob("checkpoint_0050*.ckpt"))
    fine_dir = run_planet("c13_fine", [*start, "--order=6", f"--resume={checkpoint.as_posix()}"])
    coarse, fine = load_channels(coarse_dir), load_channels(fine_dir)
    coarse_frames, fine_frames = load_frames(coarse_dir)["frames"], load_frames(fine_dir)["frames"]
    split = min(range(len(coarse_frames)), key=lambda k: abs(coarse_frames[k]["t_my"] - fine_frames[0]["t_my"]))
    # not the damage: the first solve changes it before the frame
    amounts = ("T", "volc", "trait", "lip", "basin_fill")
    worst = max(float(np.abs(fine[name][0].reshape(-1, 4).mean(axis=1) - coarse[name][split]).max()) for name in amounts)
    sea_step_m = 1000.0 * abs(fine_frames[0]["sea_level_km"] - coarse_frames[split]["sea_level_km"])
    later_coarse, later_fine = coarse["T"][split + 1], fine["T"][1].reshape(-1, 4).mean(axis=1)
    alike = float(np.corrcoef(later_coarse, later_fine)[0, 1])
    ledger = json.loads((fine_dir / "summary.json").read_text(encoding="utf-8"))["ledger_rel_err"]

    try:
        run_planet("c13_other_start", [*start, "--order=6", "--seed=5", f"--resume={checkpoint.as_posix()}"])
        refused = False
    except RuntimeError as error:
        refused = "another start" in str(error)

    return TestResult(
        name="C13 A new order keeps the planet",
        passed=worst <= 2.0e-5 and sea_step_m <= 30.0 and alike >= 0.98 and ledger <= 1.0e-5 and refused,
        measured=f"children miss the parent by {worst:.1e} km, sea level steps {sea_step_m:.1f} m, thickness after 5 My alike {alike:.3f}, volume off by {ledger:.1e}, other seed {'refused' if refused else 'accepted'}",
        target="<= 2e-5, <= 30, >= 0.98, <= 1e-5, refused",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c14_desert_time_matches_the_frames() -> TestResult:
    # The run counts how long each terrane was dry lowland between 15 and 35 degrees. Here the count is made again from saved frames, one per My.
    # The run counts every step, so the two differ a little. The run must also give the same count with other frames.
    t0 = time.perf_counter()
    start = [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=150"]
    run_dir, few_dir = run_planet("c14_every_my", [*start, "--capture-every-my=1"]), run_planet("c14_few", [*start, "--capture-every-my=50"])
    fields, frames = load_channels(run_dir), load_frames(run_dir)["frames"]
    latitude = np.degrees(np.abs(np.arcsin(cell_places(5)[:, 2])))
    belt = (latitude > 15.0) & (latitude < 35.0)
    counted = np.zeros(65536)

    for k in range(1, len(frames)):
        ids, crust = fields["terrane_id"][k].astype(int), fields["T"][k] > 20.0
        height = fields["elevation"][k] - frames[k]["sea_level_km"]
        desert = crust & belt & (height >= 0.05) & (height < 0.7)
        cells = np.bincount(ids[crust], minlength=65536)
        counted += (frames[k]["t_my"] - frames[k - 1]["t_my"]) * np.bincount(ids[desert], minlength=65536) / np.maximum(cells, 1)

    crust = fields["T"][-1] > 20.0
    ours, second = fields["desert_my"][-1][crust], counted[fields["terrane_id"][-1].astype(int)][crust]
    alike, ratio = float(np.corrcoef(ours, second)[0, 1]), float(ours.sum() / second.sum())
    same = np.array_equal(fields["desert_my"][-1], load_channels(few_dir)["desert_my"][-1])
    return TestResult(
        name="C14 Desert time is counted",
        passed=alike >= 0.98 and abs(ratio - 1.0) <= 0.05 and float(second.mean()) >= 1.0 and same,
        measured=f"mean {ours.mean():.1f} My, count from the frames {second.mean():.1f} My, correlation {alike:.3f}, ratio {ratio:.3f}, with other frames {'the same' if same else 'another count'}",
        target=">= 1 My, >= 0.98, 1 +- 0.05, the same",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c15_the_lower_crust_heats_and_cools() -> TestResult:
    # Crust that is squeezed gets a hot layer, and the layer fades in T^2 / (pi^2 kappa): 10 My under 50 km. Granite also makes heat of its own. The field is rebuilt from the
    # frames, where no lava falls. The run is short, so rock stays close to its cell.
    t0 = time.perf_counter()
    out_dir = run_planet("c15_heat", [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=8", "--capture-every-my=1", "--wear=0", "--rock-heat-contrast=3"])
    channels = load_channels(out_dir)
    times = np.array([frame["t_my"] for frame in load_frames(out_dir)["frames"]])
    thick, squeeze = channels["T"], -channels["vel_div"]
    want = np.zeros(thick.shape[1])

    for i, step_my in enumerate(np.diff(times)):
        tau = np.maximum(thick[i + 1], 1.0) ** 2 / (math.pi**2 * 8.0e-7 * 1.0e-6 * 3.15576e13)
        kept = np.exp(-step_my / tau)
        rate = 0.5 * (squeeze[i + 1] + (squeeze[i] if i > 0 else squeeze[1]))
        mix = channels["mafic"][i + 1] / np.maximum(thick[i + 1], 1.0)
        own_km = np.maximum(3.0 * 1.05e-6 / (2.0 * 0.03) * 1000.0 * ((1.0 / 3.0) - mix) * thick[i + 1] ** 2, 0.0)
        want = np.maximum((want * kept) + ((np.log(1.0 + (own_km / 35.0)) + (rate * tau)) * (1.0 - kept)), 0.0)

    near = nearest_four(cell_places(5))
    inland = (thick.min(axis=0)[near].min(axis=1) > 21.0) & (channels["volc"].max(axis=0)[near].max(axis=1) < 0.05)
    cells = inland & (thick.min(axis=0) > 25.0) & (want > 0.005)
    heat = channels["crust_heat"][-1] / np.maximum(thick[-1], 1.0)
    slope = float((heat[cells] * want[cells]).sum() / (want[cells] ** 2).sum())
    agree = float(np.corrcoef(heat[cells], want[cells])[0, 1])
    return TestResult(
        name="C15 The lower crust heats and cools",
        passed=cells.sum() >= 200 and abs(slope - 1.0) <= 0.1 and agree >= 0.95,
        measured=f"{int(cells.sum())} cells, field / rule {slope:.3f}, correlation {agree:.3f}",
        target=">= 200 cells, 1 +- 0.1, >= 0.95",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c16_cold_crust_does_not_flow() -> TestResult:
    # Thick crust that nothing squeezes keeps its shape: with a slow mantle a run with the flow and a run without it must agree where the crust
    # is cold. Under a fast mantle the flow must still move crust in hot belts.
    t0 = time.perf_counter()
    moved = {}
    flags = [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=60", "--capture-every-my=20", "--wear=0", "--start-thick-spread-km=15", "--drive-hotspots=0", "--drive-lips=0"]
    for name, speed in (("cold", 0.1), ("hot", 2.0)):
        thick = [load_channels(run_planet(f"c16_{name}_{flow}", [*flags, f"--drive-speed={speed}", f"--channel-scale={flow}"]))["T"][-1] for flow in (1, 0)]
        high = np.maximum(*thick) > 45.0
        moved[name] = (int(high.sum()), float(np.abs(thick[0] - thick[1])[high].mean()) if high.any() else 0.0)
    return TestResult(
        name="C16 Cold crust does not flow",
        passed=min(moved["cold"][0], moved["hot"][0]) >= 100 and moved["cold"][1] <= 0.2 and moved["hot"][1] >= 0.5,
        measured=f"the flow changes thick crust by {moved['cold'][1]:.2f} km under a slow mantle ({moved['cold'][0]} cells), by {moved['hot'][1]:.2f} km under a fast one ({moved['hot'][0]})",
        target="<= 0.2 km, >= 0.5 km, >= 100 cells each",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c17_lava_makes_cones() -> TestResult:
    # A hotspot with more lava than fits must build a cone, and twice the gravity must halve its height. One limit for the whole footprint makes a
    # table, and a limit in kilometres makes the same height on both planets.
    t0 = time.perf_counter()
    flags = ["--order=7", "--span-my=40", "--capture-every-my=10", "--wear=0", "--channel-scale=0", "--flexure-gain=0", "--dynamic-topo-scale=0", "--arc-rate=0",
             "--drive-lips=0", "--drive-speed=0.1", "--drive-hotspots=24", "--hotspot-scale=5", *ALIKE_ROCK]
    near = nearest_four(cell_places(7))
    tops, level = [], []

    for name, mass in (("one", 1.0), ("two", 2.0)):
        world = json.loads(OUR_PLANET.read_text(encoding="utf-8"))
        world["data"]["Body"] = {"Mass": {"value": mass, "units": "earth_mass"}}
        path = OUT_ROOT / f"c17_{name}.json"
        path.write_text(json.dumps(world), encoding="utf-8")
        out_dir = run_planet(f"c17_{name}", [f"--planet={path.as_posix()}", *flags])
        channels = load_channels(out_dir)
        height = channels["elevation"][-1] - load_frames(out_dir)["frames"][-1]["sea_level_km"]
        lava = channels["volc"][-1] > 5.0
        limit = 1.1e8 / (2800.0 * 9.81 * mass) * 1.0e-3
        high = lava & (height > 0.75 * limit)
        tops.append(float(np.percentile(height[lava], 99)))
        level.append(float((np.abs(height[near] - height[:, None]).max(axis=1) < 0.2 * limit)[high].mean()))

    ratio = tops[0] / tops[1]
    return TestResult(
        name="C17 Lava makes cones",
        passed=abs(ratio - 2.0) <= 0.3 and max(level) <= 0.15,
        measured=f"tops {tops[0]:.2f} and {tops[1]:.2f} km at 1 and 2 g, ratio {ratio:.2f}; level share of the high lava {level[0]:.2f} and {level[1]:.2f}",
        target="2 +- 0.3, <= 0.15",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c18_rock_has_weight_and_strength() -> TestResult:
    # Dense rock floats lower by thickness x density difference / mantle density, and basalt below 51 km is denser still. Hot basaltic crust flows far less than hot granitic crust: the flow is
    # the difference between a run with it and one without.
    t0 = time.perf_counter()
    flags = [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--capture-every-my=20", "--wear=0", "--flexure-gain=0", "--drive-hotspots=0", "--drive-lips=0", "--arc-rate=0",
             "--terrane-count=0", "--province-spread=1", "--start-thick-spread-km=12", "--deep-basalt-contrast=1"]
    moved = {}

    for contrast in (0, 3):
        runs = [load_channels(run_planet(f"c18_{contrast}_{flow}", [*flags, "--span-my=20", "--drive-speed=2", f"--rock-flow-contrast={contrast}", f"--channel-scale={flow}"])) for flow in (1, 0)]
        thick, still = runs[0]["T"][-1], runs[1]["T"][-1]
        share = runs[1]["mafic"][-1] / np.maximum(still, 1.0)
        high = np.maximum(thick, still) > 45.0
        moved[contrast] = [float(np.abs(thick - still)[high & cells].mean()) for cells in (share < 0.2, share > 0.45)]

        if contrast == 3:
            crust = thick > 1.0
            mix = np.clip(runs[0]["mafic"][-1] / np.maximum(thick, 1.0e-6), 0.0, 1.0)
            deep_km = mix * np.maximum(thick - (1.4e6 / (2800.0 * 9.81)), 0.0)
            miss = float(np.abs(runs[0]["flexure_offset"][-1] + (300.0 / 3300.0 * (mix - (1.0 / 3.0)) * thick) + (500.0 / 3300.0 * deep_km))[crust].max())
            deepest = float(deep_km.max())
            spread = float(mix[thick > 25.0].max() - mix[thick > 25.0].min())

    ratio = {contrast: granite / max(basalt, 1.0e-3) for contrast, (granite, basalt) in moved.items()}
    return TestResult(
        name="C18 Rock has weight and strength",
        passed=miss <= 1.0e-3 and deepest >= 1.0 and spread >= 0.5 and ratio[3] >= 2.0 * ratio[0],
        measured=f"height misses the floating law by {1000 * miss:.2f} m, deepest eclogite {deepest:.1f} km, rock mix spans {spread:.2f}; the flow moves granitic crust {ratio[3]:.1f} times as far as basaltic, {ratio[0]:.1f} times when all rock is alike",
        target="<= 1 m, >= 1 km, >= 0.5, >= 2 times more",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c19_heavy_roots_sink() -> TestResult:
    # Basalt below 51 km turns heavy, breaks off and sinks into the mantle. The crust budget and the lava budget must hold every km of it.
    t0 = time.perf_counter()
    flags = [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=100", "--capture-every-my=20", "--drive-hotspots=24", "--hotspot-scale=5", "--drive-speed=2"]
    deep, ledger = [], []

    for contrast in (0, 1):
        out_dir = run_planet(f"c19_{contrast}", [*flags, f"--deep-basalt-contrast={contrast}"])
        channels = load_channels(out_dir)
        thick = channels["T"][-1]
        deep.append(float((np.clip(channels["mafic"][-1] / np.maximum(thick, 1.0), 0.0, 1.0) * np.maximum(thick - 51.0, 0.0)).sum()))
        ledger.append(json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))["ledger_rel_err"])

    return TestResult(
        name="C19 Heavy roots sink",
        passed=deep[0] >= 100.0 and deep[1] <= 0.5 * deep[0] and max(ledger) <= 1.0e-5,
        measured=f"basalt below 51 km: {deep[1]:.0f} km in all cells with sinking roots, {deep[0]:.0f} km without; budget off by {max(ledger):.1e}",
        target="<= half, >= 100 km without, <= 1e-5",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c20_sediment_is_no_basalt() -> TestResult:
    # Even on pure basalt, a basin with f km of sediment holds at most T - 2/3 f km of basaltic rock. Sediment that takes the rock under it breaks this.
    # Transport blurs the sediment more than the rock mix, so thin fill proves nothing.
    t0 = time.perf_counter()
    out_dir = run_planet("c20", [f"--planet={OUR_PLANET.as_posix()}", "--order=7", "--span-my=80", "--capture-every-my=20", "--drive-hotspots=24", "--hotspot-scale=5", "--drive-speed=2",
                                 "--deep-basalt-contrast=1", "--slab-pull=0"])
    channels = load_channels(out_dir)
    thick, mafic, fill = (channels[name][-1] for name in ("T", "mafic", "basin_fill"))
    basins = (thick > 24.0) & (fill > 3.0)
    over = float((mafic - (thick - (2.0 / 3.0 * fill)))[basins].max())

    return TestResult(
        name="C20 Sediment is no basalt",
        passed=int(basins.sum()) >= 20 and float(fill.max()) >= 4.0 and over <= 0.2,
        measured=f"{int(basins.sum())} filled cells, up to {fill.max():.1f} km; the most basaltic is {over:.2f} km over the bound",
        target=">= 20, >= 4 km, <= 0.2 km",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c21_volcanoes_stand_in_groups() -> TestResult:
    # Arcs and hotspot chains of separate volcanoes. The crust must stay booked, the solver must hold, and lava on live arcs must be uneven:
    # the new lava of a cell against the mean of its neighbours. The even band has little of that. An order 7 cell is as
    # wide as the volcanoes stand apart, so the difference is small here. The unit tests check the distances at order 8.
    t0 = time.perf_counter()
    uneven = []
    ledgers = []
    capped = 0

    for groups in (0, 1):
        out_dir = run_planet(f"c21_groups_{groups}", [f"--planet={OUR_PLANET.as_posix()}", "--order=7", "--span-my=30", "--capture-every-my=5",
                                                      f"--arc-groups={groups}", f"--hotspot-groups={groups}"])
        summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
        ledgers.append(float(summary["ledger_rel_err"]))
        capped += int(summary["pt_steps_at_cap"])
        channels = load_channels(out_dir)
        lava = np.array(channels["volc"][-1]) - np.array(channels["volc"][-2])
        near = nearest_four(cell_places(7))
        live = (np.array(channels["volc_source"][-1]) == 1.0) & (channels["last_eruption_my"][-1] >= 25.0)
        inside = live & live[near].all(axis=1)
        around = lava[near].mean(axis=1)
        uneven.append(float(np.std((lava - around)[inside]) / lava[inside].mean()))

    return TestResult(
        name="C21 Volcanoes stand in groups",
        passed=max(ledgers) <= 1.0e-6 and capped == 0 and uneven[1] >= 1.25 * uneven[0],
        measured=f"ledger {max(ledgers):.1e}, solver at its limit {capped} times, lava differs from the cells around by {uneven[1]:.2f} of its mean, {uneven[0]:.2f} in an even band",
        target="<= 1e-6, 0, >= 1.25 times",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c22_hotspots_erupt_once() -> TestResult:
    # A plume lays its lava over itself and nowhere else. The far side of the planet had a second eruption of each plume.
    t0 = time.perf_counter()
    places = cell_places(6)
    twins = []
    cells = []

    for groups in (0, 1):
        out_dir = run_planet(f"c22_groups_{groups}", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=30", "--capture-every-my=5",
                                                      f"--hotspot-groups={groups}"])
        channels = load_channels(out_dir)
        hot = (np.array(channels["volc_source"][-1]) == 2.0) & (channels["last_eruption_my"][-1] >= 0.0)
        across = -(places[hot] @ places[hot].T)
        twins.append(float((across.max(axis=1) > math.cos(math.radians(2.0))).mean()))
        cells.append(int(hot.sum()))

    return TestResult(
        name="C22 Hotspots erupt once",
        passed=min(cells) > 20 and max(twins) <= 0.1,
        measured=f"{100.0 * twins[0]:.0f} % and {100.0 * twins[1]:.0f} % of the hotspot cells have hotspot lava on the far side, of {cells[0]} and {cells[1]} cells",
        target="<= 10 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c23_waves_cut_coasts_to_the_wave_base() -> TestResult:
    # Waves turn land at the coast into shallow sea, near the wave base of 0.15 km, and leave the land behind it alone. A few thin
    # cells sink on for other reasons (their crust gets thinner than 20 km), so the depth is a median.
    # Without them nothing wears below 0.2 km above the sea.
    t0 = time.perf_counter()
    heights = []
    ledgers = []

    for waves in (0, 3):
        out_dir = run_planet(f"c23_waves_{waves}", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=20", "--capture-every-my=5",
                                                    f"--wave-wear={waves}"])
        channels = load_channels(out_dir)
        frame = json.loads((out_dir / "raw_frames.json").read_text(encoding="utf-8"))["frames"][-1]
        heights.append(np.array(channels["elevation"][-1]) - frame["sea_level_km"])
        ledgers.append(float(json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))["ledger_rel_err"]))

    still, worn = heights
    near = nearest_four(cell_places(6))
    beside = near[near].reshape(len(near), -1)
    is_inland = (still > 0.0) & (still[near] > 0.0).all(axis=1) & (still[beside] > 0.0).all(axis=1)
    is_coast = (still > 0.0) & ~is_inland
    drowned = is_coast & (worn < 0.0)
    share = float(drowned.sum() / is_coast.sum())
    depth = -float(np.median(worn[drowned])) if drowned.any() else 1.0
    inland = float(np.median(np.abs(worn - still)[is_inland]))
    return TestResult(
        name="C23 Waves cut coasts to the wave base",
        passed=share >= 0.05 and depth <= 0.2 and inland <= 0.02 and max(ledgers) <= 1.0e-6,
        measured=f"{100.0 * share:.0f} % of the coast cells went under, to {depth:.2f} km (median); land behind changed by {1000.0 * inland:.0f} m; ledger {max(ledgers):.1e}",
        target=">= 5 %, <= 0.20 km, <= 20 m, <= 1e-6",
        elapsed_s=time.perf_counter() - t0,
    )


def load_rock_shares(out_dir: Path) -> np.ndarray:
    # the last frame, one row per cell, one column per rock family
    from continuum_inspector import _PCON_ENTRY_STRUCT, _PCON_HEADER_STRUCT

    data = (out_dir / "continuum.pcon").read_bytes()
    header = _PCON_HEADER_STRUCT.unpack_from(data, 0)
    cells, frames, count, table = header[4], header[5], header[7], header[9]

    for i in range(count):
        name, components, _, offset, _, _ = _PCON_ENTRY_STRUCT.unpack_from(data, table + (i * _PCON_ENTRY_STRUCT.size))

        if name.split(b"\0")[0] == b"rock_family":
            values = np.frombuffer(data, np.float32, frames * cells * components, offset)
            return values.reshape(frames, cells, components)[-1]

    raise KeyError("rock_family")


def test_c24_waves_wear_weak_rock_faster() -> TestResult:
    # The same waves on rock that is all alike and on real rock: weak coasts must lose more than before, hard ones less.
    t0 = time.perf_counter()
    crust = []

    for rock in (0, 1):
        out_dir = run_planet(f"c24_rock_{rock}", [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=10", "--capture-every-my=5",
                                                  "--wave-wear=3", f"--wave-rock={rock}"])
        crust.append(load_channels(out_dir))

    shares = load_rock_shares(out_dir)
    weak = shares[:, [1, 3, 4, 5, 7, 8, 9]].sum(axis=1)
    hard = shares[:, [0, 2, 6]].sum(axis=1)
    more_kept = np.array(crust[1]["T"][-1]) - np.array(crust[0]["T"][-1])
    changed = np.abs(more_kept) > 0.05
    on_weak = float(np.median(more_kept[changed & (weak > 0.8)]))
    on_hard = float(np.median(more_kept[changed & (hard > 0.8)]))
    return TestResult(
        name="C24 Waves wear weak rock faster",
        passed=on_weak < -0.05 and on_hard > 0.05,
        measured=f"against rock that is all alike, weak coasts keep {on_weak:+.2f} km of crust, hard coasts {on_hard:+.2f} km",
        target="< -0.05, > 0.05",
        elapsed_s=time.perf_counter() - t0,
    )


def load_block(checkpoint: Path, name: str) -> np.ndarray:
    data = checkpoint.read_bytes()
    count = struct.unpack_from("<I", data, 20)[0]
    entries = [struct.unpack_from("<32s2Q", data, 64 + (48 * i)) for i in range(count)]
    offset, size = next(entry[1:] for entry in entries if entry[0].split(b"\0")[0].decode() == name)
    return np.frombuffer(data, np.float32, size // 4, offset).astype(np.float64)


def test_c25_sinking_plates_pull_their_trench() -> TestResult:
    # A plate that sinks pulls its margin toward the sea, up to the speed at which the mantle drag on its two faces carries the weight.
    # Half the weight gives half that speed. The margin must also move that way faster than without the pull.
    t0 = time.perf_counter()
    share = 0.5
    checkpoints = []

    for pull in (0.0, share):
        folder = OUT_ROOT / f"c25_pull_{pull}"

        for old in folder.glob("*.ckpt"):
            old.unlink()

        run_planet(folder.name, [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=100", "--stop-my=8", f"--slab-pull={pull}"])
        checkpoints.append(next(folder.glob("*.ckpt")))

    still, pulled = (load_block(path, "Sphere.Vel").reshape(-1, 4)[:, :3] for path in checkpoints)
    slab = load_block(checkpoints[1], "Sphere.Slab").reshape(-1, 4)
    thickness = load_block(checkpoints[1], "Sphere.Thickness")
    sinks = slab[:, 2] > 0.1
    place = cell_places(6)
    x, y, z = place.T
    sign = np.where(z >= 0.0, 1.0, -1.0)
    a = -1.0 / (sign + z)
    east = np.stack([1.0 + (sign * x * x * a), sign * x * y * a, -sign * x], axis=1)
    north = np.stack([x * y * a, sign + (y * y * a), -y], axis=1)
    pull = (slab[:, :1] * east) + (slab[:, 1:2] * north)
    size = np.linalg.norm(pull, axis=1)
    toward = pull / np.maximum(size, 1.0e-9)[:, None]

    # extra weight of a plate of 1 My, square to a dip of 35 degrees, against the drag of 5e15 Pa s/m
    cooling_m = 2.0 * np.sqrt(8.0e-7 * 3.15576e13 / np.pi)
    weight_pa = 3300.0 * 3.0e-5 * 1300.0 * cooling_m * 9.82 * np.cos(np.radians(35.0))
    age_my = (2.0 * size[sinks] / slab[sinks, 2] / (share * weight_pa / 5.0e15 * 3.15576e10)) ** 2
    near = nearest_four(place)
    sea = np.where(thickness[near] <= 20.0, 1.0, 0.0)
    to_sea = ((place[near] - place[:, None]) * sea[..., None]).sum(axis=1)
    seaward = float(((to_sea * toward).sum(axis=1)[sinks] > 0.0).mean())
    faster = float(np.median(((pulled - still) * toward).sum(axis=1)[sinks]))
    longest = float(np.abs(slab[:, 3]).max())
    return TestResult(
        name="C25 Sinking plates pull their trench",
        passed=sinks.sum() > 50 and age_my.max() < 69.0 and np.median(age_my) > 20.0 and seaward > 0.90 and faster > 2.0 and longest < 1450.0,
        measured=f"{int(sinks.sum())} cells, sea floor of {np.median(age_my):.0f} My (at most {age_my.max():.0f}) from the pull, {100.0 * seaward:.0f} % seaward, {faster:.1f} km/My faster, plate up to {longest:.0f} km",
        target="> 50, 20 to 68, > 90 %, > 2, < 1450",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c26_ridges_make_floor_at_a_steady_rate() -> TestResult:
    # A ridge makes as much floor in each My, so the area younger than 4 My is a quarter of the area younger than 16 My. A ridge
    # that keeps a wide band young has more. New floor also has to exist: a sea that only gets older has none.
    t0 = time.perf_counter()
    folder = OUT_ROOT / "c26_ridges"

    for old in folder.glob("*.ckpt"):
        old.unlink()

    run_planet(folder.name, [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=100", "--stop-my=60"])
    checkpoint = next(folder.glob("*.ckpt"))
    age_my = load_block(checkpoint, "Sphere.OceanState").reshape(-1, 2)[:, 0]
    sea = load_block(checkpoint, "Sphere.Thickness") <= 20.0
    young = float((age_my[sea] < 4.0).mean())
    ratio = young / max(float((age_my[sea] < 16.0).mean()), 1.0e-9)
    return TestResult(
        name="C26 Ridges make floor at a steady rate",
        passed=0.15 < ratio < 0.35 and young > 0.01,
        measured=f"{100.0 * young:.1f} % of the sea floor is younger than 4 My, {ratio:.2f} of the floor younger than 16 My",
        target="> 1 %, 0.15 to 0.35",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c27_dry_land_has_no_trench() -> TestResult:
    # With little water, worn land as thin as a margin stands dry. No plate sinks there, so it may not lie deeper than its crust floats.
    # A trench that has just come up out of the sea takes some My to fill, so cells beside the sea do not count. The sea keeps its trenches.
    t0 = time.perf_counter()
    args = [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=150", "--land-fraction=0.6", "--water-oceans=0.35", "--capture-every-my=50"]
    out_dir = run_planet("c27_dry_trench", args)
    channels = load_channels(out_dir)
    thickness, offset = channels["T"][-1], channels["dynamic_topo"][-1] + channels["flexure_offset"][-1]
    buoyancy = 1.0 - (2800.0 / 3300.0)
    share = np.clip(thickness / 20.0, 0.0, 1.0)
    blend = share * share * (3.0 - (2.0 * share))
    floating = ((1.0 - blend) * (channels["ocean_elev"][-1] + (thickness * buoyancy))) + (blend * (thickness - 36.0) * buoyancy) + offset
    trench = (thickness <= 20.0) & (floating - channels["elevation"][-1] > 0.3)
    dry = floating > load_frames(out_dir)["frames"][-1]["sea_level_km"]
    inland = dry & dry[nearest_four(cell_places(6))].all(axis=1) & (thickness <= 20.0)
    on_land = float((trench & inland).sum()) / max(int(inland.sum()), 1)
    return TestResult(
        name="C27 Dry land has no trench",
        passed=inland.sum() > 200 and trench.sum() > 100 and on_land < 0.01,
        measured=f"{int(trench.sum())} trench cells; {100.0 * on_land:.1f} % of {int(inland.sum())} cells of thin land away from the sea have one",
        target="> 100, < 1 %, > 200",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c28_a_low_sea_keeps_its_mud() -> TestResult:
    # Beside a sea at -3 km, crust of 20 km stands dry, so the mud has to settle on thinner crust, and beside a sea at -3.7 km the shore itself is
    # thin crust. By law half of the worn rock stays at the coast. With no closed basins the other half leaves the crust. The markers count
    # the worn rock on their own.
    t0 = time.perf_counter()
    shares = []

    for water in (0.35, 0.2):
        args = [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=100", "--land-fraction=0.45", f"--water-oceans={water}", "--arc-rate=0", "--drive-hotspots=0",
                "--drive-lips=0", "--capture-every-my=50"]
        out_dir = run_planet(f"c28_low_sea_{round(100 * water)}", args)
        worn = float(load_channels(out_dir)["worn_km"][-1].mean())
        lost = json.loads((out_dir / "summary.json").read_text())["denuded_lost_vol_km3"] / (4.0 * math.pi * k_RadiusKm**2)
        shares.append(lost / worn if worn > 1.0 else 0.0)

    return TestResult(
        name="C28 A low sea keeps its mud",
        passed=all(0.4 < share < 0.65 for share in shares),
        measured=f"of the worn rock {100.0 * shares[0]:.0f} % left the crust with 0.35 oceans, {100.0 * shares[1]:.0f} % with 0.2",
        target="50 % (40 to 65)",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c29_slopes_wear_with_the_rain() -> TestResult:
    # Over a short time the worn rock goes with the rain, and the rain with the sea's share of the planet: here to the third power. The first
    # steps have the rain of Earth, until the first slow update, so the count starts at 4 My.
    t0 = time.perf_counter()
    args = [f"--planet={OUR_PLANET.as_posix()}", "--order=6", "--span-my=8", "--land-fraction=0.45", "--water-oceans=0.2", "--river-wear=0", "--river-valleys=0",
            "--arc-rate=0", "--drive-hotspots=0", "--drive-lips=0", "--capture-every-my=4"]
    even = run_planet("c29_even_rain", args)
    by_sea = run_planet("c29_rain_from_sea", [*args, "--rain-from-sea=3"])
    worn = [float(np.diff(load_channels(folder)["worn_km"][-2:].mean(axis=1))[0]) for folder in (even, by_sea)]
    channels, frames = load_channels(by_sea), load_frames(by_sea)["frames"]
    wet = [float((height < frame["sea_level_km"]).mean()) for height, frame in zip(channels["elevation"], frames)]
    rain = (float(np.mean(wet[-2:])) / 0.71) ** 3
    return TestResult(
        name="C29 Slopes wear with the rain",
        passed=worn[0] > 0.01 and rain < 0.7 and abs((worn[1] / worn[0] / rain) - 1.0) < 0.15,
        measured=f"worn rock {1000.0 * worn[1]:.0f} m of {1000.0 * worn[0]:.0f} m: {worn[1] / worn[0]:.2f}; rain {rain:.2f}",
        target="equal within 15 %",
        elapsed_s=time.perf_counter() - t0,
    )


def load_powers(out_dir: Path) -> dict[str, np.ndarray]:
    # one value per step: solver_steps.csv
    lines = (out_dir / "solver_steps.csv").read_text(encoding="utf-8").splitlines()
    rows = np.array([[float(cell) for cell in line.split(",")] for line in lines[1:]])
    return dict(zip(lines[0].split(","), rows.T))


def test_c30_the_sheet_makes_no_energy() -> TestResult:
    # Rock can only turn the work of a push into heat. What the forces in the sheet take from the flow must be what its strain turns into
    # heat: the first comes from the matrix that the solver uses, the second from the strain alone, as a sum of squares. A dry planet with many
    # blocks has the hardest coasts.
    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    worst = {}
    unpaid = 0.0

    for name, flags in (("earthlike", []), ("dry", ["--water-oceans=0.1"]), ("many blocks", ["--voronoi-cratons=80"])):
        powers = load_powers(run_planet(f"c30_{name.replace(' ', '_')}", [f"--planet={earthlike.as_posix()}", "--order=5", "--span-my=100", "--capture-every-my=100", *flags]))
        worst[name] = float(np.abs((powers["sheet_power"] / powers["strain_power"]) - 1.0).max())
        unpaid = max(unpaid, float(np.abs((powers["push_power"] - powers["drag_power"] - powers["strain_power"]) / powers["push_power"]).max()))

    return TestResult(
        name="C30 The sheet makes no energy",
        passed=max(worst.values()) <= 1.0e-5 and unpaid <= 0.005,
        measured=", ".join(f"{name} {value:.1e}" for name, value in worst.items()) + f" between forces and heat; the push pays all but {unpaid:.1e}",
        target="<= 1e-5 at every step, <= 0.5 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c31_a_turn_costs_no_energy() -> TestResult:
    # A continent that turns as one has no strain, so nothing of the push may turn into heat, at its stepped coast either.
    t0 = time.perf_counter()
    powers = load_powers(run_planet("c31_turn", ["--scene=spin_pole", "--order=5", "--span-my=20", "--capture-every-my=20", "--wear=0"]))
    share = float(np.abs(powers["sheet_power"] / powers["push_power"]).max())
    return TestResult(
        name="C31 A turn costs no energy",
        passed=share <= 3.0e-5 and float(powers["push_power"].min()) > 0.0,
        measured=f"the sheet takes {share:.1e} of the push",
        target="<= 3e-5",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c32_weight_makes_no_energy() -> TestResult:
    # Mountains fall apart under a slow mantle, with nothing that adds or wears crust. Crust of thickness T over T0 holds the height energy
    # K (T - T0)^2, whose slope is the weight that pushes the flow. What the crust loses must be at least the work of the weight. A little more
    # is lost, because moving crust blurs, and less of it on a finer grid.
    t0 = time.perf_counter()
    surplus = []

    # Order 5 steps over 1.4 My. In the first of them the flow outruns the fall of the mountains.
    for order in (6, 7):
        out_dir = run_planet(f"c32_{order}", [f"--planet={OUR_PLANET.as_posix()}", f"--order={order}", "--span-my=20", "--capture-every-my=5", "--wear=0", "--river-wear=0",
                                             "--river-valleys=0", "--wave-wear=0", "--start-thick-spread-km=15", "--drive-hotspots=0", "--drive-lips=0", "--drive-speed=0.1",
                                             "--channel-scale=0", "--arc-rate=0", "--slab-pull=0", "--heat-threshold=1", "--rift-cooldown-my=1000", "--terrane-count=0",
                                             "--dump-solve-step=0", *ALIKE_ROCK])
        meta = json.loads(re.sub(r": -?inf", ": 0", (out_dir / "solve_dump" / "meta.json").read_text(encoding="utf-8")))
        energy = [meta["kg_over_a0"] * float((np.maximum(frame - meta["t0_km"], 0.0) ** 2).sum()) for frame in load_channels(out_dir)["T"]]
        times = [frame["t_my"] for frame in load_frames(out_dir)["frames"]]
        powers = load_powers(out_dir)
        step_my = float(powers["t_my"][1] - powers["t_my"][0])
        weight = powers["push_power"] - powers["mantle_power"]
        work = [step_my * float(weight[(powers["t_my"] >= begin - 1e-3) & (powers["t_my"] < end - 1e-3)].sum()) for begin, end in zip(times, times[1:])]
        surplus.append([(before - after) / done - 1.0 for before, after, done in zip(energy, energy[1:], work)])

    coarse, fine = (float(np.mean(values)) for values in surplus)
    least = min(min(values) for values in surplus)
    return TestResult(
        name="C32 Weight makes no energy",
        passed=least >= 0.0 and fine < coarse and fine <= 0.2,
        measured=f"crust loses {coarse:.0%} (order 6) and {fine:.0%} (order 7) more than the weight does as work, at least {least:.0%}",
        target=">= 0 %, less on the finer grid, <= 20 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c33_every_number_is_finite() -> TestResult:
    # A nearly dry planet has bare sea floor in the open air: cells with no crust to divide by.
    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    channels = load_channels(run_planet("c33_dry", [f"--planet={earthlike.as_posix()}", "--order=5", "--span-my=100", "--capture-every-my=10", "--water-oceans=0.1"]))
    bad = {name: int((~np.isfinite(values)).sum()) for name, values in channels.items()}
    bad = {name: count for name, count in bad.items() if count > 0}
    bare = float((channels["T"][-1] <= 0.0).mean())
    return TestResult(
        name="C33 Every number is finite",
        passed=not bad and bare > 0.01 and len(channels) >= 20,
        measured=f"{sum(bad.values())} bad values in {len(channels)} fields {bad or ''}, {bare:.0%} of the planet has no crust",
        target="0, > 1 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c34_mud_stays_at_home() -> TestResult:
    # Drowned plateaus stand alone in the ocean. They have room for mud but no land that sheds it, so none may come to them from the coasts.
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components

    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    out_dir = run_planet("c34", [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=6", "--span-my=50", "--capture-every-my=10", "--hotspot-scale=0", "--terrane-count=12"])
    channels, frames = load_channels(out_dir), load_frames(out_dir)["frames"]
    near = nearest_four(cell_places(6))
    alone, coast, cells = 0.0, 0.0, 0

    for frame in range(1, len(frames)):
        thick = channels["T"][frame]
        height = channels["elevation"][frame] - frames[frame]["sea_level_km"]
        mud = channels["cool_clastic_km"][frame] + channels["warm_carbonate_km"][frame]
        crust = (thick > 20.0) | (height > 0.0)
        here, side = np.nonzero(crust[near] & crust[:, None])
        links = coo_matrix((np.ones(len(here)), (here, near[here, side])), (len(thick), len(thick)))
        piece = connected_components(links, directed=False)[1]
        has_land = np.bincount(piece, height > 0.0) > 0
        bare = crust & ~has_land[piece]
        cells += int(bare.sum())
        alone += float(mud[bare].sum())
        coast += float(mud[crust & has_land[piece]].mean())

    alone /= max(cells, 1)
    coast /= len(frames) - 1
    return TestResult(
        name="C34 Mud stays at home",
        passed=cells >= 50 and alone <= 0.5 and coast >= 0.2,
        measured=f"{alone:.2f} km of mud on {cells} cells of plateaus without land, {coast:.2f} km on crust with land",
        target="<= 0.5 km, >= 50 cells, >= 0.2 km",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c35_a_shelf_has_no_trench() -> TestResult:
    # Only sea floor bends down under a continent. Where a shelf is a little thinner than a margin, with thick crust on all sides, the ground
    # must not fall. Beside thin sea floor the trenches stay.
    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    out_dir = run_planet("c35", [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=6", "--span-my=100", "--capture-every-my=20"])
    channels = load_channels(out_dir)
    near = nearest_four(cell_places(6))
    shelf, coast = [], []

    for frame in range(1, len(channels["T"])):
        thickness = channels["T"][frame]
        offset = channels["flexure_offset"][frame] + channels["dynamic_topo"][frame]
        thick = thickness > 21.0
        buoyancy = float(np.median((channels["elevation"][frame] - offset)[thick] / (thickness[thick] - 36.0)))
        share = np.clip(thickness / 20.0, 0.0, 1.0)
        blend = share * share * (3.0 - (2.0 * share))
        floating = ((1.0 - blend) * (channels["ocean_elev"][frame] + (thickness * buoyancy))) + (blend * (thickness - 36.0) * buoyancy) + offset
        trench = np.where(thickness <= 20.0, floating - channels["elevation"][frame], 0.0)
        sides = thickness[near]
        margin = (thickness <= 20.0) & (sides > 20.0).any(axis=1)
        shelf.append(trench[margin & (sides > 16.0).all(axis=1) & (thickness > 16.0)])
        coast.append(trench[margin & (sides < 5.0).any(axis=1)])

    shelf, coast = np.concatenate(shelf), np.concatenate(coast)
    return TestResult(
        name="C35 A shelf has no trench",
        passed=len(shelf) >= 50 and float(shelf.mean()) <= 0.3 and float(np.percentile(coast, 90)) >= 1.0,
        measured=f"{shelf.mean():.2f} km on {len(shelf)} cells of thin shelf, deepest tenth of {len(coast)} coast cells from {np.percentile(coast, 90):.2f} km",
        target="<= 0.3 km, >= 50 cells, >= 1 km",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c36_a_crack_softens_its_own_crust() -> TestResult:
    # In the first 2 My crust hardly leaves its cell, so the damage of a cell is the sum of its own opening. Crust that never opened
    # has none. No crack line, which sets damage by hand.
    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    out_dir = run_planet("c36", [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=7", "--span-my=2", "--capture-every-my=0.2", "--rift-crack=0"])
    channels = load_channels(out_dir)
    times = [frame["t_my"] for frame in load_frames(out_dir)["frames"]]
    opening = channels["vel_div"].astype(np.float64)
    own = np.zeros(opening.shape[1])

    for frame in range(1, len(times)):
        # the first frame has no flow yet
        rate = 0.5 * (opening[frame] + opening[frame - 1]) if frame > 1 else opening[1]
        own = np.maximum(own + ((times[frame] - times[frame - 1]) * rate), 0.0)

    crust = (channels["T"][0] > 20.0) & (channels["T"][-1] > 20.0)
    damage = channels["damage"][-1][crust] / channels["T"][-1][crust]
    own = own[crust]
    opened = own > 0.01
    ratio = float((damage * own)[opened].sum() / (own[opened] ** 2).sum())
    stray = float(damage[own <= 1e-4].sum() / damage.sum())
    alike = float(np.corrcoef(damage, own)[0, 1])
    return TestResult(
        name="C36 A crack softens its own crust",
        passed=abs(ratio - 1.0) <= 0.1 and stray <= 0.02 and alike >= 0.97 and int(opened.sum()) >= 1000,
        measured=f"{opened.sum()} cells opened, damage / own opening {ratio:.3f}, correlation {alike:.3f}, {stray:.1%} of the damage where nothing opened",
        target=">= 1000, 1 +- 0.1, >= 0.97, <= 2 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c37_trench_mud_lifts_the_coast() -> TestResult:
    # Rivers bring mud to the sea floor, the floor carries it to the trenches, and there it comes back up under the coast, more at some
    # coasts than at others. It is mud that went down before, so no more than all of it, and the books close. Without wear there is no
    # mud, and the planet stays the same. Every coast may have a trench here, because few start in so short a run (C38).
    from scipy.spatial import cKDTree

    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    radius_km = 6371.0

    def run(name: str, scrape: float, extra: list[str]) -> tuple[dict[str, np.ndarray], dict]:
        for old in (OUT_ROOT / name).glob("*.ckpt"):
            old.unlink()

        out_dir = run_planet(name, [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=6", "--span-my=20", "--capture-every-my=20", "--checkpoint-every-my=20",
                                    "--quiet-coast=0", f"--trench-scrape={scrape}", *extra])
        return load_channels(out_dir), json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))

    dry = ["--wear=0", "--river-wear=0", "--river-valleys=0", "--wave-wear=0"]
    (plain, plain_sum), (scraped, scraped_sum) = run("c37_off", 0.0, []), run("c37_on", 1.0, [])
    (still, _), (also_still, _) = run("c37_dry_off", 0.0, dry), run("c37_dry_on", 1.0, dry)

    place = cell_places(6)
    thick = plain["T"][-1]
    near = nearest_four(place)
    edge = (thick > 20.0) & (thick[near] < 20.0).any(axis=1)
    from_coast_km = cKDTree(place[edge]).query(place)[0] * radius_km
    gained = np.maximum(scraped["T"][-1] - thick, 0.0)
    gained[thick <= 20.0] = 0.0
    middle_km = float((gained * from_coast_km).sum() / gained.sum())
    # speed, distance from the coast, distance of the volcanoes, mud per My and length of trench
    trench = load_block(next((OUT_ROOT / "c37_on").glob("*.ckpt")), "Sphere.ArcB").reshape(-1, 4)
    taken = np.sort(trench[(trench[:, 0] > 0.0) & (trench[:, 1] < 75.0), 3])
    top_share = float(taken[-(len(taken) // 10):].sum() / max(taken.sum(), 1e-9))
    back = (plain_sum["subducted_vol_km3"] - scraped_sum["subducted_vol_km3"]) / scraped_sum["denuded_lost_vol_km3"]
    ledger = scraped_sum["ledger_rel_err"]
    same = all(np.array_equal(still[name], also_still[name], equal_nan=True) for name in ("T", "elevation", "mafic"))
    return TestResult(
        name="C37 Trench mud lifts the coast",
        passed=0.02 <= back <= 1.0 and middle_km <= 300.0 and top_share >= 0.3 and ledger <= 1e-6 and same,
        measured=f"{back:.0%} of the lost mud comes back, {middle_km:.0f} km from the edge, {top_share:.0%} of it goes to a tenth of the trenches, books to {ledger:.1e}, without mud {'the same planet' if same else 'ANOTHER planet'}",
        target="2 to 100 %, <= 300 km, >= 30 %, <= 1e-6, the same",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c38_a_quiet_coast_needs_a_push() -> TestResult:
    # Sea floor that never sank is hard to break. So fewer coasts have a trench, but there are some. A trench that has started goes on
    # with less push than it took to start, and a coast without a sinking plate has no trench and no volcanoes.
    t0 = time.perf_counter()
    extra = 40.0
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"
    near = nearest_four(cell_places(6))

    def coasts(name: str, quiet: float) -> tuple[np.ndarray, np.ndarray]:
        for old in (OUT_ROOT / name).glob("*.ckpt"):
            old.unlink()

        run_planet(name, [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=6", "--span-my=60", "--capture-every-my=60", "--checkpoint-every-my=60", f"--quiet-coast={quiet}"])
        checkpoint = next((OUT_ROOT / name).glob("*.ckpt"))
        thickness = load_block(checkpoint, "Sphere.Thickness")
        edge = (thickness > 20.0) & (thickness[near] < 9.0).any(axis=1)
        push = load_block(checkpoint, "Sphere.OceanState").reshape(-1, 2)[edge, 0]
        return push, np.abs(load_block(checkpoint, "Sphere.Slab").reshape(-1, 4)[edge, 3])

    (easy, _), (hard, slab) = coasts("c38_easy", 0.0), coasts("c38_hard", extra)
    before, after = float((easy > 12.0).mean()), float((hard > 12.0).mean())
    sinks = hard > 12.0
    slow = float((hard[sinks] < 12.0 + extra).mean())
    # a coast that started or moved in the last step may not match yet
    stray = float((sinks & (slab <= 0.0)).mean())
    return TestResult(
        name="C38 A quiet coast needs a push",
        passed=0.05 <= after <= 0.8 * before and slow >= 0.3 and stray <= 0.01,
        measured=f"a plate sinks under {before:.0%} of the coasts without, {after:.0%} with; {slow:.0%} of them go on with less push than a start needs, {stray:.1%} sink with no plate",
        target="5 % to 0.8 of before, >= 30 %, <= 1 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c39_arcs_rest_and_flare_up() -> TestResult:
    # The same lava, in fewer places: a third of the arcs flares up, the rest sleeps. So the arc lava covers much less land, lies
    # thicker there, and its volume stays about the same (one planet has more or less luck).
    t0 = time.perf_counter()
    earthlike = REPO_ROOT / "applications" / "PlanetGen" / "descriptor" / "worlds" / "earthlike.json"

    def arc_lava(name: str, pauses: float) -> np.ndarray:
        out_dir = run_planet(name, [f"--planet={earthlike.as_posix()}", "--seed=7177", "--order=6", "--span-my=40", "--capture-every-my=40", "--drive-hotspots=0", "--quiet-coast=0", f"--arc-pauses={pauses}"])
        channels = load_channels(out_dir)
        return np.where(channels["T"][-1] > 20.0, channels["volc"][-1] - channels["lip"][-1], 0.0)

    even, uneven = arc_lava("c39_even", 0.0), arc_lava("c39_uneven", 1.0)
    covered = float((uneven > 1.0).sum() / (even > 1.0).sum())
    thicker = float(np.percentile(uneven[uneven > 1.0], 90) / np.percentile(even[even > 1.0], 90))
    volume = float(uneven[uneven > 0.1].sum() / even[even > 0.1].sum())
    return TestResult(
        name="C39 Arcs rest and flare up",
        passed=covered <= 0.85 and thicker >= 1.2 and 0.5 <= volume <= 1.6,
        measured=f"lava over 1 km on {covered:.2f} of the cells, {thicker:.2f} times as thick, {volume:.2f} of the volume",
        target="<= 0.85, >= 1.2, 0.5 to 1.6",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c40_no_wear_wears_nothing() -> TestResult:
    # With the wear at 0 the crust keeps its rock, so rivers and waves must not count any as worn either.
    t0 = time.perf_counter()

    def worn(name: str, wear: float) -> float:
        out_dir = run_planet(name, [f"--planet={OUR_PLANET.as_posix()}", "--order=5", "--span-my=20", "--capture-every-my=20", "--river-wear=0.25", "--wave-wear=1", f"--wear={wear}"])
        return float(load_channels(out_dir)["worn_km"][-1].max())

    none, some = worn("c40_none", 0.0), worn("c40_some", 0.25)
    return TestResult(
        name="C40 No wear wears nothing",
        passed=none == 0.0 and some >= 1.0,
        measured=f"most rock worn off a cell: {none:.2f} km, {some:.2f} km with wear",
        target="0, >= 1 km",
        elapsed_s=time.perf_counter() - t0,
    )


def test_c41_the_solver_can_be_dumped() -> TestResult:
    # --dump-groups adds passes between those of the solver, so a change of the solver can break it unseen.
    t0 = time.perf_counter()
    groups = OUT_ROOT / "c41_groups"
    out_dir = run_planet("c41_dumped", ["--order=5", "--span-my=1", "--capture-every-my=1", f"--dump-groups={groups.as_posix()}"])
    plain_dir = run_planet("c41_plain", ["--order=5", "--span-my=1", "--capture-every-my=1"])
    copies = len(list(groups.glob("after_init/Sphere.Dbg.*")))
    same = np.array_equal(load_channels(out_dir)["T"][-1], load_channels(plain_dir)["T"][-1])
    return TestResult(
        name="C41 The solver can be dumped",
        passed=copies == 5 and same,
        measured=f"{copies} copies of a level of the V-cycle, the planet is {'the same' if same else 'another one'}",
        target="5, the same",
        elapsed_s=time.perf_counter() - t0,
    )


def nested_places(order: int) -> tuple[np.ndarray, np.ndarray]:
    # column and row in its face of each cell, from the bits of the nested number
    cell = np.arange(1 << (2 * order))
    column, row = np.zeros_like(cell), np.zeros_like(cell)

    for bit in range(order):
        column |= ((cell >> (2 * bit)) & 1) << bit
        row |= ((cell >> ((2 * bit) + 1)) & 1) << bit

    return column, row


def cell_places(order: int) -> np.ndarray:
    from astropy_healpix import HEALPix

    lon, lat = (angle.to_value("rad") for angle in HEALPix(1 << order, "nested").healpix_to_lonlat(np.arange(12 << (2 * order))))
    return np.stack([np.cos(lat) * np.cos(lon), np.cos(lat) * np.sin(lon), np.sin(lat)], axis=1)


def nearest_four(place: np.ndarray) -> np.ndarray:
    from scipy.spatial import cKDTree

    return cKDTree(place).query(place, k=5)[1][:, 1:]

def main() -> int:
    if not EXE_PATH.exists():
        print(f"ERROR: PlanetContinuumSphere.exe not found at {EXE_PATH}", file=sys.stderr)
        return 1

    tests = [test_c1_crust_is_booked, test_c2_water_is_constant, test_c3_a_continent_turns_as_one, test_c4_direct_assembly_matches_probes, test_c5_steep_land_wears,
             test_c6_wear_takes_old_cracks, test_c7_wear_takes_shelf_rock,
             test_c8_squeezed_crust_rises, test_c9_ages_of_land_and_heat, test_c10_saving_changes_nothing, test_c11_terranes_are_pieces_of_crust,
             test_c12_a_checkpoint_goes_on, test_c13_a_new_order_keeps_the_planet,
             test_c14_desert_time_matches_the_frames, test_c15_the_lower_crust_heats_and_cools, test_c16_cold_crust_does_not_flow, test_c17_lava_makes_cones,
             test_c18_rock_has_weight_and_strength, test_c19_heavy_roots_sink, test_c20_sediment_is_no_basalt,
             test_c21_volcanoes_stand_in_groups,
             test_c22_hotspots_erupt_once,
             test_c23_waves_cut_coasts_to_the_wave_base,
             test_c24_waves_wear_weak_rock_faster,
             test_c25_sinking_plates_pull_their_trench,
             test_c26_ridges_make_floor_at_a_steady_rate, test_c27_dry_land_has_no_trench, test_c28_a_low_sea_keeps_its_mud, test_c29_slopes_wear_with_the_rain,
             test_c30_the_sheet_makes_no_energy, test_c31_a_turn_costs_no_energy, test_c32_weight_makes_no_energy, test_c33_every_number_is_finite, test_c34_mud_stays_at_home, test_c35_a_shelf_has_no_trench,
             test_c36_a_crack_softens_its_own_crust, test_c37_trench_mud_lifts_the_coast, test_c38_a_quiet_coast_needs_a_push, test_c39_arcs_rest_and_flare_up,
             test_c40_no_wear_wears_nothing, test_c41_the_solver_can_be_dumped]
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
