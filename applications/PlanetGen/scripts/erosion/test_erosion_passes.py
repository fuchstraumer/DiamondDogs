"""Physics tests (T1 to T48, T9 is gone) for PlanetErosionPatch.

Runs each synthetic patch test against analytic/reference answers, prints a
pass/fail summary table, and exits 0 if every test passes or 1 otherwise.
"""

from __future__ import annotations

import heapq
import json
import math
import os
import re
import subprocess
import sys
import time
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

import fastscapelib as fs
import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import synthetic_patches as sp  # noqa: E402

REPO_ROOT = SCRIPT_DIR.parents[3]
RELEASE_DIR = REPO_ROOT / "build" / "ninja-clang-cl" / "applications" / "PlanetGen" / "Release"
EXE_PATH = Path(os.environ.get("EROSION_EXE", RELEASE_DIR / "PlanetErosionPatch.exe"))
OUT_ROOT = REPO_ROOT / "build" / "planetgen_captures" / "2026-12-20" / "synth_tests"

# A run with one of these in its output fails, also with exit code 0.
VALIDATION_MESSAGE = re.compile(r"Validation Error|VUID|\bLM\d{3}\b")

# How many tests run at the same time. Each one is a small GPU process.
k_ParallelTests = 4

# The rock contrast of the tests that compute a wear from the strength of a rock. Any value will do, but the run and the test need the same.
k_TestContrast = 1.8

# Loose sediment in the rebound (ErosionRebound.cpp), kg per m3.
k_SedimentKgPerM3 = 2200.0


@dataclass
class TestResult:
    name: str
    passed: bool
    measured: str
    target: str
    elapsed_s: float
    note: str = ""


def run_patch(test_name: str, extra_args: list[str], patch_dir: Path, out_dir: Path) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [
        str(EXE_PATH),
        f"--patch-dir={patch_dir}",
        f"--out={out_dir}",
        *extra_args,
    ]
    env = os.environ.copy()
    env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"
    proc = subprocess.run(
        cmd,
        cwd=str(EXE_PATH.parent),
        env=env,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"{test_name}: PlanetErosionPatch exited {proc.returncode}\n"
            f"CMD: {' '.join(cmd)}\nSTDOUT:\n{proc.stdout[-2000:]}\nSTDERR:\n{proc.stderr[-2000:]}"
        )
    messages = [line for line in (proc.stdout + proc.stderr).splitlines() if VALIDATION_MESSAGE.search(line)]
    if messages:
        raise RuntimeError(f"{test_name}: {len(messages)} validation messages, the first: {messages[0]}")
    return out_dir


def load_audit(out_dir: Path) -> dict:
    return json.loads((out_dir / "audit.json").read_text(encoding="utf-8"))


def load_world(out_dir: Path) -> dict:
    """The numbers of the planet that the run used."""
    return json.loads((out_dir / "run.json").read_text(encoding="utf-8"))["world"]


def pass_totals(out_dir: Path, pass_name: str) -> dict:
    totals = {entry["pass"]: entry["totals_m3"] for entry in load_audit(out_dir)["passes"]}

    if pass_name not in totals:
        raise RuntimeError(f"the {pass_name} pass did not run")

    return totals[pass_name]


def audit_pass_breaks(audit: dict, pass_name: str) -> int:
    passes = audit.get("passes", [])
    if isinstance(passes, list):
        for entry in passes:
            if str(entry.get("pass", "")).lower() == pass_name.lower():
                return int(entry.get("breaks", -1))
    breaks = audit.get("breaks", {})
    if isinstance(breaks, dict):
        for k, v in breaks.items():
            if k.lower() == pass_name.lower():
                return int(v)
    return -1


def compute_slope(h: np.ndarray, dx: float) -> np.ndarray:
    gy, gx = np.gradient(h.astype(np.float64), dx)
    return np.hypot(gx, gy)


def compute_steepest_slope(h: np.ndarray, dx: float) -> np.ndarray:
    """Maximum D8 downhill slope magnitude for each pixel."""
    h64 = h.astype(np.float64)
    ny, nx = h64.shape
    max_s = np.zeros_like(h64)
    for dy in (-1, 0, 1):
        for dx_i in (-1, 0, 1):
            if dy == 0 and dx_i == 0:
                continue
            dist = math.hypot(dx_i, dy) * dx
            sy0 = max(0, -dy)
            sy1 = ny - max(0, dy)
            sx0 = max(0, -dx_i)
            sx1 = nx - max(0, dx_i)
            diff = (h64[sy0:sy1, sx0:sx1] - h64[sy0 + dy : sy1 + dy, sx0 + dx_i : sx1 + dx_i]) / dist
            max_s[sy0:sy1, sx0:sx1] = np.maximum(max_s[sy0:sy1, sx0:sx1], diff)
    return max_s


def test_t1_drainage_area() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 128, 128, 1000.0
    base = OUT_ROOT / "t1_drainage_area"
    # z(x, y) = 10 + 0.01 * x (in meters if slope is 0.01 m/m -> 10 m per 1000 m px)
    start_m = sp.tilted_plane(ny, nx, base_m=10.0, slope_x=0.01 * dx)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    out_dir = run_patch(
        "T1",
        ["--layers=lakes", "--steps=1", "--perturb-m=0", "--area-passes=32", "--mfd-p=0"],
        patch_dir,
        base / "out",
    )
    area = np.load(out_dir / "area_m2.npy").astype(np.float64)
    y_slice = slice(32, 97)
    x_idx = np.arange(10, 119, dtype=np.float64)
    expected = (nx - 1 - x_idx) * (dx * dx)
    expected_2d = np.broadcast_to(expected[None, :], (y_slice.stop - y_slice.start, x_idx.size))
    actual_2d = area[y_slice, 10:119]
    rel_err = np.abs(actual_2d - expected_2d) / np.maximum(expected_2d, dx * dx)
    max_rel = float(rel_err.max())
    mean_rel = float(rel_err.mean())
    passed = max_rel <= 0.01
    return TestResult(
        name="T1 Drainage Area",
        passed=passed,
        measured=f"max_rel={max_rel*100:.3f}% mean_rel={mean_rel*100:.3f}%",
        target="<= 1.0% vs (W-1-x)*dx^2",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t2_depression_fill() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 128, 128, 1000.0
    base = OUT_ROOT / "t2_depression_fill"
    start_m = sp.pitted_plane(ny, nx, base_m=100.0, slope_x=0.005 * dx, pit_depth_m=50.0, pit_radius_px=10.0)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    out_dir = run_patch(
        "T2",
        ["--layers=lakes", "--steps=1", "--perturb-m=0", "--fill-passes=16"],
        patch_dir,
        base / "out",
    )
    water_gpu = np.load(out_dir / "lake_depth_m.npy").astype(np.float64)

    # Reference via fastscapelib PFloodSinkResolver on the same grid
    grid = fs.RasterGrid([ny, nx], [dx, dx], fs.NodeStatus.FIXED_VALUE)
    fg = fs.FlowGraph(grid, [fs.PFloodSinkResolver(), fs.SingleFlowRouter()])
    filled_ref = fg.update_routes(start_m.astype(np.float64))
    water_ref = np.maximum(filled_ref - start_m.astype(np.float64), 0.0)

    # Compare on pit floor (where reference has significant water)
    pit_mask = water_ref > 1.0
    diff = water_gpu[pit_mask] - water_ref[pit_mask]
    rms = float(np.sqrt(np.mean(diff * diff))) if pit_mask.any() else float("nan")
    max_abs = float(np.max(np.abs(diff))) if pit_mask.any() else float("nan")
    passed = bool(pit_mask.any()) and rms <= 1.0
    return TestResult(
        name="T2 Depression Fill",
        passed=passed,
        measured=f"rms={rms:.3f} m max={max_abs:.3f} m (n={int(pit_mask.sum())})",
        target="RMS <= 1.0 m vs PFlood",
        elapsed_s=time.perf_counter() - t0,
    )


def _run_t3_steady_state(subdir: str, deposition_g: float, u_rate: float, stream_n: float) -> tuple[float, float, int, float, Path]:
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / subdir
    base_k = 2.0e-6
    start_m, uplift, k_mult, precip = sp.block_uplift(
        ny, nx, base_m=10.0, uplift_rate=u_rate, k_mult_val=1.0, precip_val=1.0, border_px=1
    )
    patch_dir = sp.write_patch(
        base / "patch",
        start_m,
        dx_m=dx,
        uplift_m_yr=uplift,
        k_mult=k_mult,
        precip=precip,
    )
    out_dir = run_patch(
        "T3",
        [
            "--layers=uplift,fluvial,lakes",
            f"--deposition-g={deposition_g}",
            f"--stream-n={stream_n}",
            "--channel-head-c-m2=0",
            "--channel-head-km2=0",
            # the analytic law has no headwaters inside a cell, and no frost that weakens high ground
            "--headwater-m=0",
            "--frost-k=0",
            f"--base-k={base_k}",
            "--steps=400",
            "--dt-yr=15000",
            "--perturb-m=2.0",
            "--audit",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    area = np.load(out_dir / "area_m2.npy").astype(np.float64)
    audit = load_audit(out_dir)
    total_breaks = int(audit.get("total_breaks", -1))

    slope = compute_steepest_slope(h, dx)
    interior = np.zeros((ny, nx), dtype=bool)
    interior[2 : ny - 2, 2 : nx - 2] = True
    chan = interior & (area >= 4.0e6) & (slope > 1.0e-6)
    ksn = slope[chan] * np.sqrt(area[chan])
    ksn_mean = float(np.mean(ksn)) if chan.any() else float("nan")
    theta = float(-np.polyfit(np.log10(area[chan]), np.log10(slope[chan]), 1)[0]) if chan.sum() > 10 else float("nan")
    return ksn_mean, theta, total_breaks, float(chan.sum()), out_dir


def test_t3_stream_power() -> TestResult:
    t0 = time.perf_counter()
    ksn_mean, theta, total_breaks, n_chan, _ = _run_t3_steady_state("t3_stream_power", 0.0, 1.0e-3, 1.0)
    target_ksn = 500.0
    rel_err = abs(ksn_mean - target_ksn) / target_ksn
    passed = (total_breaks == 0) and (rel_err <= 0.15) and (0.35 <= theta <= 0.65)
    return TestResult(
        name="T3 Stream Power",
        passed=passed,
        measured=f"ksn={ksn_mean:.1f} ({rel_err*100:.1f}%) theta={theta:.3f} breaks={total_breaks} n={int(n_chan)}",
        target="ksn=500+-15%, theta in [0.35,0.65], breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t48_steepness_power() -> TestResult:
    # E = K s (s / 250 m)^(n - 1), with s = sqrt(area) x slope. At steady state E = U, so s = 250 (U / (250 K))^(1 / n): four times the
    # uplift gives a river that is twice as steep with n = 2, not four times. A wall must wear back the same way with short and long steps.
    t0 = time.perf_counter()
    n_power, base_k, steepness, breaks = 2.0, 2.0e-6, [], 0
    for name, u_rate in (("low", 0.5e-3), ("high", 2.0e-3)):
        value, theta, bad, _, _ = _run_t3_steady_state(f"t48_{name}", 0.0, u_rate, n_power)
        steepness.append(value / (250.0 * (u_rate / (250.0 * base_k)) ** (1.0 / n_power)))
        breaks += bad
    n, dx = 128, 625.0
    start_m = np.where(np.arange(n)[None, :] * dx < 20000.0, 10.0, 1500.0) + (0.5 * np.arange(n)[None, :]) + np.zeros((n, n))
    patch_dir = sp.write_patch(OUT_ROOT / "t48_wall" / "patch", start_m.astype(np.float32), dx_m=dx)
    lost = []
    for steps, dt in ((75, 20000), (300, 5000), (1500, 1000)):
        out_dir = run_patch("T48 wall", ["--layers=uplift,fluvial,lakes", f"--stream-n={n_power}", "--base-k=1e-6", "--deposition-g=0", "--perturb-m=5", f"--steps={steps}", f"--dt-yr={dt}"],
                            patch_dir, OUT_ROOT / "t48_wall" / f"dt_{dt}")
        lost.append(float(np.load(out_dir / "wear_m.npy")[8:-8].mean()))
    coarse, middle = lost[0] / lost[2], lost[1] / lost[2]
    return TestResult(
        name="T48 Steepness power",
        passed=breaks == 0 and all(abs(v - 1.0) <= 0.15 for v in steepness) and abs(coarse - 1.0) <= 0.15 and abs(middle - 1.0) <= 0.08,
        measured=f"steepness against the law {steepness[0]:.2f} and {steepness[1]:.2f}, wall wear with steps of 20 and 5 ky against 1 ky {coarse:.2f} and {middle:.2f} ({lost[2]:.0f} m), breaks={breaks}",
        target="1 +- 0.15, 1 +- 0.15 and 0.08, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t11_sediment_steady_state() -> TestResult:
    """S1 (Yuan et al. 2019) on the T3 patch with G = 1. At steady state E - D = U and D = G Qs / Q = G U, so the river
    must cut (1 + G) U. The river cuts more than it drops, so it runs on bare rock and cuts at K, not at the 4 K of loose
    sediment: ksn = (1 + G) U / K = 1000. Before the rock refill it was 250: each step turned rock into sediment.
    The Transport ledger must close (deposit <= fluvial and lateral cut, each step)."""
    t0 = time.perf_counter()
    g = 1.0
    ksn_mean, theta, total_breaks, n_chan, out_dir = _run_t3_steady_state("t11_sediment", g, 1.0e-3, 1.0)
    target_ksn = 500.0 * (1.0 + g)
    rel_err = abs(ksn_mean - target_ksn) / target_ksn
    transport_breaks = audit_pass_breaks(load_audit(out_dir), "Transport")
    passed = total_breaks == 0 and transport_breaks == 0 and rel_err <= 0.15 and 0.35 <= theta <= 0.65
    return TestResult(
        name="T11 Sediment S1 (G=1)",
        passed=passed,
        measured=f"ksn={ksn_mean:.1f} ({rel_err*100:.1f}%) theta={theta:.3f} breaks={total_breaks} n={int(n_chan)}",
        target="ksn=(1+G)U/K=1000+-15%, theta ok, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t4_diffusion_parabola() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / "t4_diffusion"
    u_rate = 1.0e-3
    diff_d = 200.0
    start_m, uplift = sp.ridge_1d(ny, nx, base_m=0.0, uplift_rate=u_rate, border_x=1)
    # Diffusion has zero flux across the patch border, so the fixed-height boundary is a ring of ocean cells just
    # inside it (ocean neighbours are sinks at sea level 0).
    ring = np.zeros((ny, nx), dtype=bool)
    ring[1, 1:-1] = ring[-2, 1:-1] = ring[1:-1, 1] = ring[1:-1, -2] = True
    ocean_base = np.where(ring, np.float32(0.0), sp.LAND_OCEAN_BASE_SENTINEL).astype(np.float32)
    start_m = np.where(ring, np.float32(0.0), start_m).astype(np.float32)
    uplift = np.where(ring, np.float32(0.0), uplift).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=uplift, ocean_base_m=ocean_base)
    out_dir = run_patch(
        "T4",
        [
            "--layers=uplift,diffuse,lakes",
            "--soil-rate=0",
            f"--diffusivity={diff_d}",
            # A steep threshold keeps the Roering factor near 1, so the linear Poisson solution stays the reference.
            "--talus-deg=80",
            "--steps=400",
            "--dt-yr=25000",
            "--perturb-m=0",
        ],
        patch_dir,
        base / "out",
    )
    h_all = np.load(out_dir / "height_m.npy").astype(np.float64)
    # The ocean ring (rows and columns 1 and n-2) is the Dirichlet boundary, so the analytic steady state is the 2D
    # Poisson solution -D * laplacian(h) = U on [0, a]^2 between the rings. Compare inside the ring, ring included.
    h = h_all[1:-1, 1:-1]
    border_h = 0.0
    ny, nx = h.shape
    a = (nx - 1) * dx
    y_idx, x_idx = np.indices((ny, nx), dtype=np.float64)
    x_m, y_m = x_idx * dx, y_idx * dx
    analytic = np.full((ny, nx), border_h, dtype=np.float64)
    for m in range(1, 80, 2):
        coef = 4.0 * u_rate * a * a / (diff_d * (m * math.pi) ** 3)
        cosh_term = np.cosh(m * math.pi * (y_m - a * 0.5) / a) / np.cosh(m * math.pi * 0.5)
        analytic += coef * (1.0 - cosh_term) * np.sin(m * math.pi * x_m / a)
    analytic[0, :] = analytic[-1, :] = analytic[:, 0] = analytic[:, -1] = border_h
    peak = float(analytic.max() - border_h)
    rms = float(np.sqrt(np.mean((h - analytic) ** 2)))
    rms_pct = rms / peak
    passed = rms_pct <= 0.05
    return TestResult(
        name="T4 Diffusion (2D)",
        passed=passed,
        measured=f"rms={rms:.1f} m ({rms_pct*100:.2f}% of peak {peak:.0f} m), h_mid={h[ny // 2, nx // 2]:.0f} m",
        target="RMS <= 5.0% of 2D Poisson peak",
        elapsed_s=time.perf_counter() - t0,
    )


def _roering_profile(dist_from_divide_m: np.ndarray, u_rate: float, diff_d: float, sc: float) -> np.ndarray:
    """Steady 1-D Roering 1999 hillslope below its divide (z <= 0 at the divide distance d >= 0)."""
    a = np.sqrt(1.0 + (2.0 * u_rate * dist_from_divide_m / (diff_d * sc)) ** 2)
    return (diff_d * sc * sc / (2.0 * u_rate)) * (np.log((a + 1.0) * 0.5) - a + 1.0)


def _t12_case(subdir: str, nx: int, e_star: float, from_analytic: bool, steps: int, dt_yr: float) -> tuple[float, float, int]:
    ny, dx = 10, 1000.0
    u_rate, sc = 1.0e-3, 0.8
    # Column 1 is ocean (the fixed base at 0 m), columns 2..nx-2 are land, and the border column nx-1 has zero flux:
    # the divide is the face between columns nx-2 and nx-1.
    length = (nx - 2.5) * dx
    diff_d = 2.0 * u_rate * length / (e_star * sc)
    x_m = (np.arange(nx, dtype=np.float64) - 1.0) * dx
    relief = -float(_roering_profile(np.array([length]), u_rate, diff_d, sc)[0])
    analytic_row = relief + _roering_profile(length - x_m, u_rate, diff_d, sc)
    ocean = np.zeros((ny, nx), dtype=bool)
    ocean[:, 1] = True
    land = np.zeros((ny, nx), dtype=bool)
    land[1:-1, 2:-1] = True
    start_row = analytic_row if from_analytic else np.zeros(nx)
    start_m = np.where(land, np.tile(start_row, (ny, 1)), 0.0).astype(np.float32)
    uplift = np.where(land, u_rate, 0.0).astype(np.float32)
    ocean_base = np.where(ocean, np.float32(0.0), sp.LAND_OCEAN_BASE_SENTINEL).astype(np.float32)
    base = OUT_ROOT / "t12_roering" / subdir
    # A hot sea level keeps the frost band (near -2 C, which raises D and lowers S_c) above the profile.
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=uplift, ocean_base_m=ocean_base,
                               sea_level_temp_c=200.0)
    out_dir = run_patch(
        "T12",
        [
            "--layers=uplift,diffuse,lakes",
            "--soil-rate=0",
            f"--diffusivity={diff_d}",
            f"--talus-deg={math.degrees(math.atan(sc))}",
            f"--steps={steps}",
            f"--dt-yr={dt_yr}",
            "--perturb-m=0",
            "--audit",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    rows = h[1:-1, 2:-1]
    rms = float(np.sqrt(np.mean((rows - analytic_row[2:-1]) ** 2)))
    breaks = audit_pass_breaks(load_audit(out_dir), "Diffuse")
    return rms / relief, relief, breaks


def test_t12_roering_hillslope() -> TestResult:
    t0 = time.perf_counter()
    # E* = 3 from flat ground (spin-up ~7 slowest-mode decay times), and E* = 10 started on the analytic profile (r = 0.905
    # at the base, below the shader cap of 0.95; a spin-up takes ~L^2 / D = 85 My, so the test gates the drift instead).
    err3, relief3, breaks3 = _t12_case("estar3", 14, 3.0, False, 800, 50000.0)
    err30, relief30, breaks30 = _t12_case("estar10", 24, 10.0, True, 1250, 2000.0)
    passed = (err3 <= 0.01) and (err30 <= 0.01) and (breaks3 == 0) and (breaks30 == 0)
    return TestResult(
        name="T12 Roering 1-D",
        passed=passed,
        measured=f"E*3 rms {err3*100:.2f}% of {relief3:.0f} m; E*10 drift {err30*100:.2f}% of {relief30:.0f} m; breaks {breaks3 + breaks30}",
        target="rms <= 1% of analytic relief, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t13_lake_water_balance() -> TestResult:
    # A closed bowl with one spill cell in a high wall. Every interior cell drains to the bowl, so the inflow is
    # P a N; a closed lake stands where inflow = evaporation x lake area (seepage off), so it covers Q / (E a) cells.
    t0 = time.perf_counter()
    n, dx = 64, 1000.0
    base = OUT_ROOT / "t13_lakes"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    r = np.hypot(xx - (n - 1) / 2.0, yy - (n - 1) / 2.0) / (n / 2.0)
    start_m = 10.0 + 80.0 * np.minimum(r, 1.0) ** 2
    start_m[0, :] = start_m[-1, :] = start_m[:, 0] = start_m[:, -1] = 500.0
    start_m[0, n // 2] = 100.0
    evap0, temp_c = 3.0, 20.0
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=temp_c)
    out_dir = run_patch(
        "T13",
        [
            "--layers=uplift,lakes",
            "--steps=30",
            "--perturb-m=0",
            f"--lake-evap-m={evap0}",
            "--lake-seep-scale=0",
            "--audit",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    water = np.load(out_dir / "water_surface_m.npy").astype(np.float64)
    audit = load_audit(out_dir)
    total_breaks = int(audit.get("total_breaks", -1))
    lake_cells = int(np.isin(np.load(out_dir / "lake_state.npy")[1:-1, 1:-1], (1.0, 2.0)).sum())
    evap = evap0 * (temp_c - (load_world(out_dir)["lapse_k_per_km"] * 0.1)) / 20.0
    inflow_cells = float((n - 2) * (n - 2))
    expected = inflow_cells / evap
    err = abs(lake_cells - expected) / expected
    err_chain, chain_text, breaks_chain = _t13_chain(4.5, temp_c)
    passed = (total_breaks == 0) and (err <= 0.03) and (err_chain <= 0.03) and (breaks_chain == 0)
    return TestResult(
        name="T13 Lake balance",
        passed=passed,
        measured=f"bowl {lake_cells}/{expected:.0f} ({err*100:.1f}%); {chain_text}; breaks={total_breaks + breaks_chain}",
        target="<= 3% of the water balance, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def _t13_chain(evap0: float, temp_c: float) -> tuple[float, str, int]:
    # Lake U overflows through a notch into closed lake D. D must hold all the inflow less what U evaporates: an
    # upstream lake passes on its inflow minus its losses, not its whole inflow.
    ny, nx, dx = 64, 129, 1000.0
    base = OUT_ROOT / "t13_chain"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    # D is deep, so its lake stays below the notch and the two lakes stay apart. All above sea level.
    def bowl(cx: float, floor_m: float) -> np.ndarray:
        r = np.hypot(xx - cx, yy - (ny - 1) / 2.0) / 32.0
        return floor_m + (1090.0 - floor_m) * np.minimum(r, 1.0) ** 2
    start_m = np.where(xx < 64, bowl(32.0, 1010.0), bowl(96.0, 600.0))
    notch_m, rim_m, row = 1020.0, 1100.0, 32
    start_m[row, 32:64] = np.minimum(start_m[row, 32:64], notch_m)
    start_m[row, 33:64] = notch_m
    start_m[row, 65:97] = np.minimum(start_m[row, 65:97], notch_m - 1.0)
    start_m[:, 64] = 1500.0
    start_m[row, 64] = notch_m
    start_m[0, :] = start_m[-1, :] = start_m[:, 0] = start_m[:, -1] = 1500.0
    start_m[0, 96] = rim_m
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=temp_c)
    out_dir = run_patch(
        "T13 chain",
        ["--layers=uplift,lakes", "--steps=30", "--perturb-m=0", f"--lake-evap-m={evap0}", "--lake-seep-scale=0",
         "--audit"],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    water = np.load(out_dir / "water_surface_m.npy").astype(np.float64)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    lake = np.isin(np.load(out_dir / "lake_state.npy"), (1.0, 2.0))
    area_u = int((start_m[1:-1, 1:64] < notch_m).sum())
    evap_u = evap0 * (temp_c - (load_world(out_dir)["lapse_k_per_km"] * notch_m / 1000.0)) / 20.0
    # D's lowest saddle is the notch too (it is closed below it), so both evaporate at the notch temperature.
    evap_d = evap_u
    inflow = float((ny - 2) * (nx - 2))
    expected_d = (inflow - evap_u * area_u) / evap_d
    lake_d = int(lake[1:-1, 65:-1].sum())
    err = abs(lake_d - expected_d) / expected_d
    return err, f"chain D {lake_d}/{expected_d:.0f} ({err*100:.1f}%)", breaks


def _t14_case(tag: str, sill_a_m: float, sill_b_m: float) -> tuple[float, float]:
    # An open lake in a bowl with two sills, one on each side wall, each one cell from a low border cell. Returns
    # the drainage area through sill A and sill B (cells).
    n, dx = 64, 1000.0
    base = OUT_ROOT / f"t14_{tag}"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    r = np.hypot(xx - (n - 1) / 2.0, yy - (n - 1) / 2.0) / (n / 2.0)
    start_m = 10.0 + 80.0 * np.minimum(r, 1.0) ** 2
    start_m[0, :] = start_m[-1, :] = start_m[:, 0] = start_m[:, -1] = 500.0
    row = n // 2
    start_m[row, 0] = start_m[row, -1] = 50.0
    # Walls beside each sill, so the low border cell is reached only through the sill (not diagonally).
    start_m[row - 1:row + 2, 1] = start_m[row - 1:row + 2, -2] = 500.0
    start_m[row, 1] = sill_a_m
    start_m[row, -2] = sill_b_m
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=20)
    out_dir = run_patch(
        f"T14 {tag}",
        ["--layers=uplift,lakes", "--steps=30", "--perturb-m=0", "--lake-evap-m=0.01", "--lake-seep-scale=0",
         "--audit"],
        patch_dir,
        base / "out",
    )
    area = np.load(out_dir / "area_m2.npy").astype(np.float64) / (dx * dx)
    return float(area[row, 1]), float(area[row, -2])


def test_t14_single_outlet() -> TestResult:
    # One outlet per lake (erosion README, "Ocean, Lakes (S2), and Inherited Lakes"): with two sills 1 mm
    # apart, one takes >= 99 % of the outflow; 1 m apart, the lower one wins; an exact tie picks the same sill
    # on every run.
    t0 = time.perf_counter()
    a1, b1 = _t14_case("1mm", 100.0, 100.001)
    a2, b2 = _t14_case("1m", 101.0, 100.0)
    a3, b3 = _t14_case("tie", 100.0, 100.0)
    a4, b4 = _t14_case("tie2", 100.0, 100.0)
    share1 = max(a1, b1) / (a1 + b1)
    share3 = max(a3, b3) / (a3 + b3)
    passed = (share1 >= 0.99) and (b2 / (a2 + b2) >= 0.99) and (share3 >= 0.99) and ((a3 > b3) == (a4 > b4))
    return TestResult(
        name="T14 Single outlet",
        passed=passed,
        measured=f"1mm {share1*100:.1f}%; 1m lower {b2/(a2+b2)*100:.1f}%; tie {share3*100:.1f}% same={((a3 > b3) == (a4 > b4))}",
        target=">= 99% through one sill, the lower wins, tie repeats",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t15_bridged_lake() -> TestResult:
    # Two bowls meet in a notch at 100 m, and the left one leaves through a sill at 100 m: one lake whose two halves
    # touch in a cell at the water level, not below it. A dry pit (it loses more than its own rain) stands beside the
    # right half, behind a rim 0.5 m over the water. All the water must leave through the sill. When the route stopped
    # at the notch, the right half drained into the pit, which kept a whole river's sediment in one cell.
    t0 = time.perf_counter()
    n, dx = 64, 1000.0
    base = OUT_ROOT / "t15_bridge"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    row, mid = 40, n // 2
    cx = np.where(xx < mid, 16.0, 47.0)
    r = np.minimum(np.hypot((xx - cx) / 16.0, (yy - row) / 24.0), 1.0)
    start_m = 10.0 + 80.0 * r**2
    # High ground in the north: rain without lake area, so the lake overflows in a climate that keeps the pit dry.
    north = yy < 16
    start_m[north] = (150.0 + (16.0 - yy))[north]
    start_m[:, mid] = 500.0
    start_m[row, mid] = 100.0
    start_m[0, :] = start_m[-1, :] = start_m[:, 0] = start_m[:, -1] = 500.0
    start_m[row - 1:row + 2, 1] = 500.0
    start_m[row, 0:2] = [50.0, 100.0]
    start_m[row - 1:row + 2, n - 3:n - 1] = 100.5
    start_m[row, n - 2] = 95.0
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=20)
    out_dir = run_patch(
        "T15",
        ["--layers=uplift,lakes", "--steps=30", "--perturb-m=0", "--lake-evap-m=1.2", "--lake-seep-scale=0",
         "--audit"],
        patch_dir,
        base / "out",
    )
    state = np.load(out_dir / "lake_state.npy")
    area = np.load(out_dir / "area_m2.npy").astype(np.float64) / (dx * dx)
    cells = float((n - 2) * (n - 2))
    share, pit = float(area[row, 1]) / cells, float(area[row, n - 2])
    dry_pit = float(state[row, n - 2]) == 3.0
    return TestResult(
        name="T15 Bridged lake",
        passed=dry_pit and share >= 0.95 and pit <= 10.0,
        measured=f"through the sill {share*100:.1f}%; pit gets {pit:.0f} cells, dry sink={dry_pit}",
        target=">= 95% through the sill, pit <= 10 cells",
        elapsed_s=time.perf_counter() - t0,
    )


def _t16_errors(patch_dir: Path, out_dir: Path, response_times: float) -> tuple[float, float, float, float, int]:
    # A two-level cascade without the sideways bend, which moves the ground of a fine level on purpose. Returns the p95 of
    # |fine border - coarse ground|, the p95 of |fine - coarse| over the whole fine level, the p95 of the coarse ground's own change under the border, the lowest coarse bedrock under it, and the ledger breaks of the fine level.
    dx, fine_n = 1250.0, 512
    run_patch(
        f"T16 {response_times}",
        ["--cascade-levels=2", "--anchor-block=0", "--steps=200", "--dt-yr=30000", "--stream-n=1", "--base-k=6e-6", f"--fine-response-times={response_times}", "--perturb-m=5", "--start-relief-m=0",
         "--fine-perturb-m=0", "--level-bend=0", "--layers=uplift,fluvial,diffuse,talus", "--audit"],
        patch_dir,
        out_dir,
    )
    origin = round(json.loads((out_dir / "level_1" / "run.json").read_text())["origin_x_m"] / dx)
    pos = origin + ((np.arange(fine_n) + 0.5) / 4.0) - 0.5
    lo = np.floor(pos).astype(int)
    t = pos - lo
    ring = np.ones((fine_n, fine_n), bool)
    ring[1:-1, 1:-1] = False

    def coarse_on_fine(name: str) -> np.ndarray:
        a = np.load(out_dir / name).astype(np.float64)
        rows = (a[lo] * (1.0 - t)[:, None]) + (a[lo + 1] * t[:, None])
        return (rows[:, lo] * (1.0 - t)) + (rows[:, lo + 1] * t)

    def coarse_ring(name: str) -> np.ndarray:
        return coarse_on_fine(name)[ring]

    error_map = np.abs(np.load(out_dir / "level_1" / "height_m.npy").astype(np.float64) - coarse_on_fine("level_0/height_m.npy"))
    error = error_map[ring]
    whole = float(np.percentile(error_map, 95.0))
    moved = np.abs(coarse_ring("level_0/snapshot/height_m.npy") - coarse_ring("level_0/height_m.npy"))
    deep = float(coarse_ring("level_0/snapshot/bedrock_m.npy").min())
    breaks = int(load_audit(out_dir / "level_1").get("total_breaks", -1))
    return float(np.percentile(error, 95.0)), whole, float(np.percentile(moved, 95.0)), deep, breaks


def test_t16_cascade_edge() -> TestResult:
    # A fine level starts on the coarse level's ground, and its border ends there. The west half sinks under a basin fill,
    # so its bedrock goes kilometres below the sea while the ground holds: a floor on the bedrock lifted the fine level
    # there. The east half is a high plateau that sinks with no fill: a border that kept its start height stood up as a
    # wall. It stays above the sea, because the border never goes below it.
    # The border corrects a wrong start, so a second run covers one step of the parent: its fine level has no time to change, and all of it shows the start.
    # Its ledger does not count: 0.15 mm of uplift per step is less than the heights can hold.
    t0 = time.perf_counter()
    n, dx = 256, 1250.0
    base = OUT_ROOT / "t16_edge"
    _, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    west = xx < n // 2
    start_m = np.where(west, 1200.0, 4000.0) + (4.0 * xx)
    patch_dir = sp.write_patch(
        base / "patch", start_m.astype(np.float32), dx_m=dx,
        uplift_m_yr=np.where(west, -1.0e-3, -1.0e-4).astype(np.float32),
    )
    np.save(patch_dir / "basin_fill_km.npy", np.where(west, 5.0, 0.0).astype(np.float32))
    end_err, _, moved, deep, breaks = _t16_errors(patch_dir, base / "out", 12.0)
    _, start_err, _, _, _ = _t16_errors(patch_dir, base / "start", 0.18)
    return TestResult(
        name="T16 Cascade edge",
        passed=end_err <= 20.0 and start_err <= 50.0 and moved >= 100.0 and deep <= -1000.0 and breaks == 0,
        measured=f"border {end_err:.1f} m, start {start_err:.1f} m (moved {moved:.0f}, bed {deep:.0f}), breaks={breaks}",
        target="border <= 20 m, start <= 50 m, moved >= 100 m, bed <= -1000 m, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t17_border_water() -> TestResult:
    # A fine level gets exactly the water that the coarse level routes into its window. The coarse ground is a tilted
    # plane, so the flow crosses the west and north sides at an angle. Reference: the MFD split of each coarse cell
    # around the window, from its water surface.
    t0 = time.perf_counter()
    n, dx, mfd_p = 256, 1250.0, 1.1
    base = OUT_ROOT / "t17_border_water"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 4000.0 - (10.0 * xx) - (3.0 * yy)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx)
    out_dir = run_patch(
        "T17",
        ["--cascade-levels=2", "--anchor-block=0", "--steps=200", "--dt-yr=30000", "--base-k=6e-6", "--fine-response-times=12", "--perturb-m=0",
         "--fine-perturb-m=0", "--layers=uplift", f"--mfd-p={mfd_p}"],
        patch_dir,
        base / "out",
    )
    water = np.load(out_dir / "level_0" / "water_surface_m.npy").astype(np.float64)
    area = np.load(out_dir / "level_0" / "area_m2.npy").astype(np.float64)
    card = json.loads((out_dir / "level_1" / "run.json").read_text())
    lo_x, lo_y = round(card["origin_x_m"] / dx), round(card["origin_y_m"] / dx)
    hi_x, hi_y = lo_x + 127, lo_y + 127
    expected = 0.0

    for y in range(lo_y - 1, hi_y + 2):
        for x in range(lo_x - 1, hi_x + 2):
            if lo_x <= x <= hi_x and lo_y <= y <= hi_y:
                continue
            total = into = 0.0
            for dy, dx_cells in ((0, 1), (1, 1), (1, 0), (1, -1), (0, -1), (-1, -1), (-1, 0), (-1, 1)):
                ny, nx = y + dy, x + dx_cells
                w = max((water[y, x] - water[ny, nx]) / math.hypot(dy, dx_cells), 0.0) ** mfd_p
                inside = lo_x <= nx <= hi_x and lo_y <= ny <= hi_y
                total += w
                into += w if inside else 0.0
            expected += area[y, x] * into / total

    inflow = float(np.load(out_dir / "level_1" / "edge_inflow_m2.npy").astype(np.float64).sum())
    error = abs(inflow - expected) / expected
    return TestResult(
        name="T17 Border water",
        passed=error <= 0.01,
        measured=f"inflow {inflow/1e6:.0f} km2, expected {expected/1e6:.0f} ({error*100:.2f}%)",
        target="within 1%",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t18_border_inlet() -> TestResult:
    # A river enters the fine window from the west, in a valley, and meets a sill 60 m high inside. The water behind it
    # stands above the ground of the inlet. The river must go over the sill and out in the east, as on the coarse level:
    # with an open inlet it went straight back out.
    t0 = time.perf_counter()
    n, dx, lo = 256, 1250.0, 64
    base = OUT_ROOT / "t18_border_inlet"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 3000.0 - (2.0 * xx) + (15.0 * np.abs(yy - (n // 2))) + (60.0 * np.exp(-(((xx - (lo + 12)) / 3.0) ** 2)))
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx)
    out_dir = run_patch(
        "T18",
        ["--cascade-levels=2", "--anchor-block=0", "--steps=200", "--dt-yr=30000", "--base-k=6e-6", "--fine-response-times=12", "--perturb-m=0",
         "--fine-perturb-m=0", "--lake-evap-m=0", "--lake-seep-scale=0", "--layers=uplift,lakes"],
        patch_dir,
        base / "out",
    )
    level = out_dir / "level_1"
    area = np.load(level / "area_m2.npy").astype(np.float64)
    inflow = float(np.load(level / "edge_inflow_m2.npy").astype(np.float64).sum())
    water_in = inflow + float((area.shape[0] - 2) ** 2) * (dx / 4.0) ** 2
    west, east = float(area[:, 0].sum()) / water_in, float(area[:, -1].sum()) / water_in
    return TestResult(
        name="T18 Border inlet",
        passed=east >= 0.97 and west <= 0.01 and inflow >= 0.3 * water_in,
        measured=f"out east {east*100:.1f}%, back out west {west*100:.1f}%, inflow {inflow/water_in*100:.0f}% of the water",
        target="east >= 97%, west <= 1%",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t19_subsided_coast() -> TestResult:
    # A coast cell that subsides past the seafloor beside it in one step is a pit with a rim below the sea. It is part
    # of the sea, however dry the climate. When the lake solver called it a closed basin, it never flooded, and it
    # subsided alone for the rest of the run. An inland pit below sea level behind a high rim must stay land.
    t0 = time.perf_counter()
    n, dx, coast, row = 64, 1000.0, 32, 32
    base = OUT_ROOT / "t19_subsided_coast"
    _, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = np.where(xx < coast, -5.0, 1.0 + (2.0 * (xx - coast)))
    # A ridge behind the coast, so the coast pit has a small catchment.
    start_m[:, coast + 2] = 100.0
    # The coast pit drops 20 m a step: to +5 m, then to -15 m, past the -10 m shelf edge beside it. The first step runs
    # before any lake, so the drop to below the sea must come later.
    start_m[row, coast] = 25.0
    ocean_base = np.where(xx < coast, 0.0, -1.0e30)
    uplift = np.zeros((n, n))
    uplift[row, coast] = -2.0e-3
    uplift[row, 48] = -2.0e-3
    patch_dir = sp.write_patch(
        base / "patch", start_m.astype(np.float32), dx_m=dx,
        ocean_base_m=ocean_base.astype(np.float32), uplift_m_yr=uplift.astype(np.float32),
        sea_level_temp_c=20,
    )
    out_dir = run_patch(
        "T19",
        ["--layers=uplift,lakes", "--steps=10", "--dt-yr=10000", "--perturb-m=0", "--lake-evap-m=50", "--lake-seep-scale=0",
         "--audit"],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy")
    ocean = np.load(out_dir / "ocean.npy") > 0.5
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    coast_h, inland_h = float(h[row, coast]), float(h[row, 48])
    flooded, inland_land = bool(ocean[row, coast]), not bool(ocean[row, 48])
    return TestResult(
        name="T19 Subsided coast",
        passed=flooded and inland_land and coast_h < 0.0 and inland_h < 0.0 and breaks == 0,
        measured=f"coast {coast_h:.0f} m sea={flooded}; inland {inland_h:.0f} m land={inland_land}; breaks={breaks}",
        target="coast pit is sea, inland pit is land, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t20_lake_into_lake() -> TestResult:
    # A small lake in the east stands 3 mm above a wide lake and spills into its far shore; the wide lake leaves in the
    # west. The routing surface of the wide lake rises a little toward its far shore. It must stay below the small lake, or
    # the river from the east ends at the spill cell.
    t0 = time.perf_counter()
    ny, nx, dx = 40, 330, 1000.0
    base = OUT_ROOT / "t20_lake_into_lake"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    start_m = np.full((ny, nx), 1100.0)
    wide = (xx >= 10) & (xx < 280) & (np.abs(yy - 20) <= 6)
    small = (xx >= 284) & (xx < 320) & (np.abs(yy - 20) <= 12)
    start_m[wide] = 950.0
    start_m[small] = 950.0
    start_m[20, 280:284] = 1000.003
    start_m[20, 0:10] = 1000.0 - (0.5 * (9.0 - np.arange(10)))
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx)
    out_dir = run_patch(
        "T20",
        ["--layers=uplift,lakes", "--steps=60", "--perturb-m=0", "--lake-evap-m=0", "--lake-seep-scale=0", "--audit"],
        patch_dir,
        base / "out",
    )
    area = np.load(out_dir / "area_m2.npy").astype(np.float64) / (dx * dx)
    water = np.load(out_dir / "water_surface_m.npy").astype(np.float64)
    cells = float(nx * ny)
    lowest = np.min([water[1 + a:ny - 1 + a, 1 + b:nx - 1 + b] for a in (-1, 0, 1) for b in (-1, 0, 1) if a or b], axis=0)
    stuck = int((lowest >= water[1:-1, 1:-1]).sum())
    share = float(area[20, 0]) / cells
    border = float(area[0].sum() + area[-1].sum() + area[1:-1, 0].sum() + area[1:-1, -1].sum()) / cells
    return TestResult(
        name="T20 Lake into lake",
        passed=stuck == 0 and border >= 0.99 and share >= 0.4,
        measured=f"{border*100:.1f}% of the water leaves, {share*100:.1f}% through the wide lake; stuck cells {stuck}",
        target=">= 99% leaves, >= 40% through the lake, no stuck cell",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t21_long_river() -> TestResult:
    # A strip 1040 rows long that drains to its south edge. One flow pass moves water on by one tile of 8 rows, so the
    # default number of passes must be more than 130. With 64, the last river cells had about half of their water.
    t0 = time.perf_counter()
    ny, nx, dx = 1040, 32, 1000.0
    base = OUT_ROOT / "t21_long_river"
    start_m = np.repeat((10.0 + (1.0 * (ny - 1 - np.arange(ny))))[:, None], nx, axis=1)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx)
    out_dir = run_patch("T21", ["--layers=lakes", "--steps=1", "--perturb-m=0", "--mfd-p=0"], patch_dir, base / "out")
    area = np.load(out_dir / "area_m2.npy").astype(np.float64) / (dx * dx)
    share = float(area[-1].sum()) / float((ny - 1) * (nx - 2))
    return TestResult(
        name="T21 Long river",
        passed=share >= 0.99,
        measured=f"{share*100:.1f}% of the rain reaches the south edge",
        target=">= 99% with the default passes",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t22_closed_basin_sediment() -> TestResult:
    # A river cuts a tilted plain and ends in a closed basin: a floor 10 m below the rim with a hole 150 m deep at its far
    # end. The lowest rim cell, where the basin loses its water, is near the river mouth, so the strip between them fills
    # first. Then the sediment has to settle in the hole. When it followed the water, it made a pile 44 m high on the one cell
    # at the rim, that pile raised the lake, and nothing reached the hole. The basin loses sediment in the first step only,
    # which has no lakes yet; the plain north of it drains past it (together 5 %).
    t0 = time.perf_counter()
    ny, nx, dx = 64, 96, 1000.0
    base = OUT_ROOT / "t22_basin_sediment"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    rim_m = 1000.0
    start_m = rim_m + 5.0 + (12.0 * (60.0 - xx)) + (6.0 * np.abs(yy - 32))
    basin = (xx >= 60) & (xx <= 84) & (np.abs(yy - 32) <= 14)
    hole = (xx >= 72) & (xx <= 82) & (yy >= 34) & (yy <= 44)
    start_m[xx > 60] = 1010.0
    start_m[basin] = rim_m - 10.0
    start_m[hole] = rim_m - 150.0
    start_m[0, :] = start_m[-1, :] = start_m[:, 0] = start_m[:, -1] = 3000.0
    start_m[0:18, 64] = rim_m - (1.0 * np.arange(18)[::-1])
    # Hard rock past the river mouth: the first step has no lakes yet, and its river would cut the rim down to the floor.
    k_mult = np.where(xx < 60, 1.0, 1.0e-6)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, k_mult=k_mult.astype(np.float32), sea_level_temp_c=25)
    out_dir = run_patch(
        "T22",
        ["--layers=uplift,fluvial,lakes", "--steps=40", "--dt-yr=1000", "--stream-n=1", "--base-k=1e-6", "--headwater-m=0", "--perturb-m=0", "--lake-evap-m=20",
         "--lake-seep-scale=0", "--audit"],
        patch_dir,
        base / "out",
    )
    audit = load_audit(out_dir)
    breaks = int(audit.get("total_breaks", -1))
    height = np.load(out_dir / "height_m.npy").astype(np.float64)
    sed = np.load(out_dir / "sediment_m.npy").astype(np.float64)
    volume = float(np.maximum(start_m.astype(np.float32) - (height - sed), 0.0).sum())
    lost = abs(float((height - start_m.astype(np.float32)).sum())) / volume
    in_hole = float(sed[hole].sum()) / volume
    highest = float((height - start_m)[60 < xx].max())
    outside_hole = float((height - start_m)[(xx > 60) & ~hole].max())
    return TestResult(
        name="T22 Basin sediment",
        passed=breaks == 0 and in_hole >= 0.1 and outside_hole <= 14.0 and lost <= 0.08,
        measured=f"{in_hole*100:.0f}% of {volume:.0f} m*px in the hole, rise {highest:.0f} m, outside it {outside_hole:.1f} m, lost {lost*100:.2f}%, breaks={breaks}",
        target=">= 10% in the hole, <= 14 m outside, lost <= 8%",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t23_river_under_ice() -> TestResult:
    # A high valley with a hollow 300 m deep in it, all above the snowline, so ice covers it. The glacier itself hardly
    # cuts (strength 0.0001): it may dig below the outlet, and 0.001 dug 2 to 11 m. The river cuts the valley, but no lower than the border cell where it leaves. The ice
    # refilled each cut and kept the surface slope, so the river cut the whole valley 860 m below that cell.
    t0 = time.perf_counter()
    ny, nx, dx = 64, 128, 300.0
    base = OUT_ROOT / "t23_river_under_ice"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    start_m = 4000.0 - (8.0 * xx) + (40.0 * np.abs(yy - 32))
    hollow = (np.abs(xx - 70) <= 8) & (np.abs(yy - 32) <= 3)
    start_m[hollow] -= 300.0
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=5)
    out_dir = run_patch(
        "T23",
        ["--layers=uplift,fluvial,glacial,lakes", "--steps=100", "--dt-yr=8000", "--base-k=6e-6", "--perturb-m=0",
         "--glacial-first-level=0", "--glacial-strength=0.0001", "--audit"],
        patch_dir,
        base / "out",
    )
    height = np.load(out_dir / "height_m.npy").astype(np.float64)
    ice = np.load(out_dir / "ice_m.npy").astype(np.float64)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    base_m = float(min(start_m[0].min(), start_m[-1].min(), start_m[:, 0].min(), start_m[:, -1].min()))
    below = base_m - float(height.min())
    cut = float((start_m - height)[32, 20:60].mean())
    return TestResult(
        name="T23 River under ice",
        passed=breaks == 0 and below <= 1.0 and cut >= 50.0 and ice[hollow].mean() >= 100.0,
        measured=f"lowest ground {below:.0f} m below the outlet, valley cut by {cut:.0f} m, ice {ice[hollow].mean():.0f} m, breaks={breaks}",
        target="no ground below the outlet, valley cut >= 50 m, ice >= 100 m, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def _depth_and_way_out(ground: np.ndarray, dx: float) -> tuple[np.ndarray, np.ndarray]:
    """Priority-Flood from the border: the depth of each cell below its rim, and the distance (m) to the rim."""
    level, way = np.full(ground.shape, np.inf), np.zeros(ground.shape)
    heap = []
    for (y, x), h in np.ndenumerate(ground):
        if y in (0, ground.shape[0] - 1) or x in (0, ground.shape[1] - 1):
            level[y, x] = h
            heap.append((h, 0.0, y, x))
    heapq.heapify(heap)
    while heap:
        h, d, y, x = heapq.heappop(heap)
        for j, i in ((0, 1), (1, 1), (1, 0), (1, -1), (0, -1), (-1, -1), (-1, 0), (-1, 1)):
            ny, nx = y + j, x + i
            if 0 <= ny < ground.shape[0] and 0 <= nx < ground.shape[1] and level[ny, nx] == np.inf:
                level[ny, nx] = max(h, ground[ny, nx])
                way[ny, nx] = d + (dx * math.hypot(j, i)) if ground[ny, nx] < h else 0.0
                heapq.heappush(heap, (level[ny, nx], way[ny, nx], ny, nx))
    return level - ground, way


def test_t24_glacier_overdeepening() -> TestResult:
    # A glacier flows down a valley and leaves over the border, which never erodes. It may dig its bed below the border cell,
    # but the bed can climb toward its rim by 20 m per km only. Without that limit it dug the valley 3 km down to the sea.
    # The way to the rim is up to five steps old, which lets the bed pass the limit a little (39 m here, 0 m when it is new).
    t0 = time.perf_counter()
    ny, nx, dx = 64, 128, 300.0
    base = OUT_ROOT / "t24_glacier"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    start_m = 4000.0 - (8.0 * xx) + (40.0 * np.abs(yy - 32))
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=5)
    out_dir = run_patch(
        "T24",
        ["--layers=uplift,glacial,lakes", "--steps=200", "--dt-yr=8000", "--perturb-m=0", "--glacial-first-level=0",
         "--audit"],
        patch_dir,
        base / "out",
    )
    height = np.load(out_dir / "height_m.npy").astype(np.float64)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    outlet_m = float(start_m[32, -1])
    pit = outlet_m - float(height[32, 20:-1].min())
    cut = float((start_m - height)[32, 20:100].mean())
    depth, way = _depth_and_way_out(height, dx)
    too_deep = float((depth - (0.02 * way)).max())
    return TestResult(
        name="T24 Glacier limit",
        passed=breaks == 0 and too_deep <= 50.0 and 50.0 <= pit <= 700.0 and cut >= 50.0,
        measured=f"{too_deep:.1f} m deeper than 20 m per km from the rim, pit {pit:.0f} m, valley cut by {cut:.0f} m, breaks={breaks}",
        target="<= 50 m over the limit, pit 50 to 700 m, cut >= 50 m, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def _wall_terrain(tilt: float) -> np.ndarray:
    """A wall 3 km high in front of a plateau, 80 km wide, at 312.5 m cells. The plateau falls away from the wall (tilt < 0) or
    toward it. The relief on it is longer than 6 km, so every cell size of the test holds the same terrain."""
    n, dx = 256, 312.5
    rng = np.random.default_rng(7)
    freq = np.fft.fftfreq(n, dx)
    wave = np.hypot(*np.meshgrid(freq, freq))
    band = np.where((wave > 1.0 / 24000.0) & (wave < 1.0 / 6000.0), np.maximum(wave, 1.0e-9) ** -1.5, 0.0)
    relief = np.fft.ifft2(np.fft.fft2(rng.normal(size=(n, n))) * band).real
    relief *= 40.0 / relief.std()
    x = (np.arange(n) + 0.5) * dx
    ramp = np.clip((x - 20000.0) / 5000.0, 0.0, 1.0)
    plateau = 3000.0 + (tilt * np.maximum(x - 25000.0, 0.0)) + relief
    return (ramp * plateau) + ((1.0 - ramp) * (20.0 + (0.2 * relief)))


def test_t25_wall_wear_at_two_cell_sizes() -> TestResult:
    # A wall must wear back by the same distance at every cell size, or a fine level leaves its parent. Two faults made it
    # 3 times faster on 1250 m cells than on 312 m: rock that turned into loose sediment, and headwaters that a large cell
    # skipped.
    t0 = time.perf_counter()
    base = OUT_ROOT / "t25_wall"
    ratios = []

    for name, tilt in (("away", -0.004), ("over", 0.004)):
        wear_km = []

        for factor in (4, 1):
            n, dx = 256 // factor, 312.5 * factor
            start_m = _wall_terrain(tilt).reshape(n, factor, n, factor).mean(axis=(1, 3)).astype(np.float32)
            folder = base / f"{name}_{factor}"
            patch_dir = sp.write_patch(folder / "patch", start_m, dx_m=dx)
            run_patch("T25", ["--layers=uplift,fluvial,diffuse,talus,lakes", "--base-k=1e-6", "--diffusivity=0.002", "--steps=100",
                              "--dt-yr=5000", "--perturb-m=0"], patch_dir, folder / "out")
            height = np.load(folder / "out" / "height_m.npy").astype(np.float64)
            behind = (np.arange(n) + 0.5) * dx > 17500.0
            lost_m3 = float((start_m - height)[:, behind].sum()) * dx * dx
            wear_km.append(lost_m3 / (3000.0 * 80000.0) / 1000.0)

        ratios.append(wear_km[0] / wear_km[1])

    return TestResult(
        name="T25 Wall wear, 1250 / 312 m cells",
        passed=all(0.7 <= r <= 1.35 for r in ratios) and wear_km[1] > 1.0,
        measured=f"plateau falls away {ratios[0]:.2f}, falls to the wall {ratios[1]:.2f}, wear {wear_km[1]:.1f} km",
        target="ratios 0.7 to 1.35, wear > 1 km",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t26_child_follows_parent_rain() -> TestResult:
    # A range wears down, so the rain behind it changes. The fine level kept the rain of its start, and took the big mountains
    # into account twice. Its rain must match its parent's at the end, in the mean and in the pattern.
    t0 = time.perf_counter()
    n, dx = 256, 1250.0
    base = OUT_ROOT / "t26_rain"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    ridge = 4000.0 * np.exp(-(((xx - 110.0) / 10.0) ** 2)) * (1.0 + (0.3 * np.sin(yy / 9.0)))
    start_m = (300.0 + ridge + (30.0 * np.sin(xx / 7.0) * np.cos(yy / 11.0))).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    out_dir = run_patch("T26", ["--layers=uplift,fluvial,diffuse,talus,orographic", "--cascade-levels=2", "--anchor-block=0", "--steps=200", "--dt-yr=30000",
                                "--base-k=6e-6", "--fine-response-times=24", "--orographic-strength=1",
                                "--perturb-m=0", "--fine-perturb-m=0"], patch_dir, base / "out")
    parent = np.load(out_dir / "level_0" / "precip_eff.npy").astype(np.float64)[64:192, 64:192]
    child = np.load(out_dir / "level_1" / "precip_eff.npy").astype(np.float64).reshape(128, 4, 128, 4).mean(axis=(1, 3))
    ratio = float(child.mean() / parent.mean())
    match = float(np.corrcoef(parent.ravel(), child.ravel())[0, 1])
    return TestResult(
        name="T26 Rain of a fine level",
        passed=abs(ratio - 1.0) <= 0.05 and match >= 0.9,
        measured=f"mean {ratio:.3f} of the parent's ({parent.mean():.2f}), correlation {match:.3f}",
        target="mean within 5 %, correlation >= 0.9",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t27_patch_under_parent() -> TestResult:
    # A patch with its own folder runs inside a parent with 5 km cells. A river crosses the parent from west to east, and the
    # patch covers the middle of it. The patch must carry the parent's water and sediment, end with its border on the parent's
    # ground, and keep its own start (a hill that the parent does not have). The same patch alone is the control.
    t0 = time.perf_counter()
    n, dx, zoom, lo = 128, 5000.0, 4, 32
    base = OUT_ROOT / "t27_parent"

    def ground(x: np.ndarray, y: np.ndarray) -> np.ndarray:
        # Side valleys lead the water to the river. On flat sides it ran along the edge of the patch.
        return 6000.0 - (40.0 * x) + (25.0 * np.abs(y - 64.625) * (1.0 + (0.3 * np.cos(x * math.pi / 4.0))))

    centre = np.arange(n) + 0.5
    parent_dir = sp.write_patch(base / "parent", ground(centre[None, :], centre[:, None]).astype(np.float32), dx_m=dx)
    fine = lo + ((np.arange(64 * zoom) + 0.5) / zoom)
    hill = 500.0 * np.exp(-(((fine[None, :] - 64.0) / 4.0) ** 2) - (((fine[:, None] - 48.0) / 4.0) ** 2))
    patch_dir = sp.write_patch(
        base / "patch", (ground(fine[None, :], fine[:, None]) + hill).astype(np.float32), dx_m=dx / zoom,
        origin_x_m=lo * dx, origin_y_m=lo * dx,
    )
    # The lakes stay on: without them nothing fills a hollow that new sediment dams, and the water ends there.
    flags = ["--steps=400", "--dt-yr=500", "--perturb-m=0", "--lake-evap-m=0", "--lake-seep-scale=0", "--layers=uplift,fluvial,diffuse,talus,lakes", "--audit"]
    out_dir = run_patch("T27", [*flags, "--cascade-levels=2", "--anchor-block=0", f"--parent-dir={parent_dir}"], patch_dir, base / "out")
    alone_dir = run_patch("T27 alone", flags, patch_dir, base / "alone")
    parent, child = out_dir / "level_0", out_dir / "level_1"

    def load(folder: Path, name: str) -> np.ndarray:
        field = np.load(folder / f"{name}.npy").astype(np.float64)
        return field[lo : lo + 64, lo : lo + 64] if field.shape[0] == n else field.reshape(64, zoom, 64, zoom)

    def river(folder: Path, name: str) -> float:
        # the most that crosses a line three quarters of the way through the window
        field = load(folder, name)
        return float(field[:, 48].max() if field.ndim == 2 else field[:, :, 48].max())

    water = river(child, "area_m2") / river(parent, "area_m2")
    # sediment per water where the river enters, against the parent's river one cell outside the window
    entering = [np.load(child / f"{k}.npy").astype(np.float64)[:, 1].reshape(64, zoom).sum(axis=1).max() for k in ("edge_sediment_m3yr", "edge_inflow_m2")]
    outside = [np.load(parent / f"{k}.npy").astype(np.float64)[:, lo - 1].max() for k in ("sed_flux_m3yr", "area_m2")]
    sediment = float((entering[0] / entering[1]) / (outside[0] / outside[1]))
    area = np.load(child / "area_m2.npy").astype(np.float64)
    side = area.shape[0]
    out = float(area[0].sum() + area[-1].sum() + area[1:-1, 0].sum() + area[1:-1, -1].sum())
    balance = out / (float(np.load(child / "edge_inflow_m2.npy").astype(np.float64).sum()) + (((side - 2) * dx / zoom) ** 2))
    alone = river(alone_dir, "area_m2") / river(parent, "area_m2")
    lift = load(child, "height_m").mean(axis=(1, 3)) - load(parent, "height_m")
    # the parent's ground at the centres of the patch's cells
    coarse = np.load(parent / "height_m.npy").astype(np.float64)
    rows = np.array([np.interp(fine, centre, row) for row in coarse])
    under = np.array([np.interp(fine, centre, column) for column in rows.T]).T
    ring = np.ones(under.shape, bool)
    ring[1:-1, 1:-1] = False
    border = float(np.abs(np.load(child / "height_m.npy") - under)[ring].max())
    # against the same place on the other side of the river, which has no hill
    summit = float(lift[12:20, 28:36].mean() - lift[45:53, 28:36].mean())
    breaks = int(load_audit(child).get("total_breaks", -1))
    return TestResult(
        name="T27 Patch in a parent",
        passed=0.9 <= water <= 1.1 and 0.97 <= balance <= 1.03 and 0.95 <= sediment <= 1.05 and alone <= 0.7 and border <= 5.0 and summit >= 100.0 and breaks == 0,
        measured=f"river {water:.2f} (alone {alone:.2f}), water out / in {balance:.3f}, sediment {sediment:.2f}, border {border:.0f} m, hill {summit:+.0f} m, breaks={breaks}",
        target="river 0.9 to 1.1 of the parent's, alone <= 0.7, balance +- 3 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t28_rebound() -> TestResult:
    # A range wears down. The crust gives back its density over that of the mantle, spread by the plate, so over the whole patch
    # the share must match. A fine level wears in its own way: what it loses more than its parent must come back too. What it
    # loses counts in metres of rock, so loose sediment counts by its density.
    t0 = time.perf_counter()
    n, dx, years = 192, 5000.0, 4.0e6
    base = OUT_ROOT / "t28_rebound"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 500.0 + (4000.0 * np.exp(-(((xx - (n / 2)) / 20.0) ** 2))) + (40.0 * np.sin(xx / 3.0) * np.cos(yy / 4.0))
    uplift = np.full((n, n), 1.0e-4)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, uplift_m_yr=uplift.astype(np.float32))
    flags = ["--layers=uplift,fluvial,diffuse,talus,rebound,lakes", "--steps=200", f"--dt-yr={years / 200.0}", "--base-k=6e-6", "--perturb-m=0", "--fine-perturb-m=0",
             "--cascade-levels=2", "--anchor-block=0", "--fine-response-times=12", "--audit"]
    out_dir = run_patch("T28", flags, patch_dir, base / "out")
    rigid_dir = run_patch("T28 off", [*flags, "--rebound=0"], patch_dir, base / "off")
    inner = (slice(1, -1), slice(1, -1))
    world = load_world(out_dir / "level_0")
    crust = world["crust_kg_per_m3"]
    want = crust / world["mantle_kg_per_m3"]

    def column(level: int) -> np.ndarray:
        folder = out_dir / f"level_{level}"
        return np.load(folder / "bedrock_m.npy").astype(np.float64) + (np.load(folder / "sediment_m.npy").astype(np.float64) * k_SedimentKgPerM3 / crust)

    rise = np.load(out_dir / "level_0" / "rebound_m.npy").astype(np.float64)
    height = np.load(out_dir / "level_0" / "height_m.npy").astype(np.float64)
    taken = (start_m + (uplift * years) + rise - column(0))[inner]
    share = float(rise[inner].mean() / taken.mean())
    sunk = float((height - np.load(rigid_dir / "level_0" / "height_m.npy"))[inner].mean())
    lo = round(json.loads((out_dir / "level_1" / "run.json").read_text())["origin_x_m"] / dx)
    window = (slice(lo, lo + 128), slice(lo, lo + 128))
    child_rise = float(np.load(out_dir / "level_1" / "rebound_m.npy").astype(np.float64).mean() - rise[window].mean())
    child_taken = child_rise + float(column(0)[window].mean() - column(1).mean())
    child = child_rise / child_taken
    breaks = sum(int(load_audit(out_dir / f"level_{level}").get("total_breaks", -1)) for level in (0, 1))
    return TestResult(
        name="T28 Isostatic rebound",
        passed=abs(share - want) <= 0.02 and taken.mean() >= 500.0 and sunk >= 200.0 and abs(child - want) <= 0.1 and child_taken >= 50.0 and breaks == 0,
        measured=f"{share:.3f} of {taken.mean():.0f} m comes back, {sunk:.0f} m higher than without; fine level: {child:.2f} of {child_taken:.0f} m more, breaks={breaks}",
        target=f"{want:.3f} +- 0.02, fine level +- 0.1",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t29_child_starts_with_ice() -> TestResult:
    # A fine level that covers one short step has its parent's glaciers: the same ice must flow down the troughs. The thickness is only
    # a wide check. Our law makes the ice of 312 m cells about half as thick as that of 1250 m cells, a fault that is still open.
    t0 = time.perf_counter()
    n, dx, dt = 192, 1250.0, 50.0
    base = OUT_ROOT / "t29_ice"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 1500.0 + (12.0 * yy) + (900.0 * np.cos(xx * math.pi / 12.0) ** 2)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, sea_level_temp_c=8.0)
    out_dir = run_patch(
        "T29",
        ["--layers=uplift,fluvial,glacial,lakes", "--steps=400", f"--dt-yr={dt}", "--base-k=4.5e-6", f"--fine-response-times={dt * 4.5e-6}", "--glacial-first-level=0",
         "--perturb-m=0", "--fine-perturb-m=0", "--cascade-levels=2", "--anchor-block=0"],
        patch_dir,
        base / "out",
    )
    lo = round(json.loads((out_dir / "level_1" / "run.json").read_text())["origin_x_m"] / dx)
    given = np.load(out_dir / "level_0" / "snapshot" / "ice_m.npy").astype(np.float64)[lo : lo + 128, lo : lo + 128]
    fine = np.load(out_dir / "level_1" / "ice_m.npy").astype(np.float64).reshape(128, 4, 128, 4).mean(axis=(1, 3))
    ratio = float(fine.mean() / given.mean())
    # the strongest flow of each parent row, over blocks as wide as the troughs are apart
    coarse_flux = np.load(out_dir / "level_0" / "ice_flux_m3yr.npy").astype(np.float64)[lo : lo + 128, lo : lo + 128]
    fine_flux = np.load(out_dir / "level_1" / "ice_flux_m3yr.npy").astype(np.float64).reshape(128, 4, 128, 4).max(axis=(1, 3))
    trunk = [float(np.median(flux[16:112, 4:124].reshape(96, 10, 12).max(axis=2))) for flux in (coarse_flux, fine_flux)]
    flow = trunk[1] / trunk[0]
    return TestResult(
        name="T29 Ice of a fine level",
        passed=0.75 <= flow <= 1.35 and 0.4 <= ratio <= 1.15 and given.mean() >= 100.0,
        measured=f"flow in the troughs {flow:.2f} of the parent's, ice {ratio:.2f} ({given.mean():.0f} m mean, {given.max():.0f} m max)",
        target="flow 0.75 to 1.35, ice 0.4 to 1.15",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t30_inherited_lakes() -> TestResult:
    # Lake A crosses the border of the patch, and its outlet lies outside. Lake B lies inside, but the patch starts without its
    # basin. The patch must end with both, at the parent's water levels. The control calls every lake a seasonal pond (the threshold
    # is above their depth), so it hands none down: A drains across the border, and B does not form.
    t0 = time.perf_counter()
    n, dx, zoom, lo = 128, 5000.0, 4, 32
    base = OUT_ROOT / "t30_lakes"

    def ground(x: np.ndarray, y: np.ndarray, with_b: bool) -> np.ndarray:
        def bowl(cx: float, cy: float, radius: float, depth_m: float) -> np.ndarray:
            r2 = (((x - cx) ** 2) + ((y - cy) ** 2)) / (radius * radius)
            return depth_m * np.clip(1.0 - r2, 0.0, 1.0)

        land = 2000.0 - (4.0 * x) + (1.5 * np.abs(y - 64.0))
        return land - bowl(94.0, 46.0, 14.0, 500.0) - (bowl(58.0, 78.0, 9.0, 300.0) if with_b else 0.0)

    centre = np.arange(n) + 0.5
    parent_dir = sp.write_patch(base / "parent", ground(centre[None, :], centre[:, None], True).astype(np.float32), dx_m=dx)
    fine = lo + ((np.arange(64 * zoom) + 0.5) / zoom)
    patch_dir = sp.write_patch(
        base / "patch", ground(fine[None, :], fine[:, None], False).astype(np.float32), dx_m=dx / zoom, origin_x_m=lo * dx, origin_y_m=lo * dx,
    )
    flags = ["--steps=300", "--dt-yr=1000", "--base-k=1e-7", "--perturb-m=0", "--lake-evap-m=0", "--lake-seep-scale=0", "--layers=uplift,fluvial,diffuse,lakes",
             "--audit", "--cascade-levels=2", "--anchor-block=0", f"--parent-dir={parent_dir}"]
    out_dir = run_patch("T30", flags, patch_dir, base / "out")
    off_dir = run_patch("T30 off", [*flags, "--lake-min-depth=1000000"], patch_dir, base / "off")

    def lakes(folder: Path) -> tuple[np.ndarray, np.ndarray]:
        kind = np.load(folder / "lake_kind.npy")
        water = np.load(folder / "water_surface_m.npy").astype(np.float64)
        return (kind[lo : lo + 64, lo : lo + 64], water[lo : lo + 64, lo : lo + 64]) if kind.shape[0] == n else (kind, water)

    parent_kind, parent_water = lakes(out_dir / "level_0")
    child_kind, child_water = lakes(out_dir / "level_1")
    off_state = np.load(off_dir / "level_1" / "lake_state.npy")
    off_wet = np.isin(off_state, (1, 2)) & (np.load(off_dir / "level_1" / "water_surface_m.npy") - np.load(off_dir / "level_1" / "height_m.npy") > 10.0)
    # the halves of the window that hold A and B
    same, level, off = [], [], []
    for part in (slice(0, 32), slice(32, 64)):
        wanted = parent_kind[part] > 1.5
        fine_part = slice(part.start * zoom, part.stop * zoom)
        got = child_kind[fine_part].reshape(32, zoom, 64, zoom)
        cover = (got > 1.5).mean(axis=(1, 3)) > 0.5
        same.append(float((wanted & cover).sum() / max((wanted | cover).sum(), 1)))
        level.append(abs(float(np.median(child_water[fine_part][child_kind[fine_part] > 1.5])) - float(np.median(parent_water[part][wanted]))) if cover.any() else math.inf)
        off.append(float(off_wet[fine_part].sum() / (zoom * zoom) / max(wanted.sum(), 1)))

    off_kind = np.load(off_dir / "level_0" / "lake_kind.npy")
    seasonal = bool((off_kind < 1.5).all()) and int((off_kind == 1.0).sum()) >= int((parent_kind > 1.5).sum())
    breaks = sum(int(load_audit(out_dir / f"level_{k}").get("total_breaks", -1)) for k in (0, 1))
    return TestResult(
        name="T30 Inherited lakes",
        passed=min(same) >= 0.8 and max(level) <= 10.0 and max(off) <= 0.2 and seasonal and breaks == 0,
        measured=f"same cells A {same[0]:.2f} B {same[1]:.2f}, level {level[0]:.1f} / {level[1]:.1f} m, off {off[0]:.2f} / {off[1]:.2f}, seasonal {seasonal}, breaks={breaks}",
        target="cells >= 0.8, level <= 10 m, off <= 0.2 of the parent's",
        elapsed_s=time.perf_counter() - t0,
    )


def _layer_cake(folder: Path) -> Path:
    # Flat layers of 60 to 80 m, no dip, folds or faults, over a granite basement.
    def layer(name: str, family: str, thickness_m: float, erodibility: float) -> dict:
        return {"name": name, "family": family, "thickness_m": thickness_m, "erodibility": erodibility, "diffusivity": 1.0,
                "talus_deg": 40.0, "scree_deg": 35.0, "color": [0.5, 0.5, 0.5]}

    model = {
        "layers": [layer("sand", "sandstone", 80.0, 0.8), layer("shale", "shale_slate", 60.0, 1.6), layer("lime", "limestone", 70.0, 0.9)],
        "basement": layer("granite", "granitic", 0.0, 0.5), "has_basement": True, "basement_depth_m": 3000.0, "datum_m": 1000.0,
        "dip": [0.0, 0.0], "fold_axis": [1.0, 0.0], "shortening": 1.0, "wavelength_m": 20000.0, "sharpness": 0.0, "phase_rad": 0.0,
        "warp_amplitude_m": 0.0, "warp_wavelength_m": 0.0, "plunge_variation": 0.0, "plunge_wavelength_m": 0.0,
        "fault_normal": [0.0, 1.0], "fault_spacing_m": 0.0, "fault_throw_m": 0.0, "seed": 1,
    }
    path = folder / "strata_model.json"
    path.write_text(json.dumps(model, indent=1))
    return path


def test_t31_layers_travel_with_the_rock() -> TestResult:
    # A block rises by 1 km and nothing wears it: the rock at its surface must stay the same. Then a range that wears while it
    # rises: the basement must show where more rock is gone than the 3 km of cover, and nowhere else.
    t0 = time.perf_counter()
    n, dx = 128, 1250.0
    base = OUT_ROOT / "t31_layers"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 1000.0 + (3.0 * xx)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx, uplift_m_yr=np.full((n, n), 1.0e-3, np.float32))
    _layer_cake(patch_dir)
    still = ["--perturb-m=0", "--layers=uplift,lakes", "--dt-yr=10000"]
    first = np.load(run_patch("T31 start", [*still, "--steps=1"], patch_dir, base / "start") / "rock_layer.npy")
    last = np.load(run_patch("T31 risen", [*still, "--steps=100"], patch_dir, base / "risen") / "rock_layer.npy")
    inner = (slice(2, -2), slice(2, -2))
    same = float((first == last)[inner].mean())
    kinds = len(np.unique(first[inner]))

    ridge = 6.0e-3 * np.exp(-(((xx - (n / 2)) / 14.0) ** 2))
    ridge_dir = sp.write_patch(base / "ridge", (500.0 + (0.5 * np.minimum(xx, n - 1 - xx))).astype(np.float32), dx_m=dx, uplift_m_yr=ridge.astype(np.float32))
    _layer_cake(ridge_dir)
    out_dir = run_patch("T31 ridge", ["--perturb-m=5", "--layers=uplift,fluvial,diffuse,talus,lakes", "--steps=300", "--dt-yr=10000", "--base-k=7e-6", "--audit"], ridge_dir, base / "out")
    wear = np.load(out_dir / "wear_m.npy")[inner]
    bare = np.load(out_dir / "rock_layer.npy")[inner] == 3
    core = float(bare[wear > 3300.0].mean()) if (wear > 3300.0).any() else 0.0
    cover = float(bare[wear < 2700.0].mean())
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    return TestResult(
        name="T31 Moving layers",
        passed=same >= 0.98 and kinds >= 3 and core >= 0.98 and cover <= 0.02 and (wear > 3300.0).mean() >= 0.05 and breaks == 0,
        measured=f"{same:.2f} of the risen block keeps its rock, basement in {core:.2f} of the worn core ({(wear > 3300.0).mean():.0%} of the map) and {cover:.2f} outside, breaks={breaks}",
        target="1.00, >= 0.98, <= 0.02",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t32_a_stack_for_each_terrane() -> TestResult:
    # Two terranes side by side on one even slope, granite and shale. Each cell must take the rock of its own terrane, the shale
    # must wear faster, and with --rock-contrast=0 the two must wear alike.
    t0 = time.perf_counter()
    n, dx = 128, 1250.0
    base = OUT_ROOT / "t32_terranes"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=np.full((n, n), 2.0e-4, np.float32))
    west = xx < n / 2
    np.save(patch_dir / "stack_id.npy", np.where(west, 40000.0, 7.0).astype(np.float32))
    np.save(patch_dir / "cover_m.npy", np.zeros((n, n), np.float32))
    cake = json.loads(_layer_cake(patch_dir).read_text())
    rock = {"granitic": 0.25, "shale_slate": 1.4}
    stacks = [{**cake, "stack": tid, "basement": {**cake["basement"], "family": fam, "erodibility": rock[fam]}} for tid, fam in ((7, "shale_slate"), (40000, "granitic"))]
    (patch_dir / "strata_model.json").write_text(json.dumps({"stacks": stacks}))
    flags = ["--perturb-m=5", "--layers=uplift,fluvial,diffuse,talus,lakes", "--steps=200", "--dt-yr=10000", "--base-k=7e-6", "--audit"]
    out_dir = run_patch("T32", flags, patch_dir, base / "out")
    even_dir = run_patch("T32 even", [*flags, "--rock-contrast=0"], patch_dir, base / "even")
    inner = (slice(4, -4), slice(4, -4))
    family = np.load(out_dir / "rock_family.npy")[inner]
    own = float((family == np.where(west, 2, 4)[inner]).mean())
    away = np.abs(xx - (n / 2)) > 12

    def ratio(folder: Path) -> float:
        wear = np.load(folder / "wear_m.npy")
        return float(wear[~west & away][...].mean() / max(wear[west & away].mean(), 1.0e-6))

    contrast, even = ratio(out_dir), ratio(even_dir)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    return TestResult(
        name="T32 Rock of a terrane",
        passed=own >= 0.999 and contrast >= 1.5 and abs(even - 1.0) <= 0.1 and breaks == 0,
        measured=f"{own:.3f} of the cells have the rock of their terrane, shale wears {contrast:.2f} x granite, {even:.2f} x with no contrast, breaks={breaks}",
        target="1.000, >= 1.5, 1.0 +- 0.1",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t33_a_volcano_grows() -> TestResult:
    # One cone on a granite plain erupts from 0.3 to 1.0 My; the run lasts 2 My and the fine level starts at 0.71 My, in the middle. The ledger
    # must book the volume of the eruption, the surface of the cone must be andesite, granite must show where the lava is gone, and the fine
    # level must take over the lava that is there and add the rest. The uplift varies, because an even one rounds the same way in every cell.
    t0 = time.perf_counter()
    n, dx, volume_km3 = 192, 1250.0, 200.0
    base = OUT_ROOT / "t33_volcano"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (300.0 + (4.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=(1.0e-4 * (1.0 + (0.3 * np.sin(xx / 7.0) * np.sin(yy / 9.0)))).astype(np.float32))
    np.save(patch_dir / "stack_id.npy", np.full((n, n), 7.0, np.float32))
    np.save(patch_dir / "cover_m.npy", np.zeros((n, n), np.float32))
    cake = json.loads(_layer_cake(patch_dir).read_text())
    stack = {**cake, "stack": 7, "basement": {**cake["basement"], "family": "granitic", "erodibility": 0.25}}
    (patch_dir / "strata_model.json").write_text(json.dumps({"stacks": [stack]}))
    meta = json.loads((patch_dir / "patch_meta.json").read_text()) if (patch_dir / "patch_meta.json").exists() else {}
    centre = [float(meta.get(key, 0.0)) + (0.5 * n * dx) for key in ("origin_x_m", "origin_y_m")]
    eruption = {"kind": "stratovolcano", "x_m": centre[0], "y_m": centre[1], "start_my": 0.3, "end_my": 1.0, "volume_km3": volume_km3}
    (patch_dir / "eruptions.json").write_text(json.dumps({"eruptions": [eruption]}))
    # Bent flanks have more gullies, and the cone loses 14 % more lava. This test is about the handover, so the ground stays as it is.
    out_dir = run_patch("T33", ["--perturb-m=5", "--level-bend=0", "--start-relief-m=0", "--layers=uplift,fluvial,diffuse,talus,lakes", "--steps=200", "--dt-yr=10000", "--base-k=7e-6", "--fine-response-times=9", "--audit", "--cascade-levels=2"], patch_dir, base / "out")
    coarse, fine = out_dir / "level_0", out_dir / "level_1"

    def booked(folder: Path) -> float:
        return next(p for p in load_audit(folder)["passes"] if p["pass"] == "Uplift")["totals_m3"]["lava"] * 1.0e-9

    lava, family, height = (np.load(coarse / name) for name in ("lava_m.npy", "rock_family.npy", "height_m.npy"))
    andesite = float((family[lava > 200.0] == 1).mean())
    granite = float((family[4:-4, 4:-4][lava[4:-4, 4:-4] <= 0.0] == 2).mean())
    left = [float(np.load(folder / "lava_m.npy").sum()) * cell * cell * 1.0e-9 for folder, cell in ((coarse, dx), (fine, dx / 4.0))]
    late = booked(fine)
    breaks = sum(int(load_audit(folder).get("total_breaks", -1)) for folder in (coarse, fine))
    want_late = volume_km3 * (1.0 - (2.0 - 9.0 / 7.0)) / 0.7
    return TestResult(
        name="T33 A volcano grows",
        passed=abs(booked(coarse) - volume_km3) <= 0.5 and abs(late - want_late) <= 0.03 * want_late and andesite >= 0.99 and granite >= 0.99
        and abs(left[1] - left[0]) <= 0.20 * left[0] and height.max() > 1500.0 and breaks == 0,
        measured=f"{booked(coarse):.1f} km3 of lava booked, {late:.1f} on the fine level; {left[0]:.0f} and {left[1]:.0f} km3 left; peak {height.max():.0f} m; "
        f"andesite on {andesite:.2f} of the cone, granite on {granite:.2f} around it, breaks={breaks}",
        target=f"{volume_km3:.0f}, {want_late:.0f} +- 3 %, within 20 %, > 1500 m, >= 0.99",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t34_folds_grow_where_the_crust_is_squeezed() -> TestResult:
    # Nothing wears here: only uplift and the amplification run, for 1 My. The right half has folds that grow by 0.2 mm/yr at the crest, the left
    # half is a dead belt with none. With a share of 0.5 a crest must rise by 100 m and a trough sink by 100 m, the mean of the land must stay,
    # and the dead half must not move. The squeezed half lies under 3 km of basin fill, which must fold too. With a share of 0 nothing may move. The last pass takes the mean of the whole land off, and these waves
    # do not add up to zero, so every cell of the dead half moves by the same 0.86 m: the limit is 1 % of a crest.
    t0 = time.perf_counter()
    n, dx, rate, share, span_yr = 192, 1250.0, 2.0e-4, 0.5, 1.0e6
    base = OUT_ROOT / "t34_folds"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (300.0 + (4.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    squeezed = xx >= n // 2
    np.save(patch_dir / "fold_growth_m_per_yr.npy", np.where(squeezed, rate * np.sin(2.0 * np.pi * yy * dx / 22000.0), 0.0).astype(np.float32))
    np.save(patch_dir / "basin_fill_km.npy", np.where(squeezed, 3.0, 0.0).astype(np.float32))
    flags = ["--perturb-m=0", "--layers=uplift,amplify,lakes", "--amp-plains-u-rel=0", "--steps=100", "--dt-yr=10000", "--audit"]
    grown_dir = run_patch("T34", [*flags, f"--fold-growth={share}"], patch_dir, base / "grown")
    still_dir = run_patch("T34 off", [*flags, "--fold-growth=0"], patch_dir, base / "still")
    grown, still = (np.load(folder / "height_m.npy") - start_m for folder in (grown_dir, still_dir))
    # away from the border and from the line between the halves, by more than the filter reaches
    fold = grown[40:-40, (n // 2) + 25 : -25]
    dead = grown[2:-2, 2 : (n // 2) - 25]
    want = share * rate * span_yr
    breaks = sum(int(load_audit(folder).get("total_breaks", -1)) for folder in (grown_dir, still_dir))
    return TestResult(
        name="T34 Growing folds",
        passed=abs(fold.max() - want) <= 0.03 * want and abs(fold.min() + want) <= 0.03 * want and abs(grown.mean()) <= 0.1 and abs(dead).max() <= 0.01 * want
        and abs(still).max() <= 0.01 and breaks == 0,
        measured=f"crest {fold.max():+.1f} m, trough {fold.min():+.1f} m, mean {grown.mean():+.3f} m, dead half {abs(dead).max():.2f} m, share 0: {abs(still).max():.3f} m, breaks={breaks}",
        target=f"+-{want:.0f} m +- 3 %, <= 0.1, <= {0.01 * want:.0f}, <= 0.01, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def _t35_ruled_share(folder: Path) -> float:
    # The share of the river from the west border to the east border that runs in the parent's direction for 12 cells or more.
    area = np.load(folder / "area_m2.npy").astype(np.float64)
    water = np.load(folder / "water_surface_m.npy").astype(np.float64)
    n = area.shape[0]
    y, x = np.unravel_index(int(np.argmax(np.where(np.add.outer(np.arange(n), np.arange(n)) < n // 2, area, 0.0))), area.shape)
    ruled, run, count = 0, 0, 0

    while 2 <= y < n - 2 and 2 <= x < n - 2 and count < 4 * n:
        steps = [(dy, dx) for dy in (-1, 0, 1) for dx in (-1, 0, 1) if (dy, dx) != (0, 0)]
        drops = [(water[y, x] - water[y + dy, x + dx]) / math.hypot(dy, dx) for dy, dx in steps]
        dy, dx = steps[int(np.argmax(drops))]
        run = run + 1 if (dy, dx) == (1, 1) else 0
        ruled += 12 if run == 12 else int(run > 12)
        y, x, count = y + dy, x + dx, count + 1

    return ruled / max(count, 1)


def test_t35_rivers_leave_the_grid() -> TestResult:
    # A parent can only hold a river as straight pieces of its own cells. Here one runs at exactly 45 degrees. The fine level got
    # that ruled line, because it copied the ground. Bent ground must bend the river, and must not move the border or the mean.
    # The start relief of a patch and its parent must be the same relief, where the parent can hold it.
    t0 = time.perf_counter()
    n, dx = 192, 1250.0
    base = OUT_ROOT / "t35_grid"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = 3000.0 - (4.0 * (xx + yy)) + np.minimum(30.0 * np.abs(xx - yy), 400.0)
    patch_dir = sp.write_patch(base / "patch", start_m.astype(np.float32), dx_m=dx)
    flags = ["--layers=fluvial,diffuse,lakes", "--steps=200", "--dt-yr=500", "--perturb-m=0", "--fine-perturb-m=0", "--cascade-levels=2", "--anchor-block=0", "--glacial-strength=0",
             "--lake-evap-m=0", "--lake-seep-scale=0", "--stream-n=1", "--base-k=7e-6", f"--fine-response-times={100 * 500 * 7.0e-6}"]
    ruled, mean, edge = [], [], []

    for bend in (0, 1):
        level = run_patch("T35", [*flags, f"--level-bend={bend}"], patch_dir, base / f"bend_{bend}") / "level_1"
        ground = np.load(level / "height_m.npy").astype(np.float64)
        ruled.append(_t35_ruled_share(level))
        mean.append(ground.mean())
        edge.append(np.concatenate([ground[0], ground[-1], ground[:, 0], ground[:, -1]]))

    moved = float(np.abs(edge[1] - edge[0]).max())
    lift = float(mean[1] - mean[0])

    relief = []
    for cell, cells in ((5000.0, 128), (1250.0, 512)):
        plain = sp.write_patch(base / f"plain_{cells}", np.full((cells, cells), 1000.0, np.float32), dx_m=cell)
        out_dir = run_patch("T35 relief", ["--layers=lakes", "--steps=1", "--perturb-m=1e-6", "--start-relief-m=30"], plain, base / f"relief_{cells}")
        relief.append(np.load(out_dir / "height_m.npy").astype(np.float64)[1:-1, 1:-1] - 1000.0)

    long_wave = np.pad(relief[1], 1).reshape(128, 4, 128, 4).mean(axis=(1, 3))[1:-1, 1:-1]
    agree = float(np.corrcoef(long_wave.ravel(), relief[0].ravel())[0, 1])
    height = float(relief[0].std())
    return TestResult(
        name="T35 Rivers leave the grid",
        passed=ruled[0] >= 0.8 and ruled[1] <= 0.35 and moved <= 1.0 and abs(lift) <= 5.0 and agree >= 0.9 and 24.0 <= height <= 36.0,
        measured=f"ruled {ruled[0]:.2f} -> {ruled[1]:.2f}, border moved {moved:.2f} m, mean {lift:+.1f} m; relief {height:.0f} m, shared {agree:.2f}",
        target=">= 0.8 -> <= 0.35, 1 m, 5 m; 24 to 36 m, >= 0.9",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t36_old_faults_heal() -> TestResult:
    # Three faults across an even slope. Healed faults (fault_fresh = 0) wear like rock without soft faults, and with half
    # of the softness left the rock at the faults wears by the mean of new and healed. The run is short: later the faults reach the level of the rivers, and the wear stops to follow K.
    t0 = time.perf_counter()
    n, dx = 96, 1250.0
    base = OUT_ROOT / "t36_healing"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    fault_m = (np.abs(((xx + 16.0) % 32.0) - 16.0) * dx).astype(np.float32)
    flags = ["--perturb-m=5", "--start-relief-m=0", "--layers=uplift,fluvial,diffuse,talus,lakes", "--steps=10", "--dt-yr=2000", "--base-k=7e-6"]
    wear = {}
    for name, fresh, softness in (("new", 1.0, 1), ("half", 0.5, 1), ("healed", 0.0, 1), ("off", 1.0, 0)):
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=dx, uplift_m_yr=np.full((n, n), 2.0e-4, np.float32))
        np.save(patch_dir / "fault_m.npy", fault_m)
        np.save(patch_dir / "fault_fresh.npy", np.full((n, n), fresh, np.float32))
        model = json.loads(_layer_cake(patch_dir).read_text())
        model["params"] = {**model.get("params", {}), "fault_softness": 1.5}
        model["fault_softness"] = 1.5
        (patch_dir / "strata_model.json").write_text(json.dumps(model))
        out_dir = run_patch(f"T36 {name}", [*flags, f"--fault-softness={softness}"], patch_dir, base / name)
        wear[name] = np.load(out_dir / "wear_m.npy")
    at_fault = (fault_m == 0.0) & (yy > 4) & (yy < n - 5) & (xx > 4) & (xx < n - 5)
    mean = {name: float(field[at_fault].mean()) for name, field in wear.items()}
    healed = float(np.abs(wear["healed"] - wear["off"]).max() / wear["off"].max())
    share = (mean["half"] - mean["off"]) / max(mean["new"] - mean["off"], 1.0e-6)
    return TestResult(
        name="T36 Old faults heal",
        passed=healed <= 0.001 and mean["new"] > 1.1 * mean["off"] and 0.35 <= share <= 0.65,
        measured=f"healed against no faults {healed:.2%}, wear {mean['off']:.1f} / {mean['half']:.1f} / {mean['new']:.1f} m, half gives {share:.2f}",
        target="<= 0.1 %, soft >= 1.1 x hard, 0.5 +- 0.15",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t37_deep_basement_hardens() -> TestResult:
    # Bare basement of metamorphic rock (0.55) or shale (1.4) on one slope, rivers alone, a short run: the wear follows K. Where 5 km is
    # gone nothing changes, and 24 and 35 km show gneiss and granulite. The rock never passes the grade at the bottom of the crust.
    # The plain rock is the same with --basement-grade=0.
    t0 = time.perf_counter()
    n, dx = 96, 1250.0
    base = OUT_ROOT / "t37_grade"
    yy, _ = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    flags = ["--perturb-m=5", "--start-relief-m=0", "--layers=fluvial,lakes", "--steps=10", "--dt-yr=2000", "--base-k=7e-6", f"--rock-contrast={k_TestContrast}"]
    rock = {"metamorphic": 0.55, "shale_slate": 1.4}
    wear = {}
    cases = {"plain": ("metamorphic", 35, 3, 0), "young": ("metamorphic", 5, 3, 1), "gneiss": ("metamorphic", 24, 3, 1),
             "granulite": ("metamorphic", 35, 3, 1), "capped": ("metamorphic", 35, 2, 1), "shale": ("shale_slate", 15, 3, 0), "slate": ("shale_slate", 15, 3, 1)}
    for name, (family, worn_km, bottom, dial) in cases.items():
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
        np.save(patch_dir / "cover_m.npy", np.zeros((n, n), np.float32))
        np.save(patch_dir / "exhumation_km.npy", np.full((n, n), worn_km, np.float32))
        np.save(patch_dir / "bottom_grade.npy", np.full((n, n), bottom, np.float32))
        model = json.loads(_layer_cake(patch_dir).read_text())
        model["basement"] = {**model["basement"], "family": family, "erodibility": rock[family]}
        (patch_dir / "strata_model.json").write_text(json.dumps(model))
        out_dir = run_patch(f"T37 {name}", [*flags, f"--basement-grade={dial}"], patch_dir, base / name)
        wear[name] = np.load(out_dir / "wear_m.npy")
    inner = (slice(4, -4), slice(4, -4))
    mean = {name: float(field[inner].mean()) for name, field in wear.items()}
    young = float(np.abs(wear["young"] - wear["plain"]).max() / wear["plain"].max())
    share = {name: mean[name] / mean[of] for name, of in (("gneiss", "plain"), ("granulite", "plain"), ("capped", "plain"), ("slate", "shale"))}
    want = {name: ratio**k_TestContrast for name, ratio in (("gneiss", 0.40 / 0.55), ("granulite", 0.30 / 0.55), ("capped", 0.40 / 0.55), ("slate", 0.70 / 1.4))}
    return TestResult(
        name="T37 Deep basement hardens",
        passed=young <= 0.001 and all(abs(share[name] - want[name]) <= 0.08 for name in want),
        measured=f"5 km of wear changes {young:.2%}, wear against the plain rock " + ", ".join(f"{name} {share[name]:.2f}" for name in want),
        target="<= 0.1 %, " + ", ".join(f"{name} {want[name]:.2f}" for name in want) + " +- 0.08",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t38_only_soil_creeps() -> TestResult:
    # A bare ridge with sharp sides, creep alone. With the soil limit no cell may lose rock faster than soil forms, sediment that is there
    # already moves as before, and the ledger closes. A limit that is far above what creep asks for changes almost nothing.
    t0 = time.perf_counter()
    n, dx, steps, dt = 96, 156.25, 50, 1000.0
    base = OUT_ROOT / "t38_soil"
    _, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (500.0 + 60.0 * np.maximum(12.0 - np.abs(xx - (n / 2)), 0.0)).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
    flags = ["--perturb-m=0", "--start-relief-m=0", "--layers=diffuse,lakes", f"--steps={steps}", f"--dt-yr={dt}", "--diffusivity=0.25", "--audit"]
    wear, lost, breaks = {}, {}, {}
    for name, rate in (("free", 0.0), ("limited", 0.1), ("high", 90.0)):
        out_dir = run_patch(f"T38 {name}", [*flags, f"--soil-rate={rate}"], patch_dir, base / name)
        wear[name] = np.load(out_dir / "wear_m.npy")[4:-4, 4:-4]
        height = np.load(out_dir / "height_m.npy").astype(np.float64)
        lost[name] = float(height.sum() - start_m.astype(np.float64).sum()) / float(wear[name].sum())
        breaks[name] = int(load_audit(out_dir).get("total_breaks", -1))
    most = 0.1e-3 * steps * dt
    near = float(np.abs(wear["high"] - wear["free"]).max() / wear["free"].max())
    return TestResult(
        name="T38 Only soil creeps",
        passed=wear["free"].max() > 1.5 * most and 0.4 * most <= wear["limited"].max() <= 1.02 * most and near <= 0.05
        and all(abs(v) <= 0.01 for v in lost.values()) and not any(breaks.values()),
        measured=f"most wear free {wear['free'].max():.1f} m, limited {wear['limited'].max():.2f} m, high limit differs {near:.1%}, mass error {max(abs(v) for v in lost.values()):.4f}, breaks {sum(breaks.values())}",
        target=f"> {1.5 * most:.1f}, <= {most:.1f}, <= 5 %, <= 0.01, 0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t39_cover_knows_its_rock() -> TestResult:
    # Rivers on one slope for a short time, so the wear follows K. A cover of lava wears as basalt and a cover of basin fill as the middle
    # of sandstone and shale, against bare metamorphic rock and bare shale. With both parts empty the layers of the terrane show.
    t0 = time.perf_counter()
    n, dx, thick = 96, 1250.0, 3000.0
    base = OUT_ROOT / "t39_cover"
    yy, _ = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    flags = ["--perturb-m=5", "--start-relief-m=0", "--layers=fluvial,lakes", "--steps=10", "--dt-yr=2000", "--base-k=7e-6", f"--rock-contrast={k_TestContrast}"]
    cases = {"metamorphic": (0.55, 0, (0, 0)), "shale_slate": (1.4, 0, (0, 0)), "empty": (0.55, thick, (0, 0)),
             "lava": (0.55, thick, (0, thick)), "fill": (0.55, thick, (thick, 0))}
    wear, layer = {}, {}
    for name, (erodibility, cover, parts) in cases.items():
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
        np.save(patch_dir / "cover_m.npy", np.full((n, n), cover, np.float32))
        np.save(patch_dir / "cover_fill_m.npy", np.full((n, n), parts[0], np.float32))
        np.save(patch_dir / "cover_lava_m.npy", np.full((n, n), parts[1], np.float32))
        model = json.loads(_layer_cake(patch_dir).read_text())
        model["basement"] = {**model["basement"], "family": "shale_slate" if name == "shale_slate" else "metamorphic", "erodibility": erodibility}
        (patch_dir / "strata_model.json").write_text(json.dumps(model))
        out_dir = run_patch(f"T39 {name}", [*flags], patch_dir, base / name)
        wear[name] = np.load(out_dir / "wear_m.npy")[4:-4, 4:-4]
        layer[name] = np.load(out_dir / "rock_layer.npy")[4:-4, 4:-4]
    mean = {name: float(field.mean()) for name, field in wear.items()}
    own = float(np.isin(layer["empty"], (0, 1, 2)).mean())
    lava, fill = mean["lava"] / mean["metamorphic"], mean["fill"] / mean["shale_slate"]
    want_lava, want_fill = (0.30 / 0.55) ** k_TestContrast, (1.2 / 1.4) ** k_TestContrast
    named = bool((layer["lava"] == 18).all() and (layer["fill"] == 32).all())
    return TestResult(
        name="T39 Cover knows its rock",
        passed=own >= 0.99 and abs(lava - want_lava) <= 0.08 and abs(fill - want_fill) <= 0.08 and named,
        measured=f"layers of the terrane on {own:.2f} of the empty cover, lava against metamorphic {lava:.2f}, fill against shale {fill:.2f}, layers named {named}",
        target=f">= 0.99, {want_lava:.2f} and {want_fill:.2f} +- 0.08, True",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t47_red_beds_in_dry_basins() -> TestResult:
    # Basin fill that names a stack takes the rock of its layers, and other fill stays plain. The dry fill must wear like a cover of the
    # same layers and like nothing else, lie flat over folded rock, and end where it is thin: then the limestone under it shows. The child
    # level must take over which fill is dry.
    t0 = time.perf_counter()
    n, dx, thick = 160, 1250.0, 3000.0
    base = OUT_ROOT / "t47_red_beds"
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    flags = ["--perturb-m=5", "--start-relief-m=0", "--layers=fluvial,lakes", "--steps=10", "--dt-yr=2000", "--base-k=7e-6", f"--rock-contrast={k_TestContrast}"]
    red, lime = 43, 41
    dry_west = np.where(xx < n / 2, red, 0)
    # the rock of the terrane, the thickness of the fill, the stack of the fill, the lift of the folds
    cases = {"beds": (red, 0.0, 0, 0.0), "dry": (lime, thick, red, 0.0), "folded": (lime, thick, red, 300.0), "wet": (lime, thick, 0, 0.0),
             "sides": (lime, thick, dry_west, 0.0), "thin": (lime, 0.01, red, 0.0)}
    folders = {}
    for name, (stack, fill_m, fill_stack, lift_m) in cases.items():
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
        full = lambda value: np.broadcast_to(np.asarray(value, np.float32), (n, n)).copy()
        np.save(patch_dir / "cover_m.npy", full(thick))
        np.save(patch_dir / "cover_fill_m.npy", full(fill_m))
        np.save(patch_dir / "cover_lava_m.npy", full(0.0))
        np.save(patch_dir / "stack_id.npy", full(stack))
        np.save(patch_dir / "fill_stack_id.npy", full(fill_stack))
        np.save(patch_dir / "layer_lift_m.npy", (lift_m * np.sin(xx / 5.0)).astype(np.float32))
        cake = json.loads(_layer_cake(patch_dir).read_text())
        platform = {**cake, "stack": lime, "layers": [{**cake["layers"][2], "erodibility": 0.55}]}
        (patch_dir / "strata_model.json").write_text(json.dumps({"stacks": [platform, {**cake, "stack": red}]}))
        folders[name] = run_patch(f"T47 {name}", flags, patch_dir, base / name)
    longer = [flag for flag in flags if not flag.startswith(("--steps", "--dt-yr"))] + ["--steps=200", "--dt-yr=8000", "--cascade-levels=2", "--anchor-block=0"]
    child = run_patch("T47 child", longer, base / "patch_sides", base / "child") / "level_1"
    inner = (slice(4, -4), slice(4, -4))
    wear = {name: np.load(folder / "wear_m.npy")[inner] for name, folder in folders.items()}
    layer = {name: np.load(folder / "rock_layer.npy")[inner] for name, folder in folders.items()}
    family = {name: np.load(folder / "rock_family.npy")[inner] for name, folder in folders.items()}
    top = float(wear["beds"].max())
    same = float(np.abs(wear["dry"] - wear["beds"]).max()) / top
    flat = float(np.abs(wear["folded"] - wear["dry"]).max()) / top
    apart = float(np.abs(wear["wet"] - wear["dry"]).max()) / top
    west = (xx < n / 2)[inner]
    named = bool((layer["dry"] == layer["beds"] + 33).all() and (family["dry"] == family["beds"]).all() and (layer["wet"] == 32).all()
                 and (layer["sides"][west] > 32).all() and (layer["sides"][~west] == 32).all())
    under = float((family["thin"] == 5).mean())
    kinds = len(np.unique(layer["dry"]))
    below = np.load(child / "rock_layer.npy")[4:-4, 4:-4]
    handed = sorted(np.unique(below).tolist())
    child_ok = bool((below > 32).any() and (below == 32).any() and (below >= 32).all())
    return TestResult(
        name="T47 Red beds in dry basins",
        passed=same <= 1.0e-2 and flat <= 1.0e-2 and apart >= 0.1 and named and kinds >= 3 and under >= 0.99 and child_ok,
        measured=f"dry fill against the same layers {same:.2%}, over folds {flat:.2%}, against plain fill {apart:.0%}, layers named {named}, {kinds} layers, limestone under thin fill {under:.2f}, child {handed}",
        target="<= 1 %, <= 1 %, >= 10 %, True, 3, >= 0.99, 32 and more",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t40_rock_without_cracks_is_hard() -> TestResult:
    # Bare metamorphic rock on one slope, rivers alone, a short run: the wear follows K. The crushed rock of a belt (10 joints per metre and more)
    # wears as before, and rock with fewer joints by the square root of their number. Rock under a cover does not show its cracks. The
    # reference is the same rock with --cracks=0.
    t0 = time.perf_counter()
    n, dx = 96, 1250.0
    base = OUT_ROOT / "t40_cracks"
    yy, _ = np.mgrid[0:n, 0:n].astype(np.float64)
    start_m = (200.0 + (12.0 * np.minimum(yy, n - 1 - yy))).astype(np.float32)
    flags = ["--perturb-m=5", "--start-relief-m=0", "--layers=fluvial,lakes", "--steps=10", "--dt-yr=2000", "--base-k=7e-6"]
    cases = {"plain": (-1.0, 0, 0), "belt": (1.0, 0, 1), "crushed": (1.4, 0, 1), "massive": (-1.0, 0, 1), "blocky": (0.3, 0, 1), "half": (-1.0, 0, 0.5),
             "cover": (-1.0, 3000, 0), "under": (-1.0, 3000, 1)}
    wear = {}
    for name, (joints, cover, dial) in cases.items():
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
        np.save(patch_dir / "cover_m.npy", np.full((n, n), cover, np.float32))
        np.save(patch_dir / "log_joints_per_m.npy", np.full((n, n), joints, np.float32))
        model = json.loads(_layer_cake(patch_dir).read_text())
        model["basement"] = {**model["basement"], "family": "metamorphic", "erodibility": 0.55}
        (patch_dir / "strata_model.json").write_text(json.dumps(model))
        out_dir = run_patch(f"T40 {name}", [*flags, f"--cracks={dial}"], patch_dir, base / name)
        wear[name] = np.load(out_dir / "wear_m.npy")[4:-4, 4:-4]
    mean = {name: float(field.mean()) for name, field in wear.items()}
    belt = max(float(np.abs(wear[name] - wear["plain"]).max() / wear["plain"].max()) for name in ("belt", "crushed"))
    under = float(np.abs(wear["under"] - wear["cover"]).max() / wear["cover"].max())
    share = {name: mean[name] / mean["plain"] for name in ("massive", "half", "blocky")}
    want = {"massive": 10 ** -1.0, "half": 10 ** -0.5, "blocky": 10 ** -0.35}
    return TestResult(
        name="T40 Rock without cracks is hard",
        passed=belt <= 0.001 and under <= 0.001 and all(abs(share[name] / want[name] - 1.0) <= 0.12 for name in want),
        measured=f"belt and crushed differ {belt:.2%}, under a cover {under:.2%}, wear against the plain rock " + ", ".join(f"{name} {share[name]:.2f}" for name in want),
        target="<= 0.1 %, <= 0.1 %, " + ", ".join(f"{name} {want[name]:.2f}" for name in want) + " +- 12 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t41_soil_creeps_the_same_in_every_direction() -> TestResult:
    # A bare round cone, creep alone, with the soil limit at work. The cone has no direction, so rows and diagonals must lose the same. A limit
    # for each face of a cell alone took 6.7 m along the rows and nothing on the diagonals.
    t0 = time.perf_counter()
    n, dx = 128, 40.0
    base = OUT_ROOT / "t41_cone"
    y, x = np.mgrid[0:n, 0:n] - (n - 1) / 2.0
    r = np.hypot(x, y)
    start_m = (100.0 + 28.0 * np.maximum(56.0 - r, 0.0)).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32))
    flags = ["--perturb-m=0", "--start-relief-m=0", "--layers=diffuse,lakes", "--steps=60", "--dt-yr=1000", "--diffusivity=0.25", "--soil-rate=1"]
    lost = start_m - np.load(run_patch("T41", flags, patch_dir, base / "out") / "height_m.npy")
    angle = np.degrees(np.arctan2(y, x)) % 90.0
    ring = [(r >= k) & (r < k + 10) for k in (10, 20, 30)]
    rows = [float(lost[m & ((angle < 8) | (angle > 82))].mean()) for m in ring]
    diagonals = [float(lost[m & (np.abs(angle - 45) < 8)].mean()) for m in ring]
    worst = max(abs(a / b - 1.0) for a, b in zip(rows, diagonals))
    return TestResult(
        name="T41 Soil creeps the same in every direction",
        passed=min(rows) > 0.1 and worst <= 0.05,
        measured=f"lost along the rows {', '.join(f'{v:.2f}' for v in rows)} m, on the diagonals {', '.join(f'{v:.2f}' for v in diagonals)} m, worst difference {worst:.1%}",
        target="> 0.1 m, <= 5 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t42_ice_does_not_hold_itself_up() -> TestResult:
    # A rough mountain in a warm climate wears down, so its steady glaciers must lose ice with time. Ice that fills hollows of its own surface
    # never gets thinner, and grows while the mountain shrinks.
    t0 = time.perf_counter()
    n, dx = 128, 625.0
    base = OUT_ROOT / "t42_ice"
    y, x = np.mgrid[0:n, 0:n] - (n - 1) / 2.0
    freq = np.hypot(*np.meshgrid(np.fft.fftfreq(n), np.fft.fftfreq(n)))
    band = np.where((freq > 0.02) & (freq < 0.15), np.maximum(freq, 1.0e-9) ** -1.2, 0.0)
    relief = np.fft.ifft2(np.fft.fft2(np.random.default_rng(3).normal(size=(n, n))) * band).real
    cone = np.maximum(5000.0 - (0.10 * dx * np.hypot(x, y)), 0.0)
    start_m = np.maximum(500.0 + cone + (150.0 * relief / relief.std()), 5.0).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=np.zeros((n, n), np.float32), sea_level_temp_c=16)
    flags = ["--perturb-m=2", "--start-relief-m=0", "--layers=fluvial,glacial,lakes", "--dt-yr=5000", "--base-k=1e-6"]
    volume = {}
    for steps in (100, 300):
        out_dir = run_patch(f"T42 {steps}", [*flags, f"--steps={steps}"], patch_dir, base / f"{steps}")
        volume[steps] = float(np.load(out_dir / "ice_m.npy").sum()) * dx * dx / 1.0e9
    grown = volume[300] / volume[100]
    return TestResult(
        name="T42 Ice does not hold itself up",
        passed=grown <= 0.8 and volume[100] > 50.0,
        measured=f"ice after 300 steps against 100: {grown:.2f} ({volume[100]:.0f} km3 at first)",
        target="<= 0.8 (> 50 km3)",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t5_talus_repose() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / "t5_talus"
    talus_deg = 35.0
    start_m = sp.sand_pile(ny, nx, base_m=10.0, spire_height_m=2000.0, spire_size=5)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    out_dir = run_patch(
        "T5",
        [
            "--layers=talus,lakes",
            f"--talus-deg={talus_deg}",
            f"--scree-deg={talus_deg}",
            "--talus-passes=16",
            "--steps=40",
            "--perturb-m=0",
            "--audit",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    audit = load_audit(out_dir)
    total_breaks = int(audit.get("total_breaks", -1))
    slope = compute_steepest_slope(h, dx)
    interior = slope[1 : ny - 1, 1 : nx - 1]
    max_slope = float(interior.max())
    limit = math.tan(math.radians(talus_deg)) + 0.06
    passed = (total_breaks == 0) and (max_slope <= limit)
    return TestResult(
        name="T5 Talus Repose",
        passed=passed,
        measured=f"max_slope={max_slope:.4f} ({math.degrees(math.atan(max_slope)):.1f} deg) breaks={total_breaks}",
        target=f"<= {limit:.4f} (tan35+0.06), breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t6_orographic() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 128, 128, 1000.0
    base = OUT_ROOT / "t6_orographic"
    start_m, precip = sp.gaussian_hill(ny, nx, dx_m=dx, height_m=2000.0, sigma_m=15000.0, precip_val=1.0)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, precip=precip, wind_x=1.0, wind_y=0.0)
    out_dir = run_patch(
        "T6",
        [
            "--layers=orographic,lakes",
            "--orographic-strength=1.0",
            "--steps=1",
            "--perturb-m=0",
        ],
        patch_dir,
        base / "out",
    )
    peff = np.load(out_dir / "precip_eff.npy").astype(np.float64)
    mid = nx // 2
    windward = float(peff[32:96, 16:mid].mean())
    leeward = float(peff[32:96, mid : nx - 16].mean())
    diff = windward - leeward
    mean_all = float(peff.mean())
    min_all = float(peff.min())
    passed = (diff >= 0.15) and (abs(mean_all - 1.0) <= 0.01) and (min_all >= 0.15 - 1.0e-4)
    return TestResult(
        name="T6 Orographic",
        passed=passed,
        measured=f"wind={windward:.3f} lee={leeward:.3f} delta={diff:+.3f} mean={mean_all:.4f} min={min_all:.4f}",
        target="delta>=+0.15, mean=1+-0.01, min>=0.15",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t7_coastal() -> TestResult:
    # A round island of bare rock, 60 m high, wind from the west. Waves must cut every shore, and the west shore most. They stop at the wave
    # base 5 m below the sea, leave the middle alone, and the ledger must book the rock that the map has lost.
    t0 = time.perf_counter()
    n, dx, height_m = 64, 1000.0, 60.0
    base = OUT_ROOT / "t7_coastal"
    start_m, ocean_base_m = sp.circular_island(n, n, dx_m=dx, radius_m=20000.0, height_m=height_m)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, ocean_base_m=ocean_base_m)
    flags = ["--layers=coastal,lakes", "--coastal-strength=1", "--steps=20", "--perturb-m=0", "--start-relief-m=0", "--audit"]
    out_dir = run_patch("T7", flags, patch_dir, base / "out")
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    is_land = ocean_base_m < -1.0e20
    lost = np.where(is_land, start_m - h, 0.0)
    y, x = np.mgrid[0:n, 0:n] - ((n - 1) / 2.0)
    r = np.hypot(x, y)
    shore = is_land & (r > 18.0)
    west, east = (float(lost[shore & side].mean()) for side in (x < -abs(y), x > abs(y)))
    middle = float(np.abs(lost[r < 8.0]).max())
    totals = pass_totals(out_dir, "Coastal")
    booked = totals["removed_land"] - totals["created_land"]
    error = abs(float(lost.sum()) * dx * dx / max(booked, 1.0) - 1.0)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    return TestResult(
        name="T7 Coastal",
        passed=breaks == 0 and east >= 5.0 and west >= 1.5 * east and middle <= 0.01 and h[is_land].min() >= -5.01 and error <= 0.01,
        measured=f"west shore lost {west:.1f} m, east {east:.1f} m, middle {middle:.3f} m, lowest {h[is_land].min():.2f} m, map against ledger {error:.2%}, breaks={breaks}",
        target="east >= 5 m, west >= 1.5 x east, middle 0, lowest >= -5 m, <= 1 %, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t8_resolution_invariance() -> TestResult:
    t0 = time.perf_counter()
    u_rate = 1.0e-3
    base_k = 2.0e-6
    diff_d = 10.0

    stats = []
    for label, n, dx in (("1000m", 64, 1000.0), ("500m", 128, 500.0)):
        base = OUT_ROOT / f"t8_res_{label}"
        start_m, uplift, k_mult, precip = sp.block_uplift(
            n, n, base_m=10.0, uplift_rate=u_rate, k_mult_val=1.0, precip_val=1.0, border_px=1
        )
        patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=uplift, k_mult=k_mult, precip=precip)
        out_dir = run_patch(
            f"T8-{label}",
            [
                "--layers=uplift,fluvial,diffuse,lakes",
                "--deposition-g=0",
                "--channel-head-c-m2=0",
                "--channel-head-km2=0",
                f"--base-k={base_k}",
                f"--diffusivity={diff_d}",
                "--steps=300",
                "--dt-yr=15000",
                "--perturb-m=2.0",
            ],
            patch_dir,
            base / "out",
        )
        h = np.load(out_dir / "height_m.npy").astype(np.float64)
        area = np.load(out_dir / "area_m2.npy").astype(np.float64)
        slope = compute_steepest_slope(h, dx)
        interior = np.zeros((n, n), dtype=bool)
        interior[2 : n - 2, 2 : n - 2] = True
        relief = float(h[interior].mean())
        chan = interior & (area >= 4.0e6) & (slope > 1.0e-6)
        ksn = float(np.mean(slope[chan] * np.sqrt(area[chan]))) if chan.any() else float("nan")
        stats.append((relief, ksn))

    (r1, k1), (r2, k2) = stats
    r_diff = abs(r1 - r2) / max(0.5 * (r1 + r2), 1.0e-9)
    k_diff = abs(k1 - k2) / max(0.5 * (k1 + k2), 1.0e-9)
    passed = (r_diff <= 0.25) and (k_diff <= 0.25)
    return TestResult(
        name="T8 Res Invariance",
        passed=passed,
        measured=f"relief {r1:.0f}/{r2:.0f} ({r_diff*100:.1f}%) ksn {k1:.0f}/{k2:.0f} ({k_diff*100:.1f}%)",
        target="<= 25% diff across 2x dx",
        elapsed_s=time.perf_counter() - t0,
    )


def _range_at_the_sea(n: int) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Rough land with a range in the middle and a sea in the west: start height, uplift and ocean base."""
    _, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    freq = np.hypot(*np.meshgrid(np.fft.fftfreq(n), np.fft.fftfreq(n)))
    band = np.where((freq > 0.01) & (freq < 0.1), np.maximum(freq, 1.0e-9) ** -1.5, 0.0)
    relief = np.fft.ifft2(np.fft.fft2(np.random.default_rng(5).normal(size=(n, n))) * band).real
    sea = xx < 0.2 * n
    land_m = np.maximum(200.0 + (2500.0 * np.exp(-(((xx - (0.6 * n)) / (0.16 * n)) ** 2))) + (150.0 * relief / relief.std()), 5.0)
    return (
        np.where(sea, -200.0, land_m).astype(np.float32),
        np.where(sea, 0.0, 3.0e-4).astype(np.float32),
        np.where(sea, 0.0, sp.LAND_OCEAN_BASE_SENTINEL).astype(np.float32),
    )


def test_t43_the_defaults_keep_the_mass() -> TestResult:
    # The program as we use it: every process, every default, two levels. Each process must move something on one of the levels, and no
    # pass may gain or lose rock, sediment or ice that it does not book.
    t0 = time.perf_counter()
    base = OUT_ROOT / "t43_defaults"
    start_m, uplift, ocean_base = _range_at_the_sea(256)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=1250.0, uplift_m_yr=uplift, ocean_base_m=ocean_base)
    out_dir = run_patch("T43", ["--cascade-levels=2", "--steps=200", "--audit"], patch_dir, base / "out")
    levels = [out_dir / "level_0", out_dir / "level_1"]
    breaks = [int(load_audit(level).get("total_breaks", -1)) for level in levels]
    moved = {}
    for level in levels:
        for entry in load_audit(level)["passes"]:
            moved[entry["pass"]] = max(moved.get(entry["pass"], 0.0), entry["totals_m3"]["abs_moved"])
    wanted = ("Uplift", "Fluvial", "Diffuse", "Talus", "Lateral", "Coastal", "Glacial", "Transport")
    idle = [name for name in wanted if moved.get(name, 0.0) <= 0.0]
    finite = all(bool(np.isfinite(np.load(level / "height_m.npy")).all()) for level in levels)
    return TestResult(
        name="T43 Defaults keep the mass",
        passed=breaks == [0, 0] and not idle and finite,
        measured=f"breaks {breaks[0]} and {breaks[1]}, processes that moved nothing: {', '.join(idle) or 'none'}",
        target="0 and 0, none",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t44_no_direction_is_special() -> TestResult:
    # The same land mirrored, and turned over its diagonal. One step must give the same land. After many steps small differences have moved
    # single rivers, but the mean height must hold. No wind: rain on slopes and waves have a direction.
    t0 = time.perf_counter()
    base = OUT_ROOT / "t44_direction"
    fields = _range_at_the_sea(256)
    turns = {"plain": lambda a: a, "mirror": lambda a: a[:, ::-1], "turn": lambda a: a.T}
    flags = ["--layers=uplift,fluvial,diffuse,talus,lateral,lakes", "--perturb-m=0", "--start-relief-m=0"]
    height = {}
    for name, turn in turns.items():
        start_m, uplift, ocean_base = (np.ascontiguousarray(turn(field)) for field in fields)
        patch_dir = sp.write_patch(base / f"patch_{name}", start_m, dx_m=1250.0, uplift_m_yr=uplift, ocean_base_m=ocean_base)
        for steps in (1, 200):
            out_dir = run_patch(f"T44 {name}", [*flags, f"--steps={steps}"], patch_dir, base / f"{name}_{steps}")
            height[name, steps] = turn(np.load(out_dir / "height_m.npy").astype(np.float64))
    land = fields[2] < -1.0e20
    first = max(float(np.sqrt(np.mean((height[name, 1] - height["plain", 1])[land] ** 2))) for name in ("mirror", "turn"))
    mean = float(height["plain", 200][land].mean())
    drift = max(abs(float((height[name, 200] - height["plain", 200])[land].mean())) / mean for name in ("mirror", "turn"))
    return TestResult(
        name="T44 No direction is special",
        passed=first <= 0.05 and drift <= 0.05,
        measured=f"after 1 step {first * 1000.0:.0f} mm rms, after 200 steps the mean of {mean:.0f} m differs by {drift:.1%}",
        target="<= 50 mm, <= 5 %",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t45_rivers_cut_their_banks() -> TestResult:
    # A river on a gentle valley floor, 1 cell wide between banks 60 m high; only the side cutting runs. The banks beside the river must wear
    # back and leave silt, the ledger must book it, and the rest hardly moves: a river cell is also the bank of the next one downstream, and side
    # streams have banks too.
    t0 = time.perf_counter()
    ny, nx, dx = 65, 128, 1250.0
    base = OUT_ROOT / "t45_banks"
    yy, xx = np.mgrid[0:ny, 0:nx].astype(np.float64)
    row = ny // 2
    away = np.abs(yy - row)
    start_m = (600.0 - (1.0 * xx) + np.where(away > 0, 60.0 + (2.0 * away), 0.0)).astype(np.float32)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx)
    out_dir = run_patch("T45", ["--layers=lateral,lakes", "--steps=20", "--perturb-m=0", "--start-relief-m=0", "--lake-evap-m=0", "--lake-seep-scale=0", "--audit"], patch_dir, base / "out")
    lost = start_m - np.load(out_dir / "height_m.npy").astype(np.float64)
    silt = np.load(out_dir / "sediment_m.npy").astype(np.float64)
    inner = (slice(2, -2), slice(32, -2))
    bank = lost[inner][away[inner] == 1.0]
    far = float(np.abs(lost[inner][away[inner] > 2.0]).max())
    river = float(np.abs(lost[inner][away[inner] == 0.0]).max())
    totals = pass_totals(out_dir, "Lateral")
    error = abs(float(lost[1:-1, 1:-1].sum()) * dx * dx / max(totals["removed_land"] - totals["created_land"], 1.0) - 1.0)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    return TestResult(
        name="T45 Rivers cut their banks",
        passed=breaks == 0 and bank.min() >= 5.0 and max(far, river) <= 0.05 * bank.min() and silt[1:-1, 1:-1].max() > 0.0 and error <= 0.01,
        measured=f"banks lost {bank.min():.1f} to {bank.max():.1f} m, river {river:.3f} m, far land {far:.3f} m, silt {silt[1:-1, 1:-1].max():.1f} m, map against ledger {error:.2%}, breaks={breaks}",
        target=">= 5 m, river and far <= 5 % of it, > 0, <= 1 %, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def test_t46_thin_soil_does_not_soften_rock() -> TestResult:
    # Creep leaves a thin soil on the river beds. The river takes the soil fast and the rock below it at the speed of rock, so a few centimetres
    # of soil may not lower a range much.
    t0 = time.perf_counter()
    base = OUT_ROOT / "t46_thin_soil"
    start_m, uplift, ocean_base = _range_at_the_sea(256)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=1250.0, uplift_m_yr=uplift, ocean_base_m=ocean_base)
    flags = ["--layers=uplift,fluvial,diffuse,talus,lakes", "--perturb-m=0", "--start-relief-m=0", "--diffusivity=0.3", "--steps=200", "--dt-yr=15000", "--base-k=7e-6"]
    land = ocean_base < -1.0e20
    mean, soil = {}, {}
    for factor in (4, 1):
        out_dir = run_patch(f"T46 {factor}", [*flags, f"--sediment-k-factor={factor}"], patch_dir, base / f"factor_{factor}")
        mean[factor] = float(np.load(out_dir / "height_m.npy").astype(np.float64)[land].mean())
        soil[factor] = float(np.median(np.load(out_dir / "sediment_m.npy")[land]))
    lower = 1.0 - (mean[4] / mean[1])
    return TestResult(
        name="T46 Thin soil, hard rock",
        passed=0.0 <= lower <= 0.10 and soil[4] <= 1.0,
        measured=f"mean land {mean[4]:.0f} m, {mean[1]:.0f} m where soil wears like rock ({lower:.1%} lower), median soil {soil[4]:.2f} m",
        target="0 to 10 % lower, soil <= 1 m",
        elapsed_s=time.perf_counter() - t0,
    )


def _fastscape_core(start_m: np.ndarray, uplift: np.ndarray, dx: float, k: float, kd: float, dt_yr: float,
                    steps: int, d8: bool) -> tuple[np.ndarray, np.ndarray]:
    """fastscapelib 0.3.0 run of the core law, set up as e0_reference.py: fixed-value border, MST sink resolver,
    MFD p 1.1 (or single-direction flow when d8), implicit SPL (m 0.5, n 1). Diffusion is explicit with no flux across
    the outer ring, as ours: fastscapelib's ADI eroder uses the fixed border as a sink, which lowered its mean height
    by about 260 m (14 %) on this block. kd dt / dx^2 must stay below 0.25. Returns height and drainage area."""
    h = start_m.astype(np.float64).copy()
    grid = fs.RasterGrid(list(h.shape), [dx, dx], fs.NodeStatus.FIXED_VALUE)
    routers = [fs.SingleFlowRouter(), fs.MSTSinkResolver()]
    if not d8:
        routers.append(fs.MultiFlowRouter(1.1))
    flow = fs.FlowGraph(grid, routers)
    spl = fs.SPLEroder(flow, k, 0.5, 1.0, 1e-5)
    c = kd * dt_yr / (dx * dx)
    assert c < 0.25, "explicit reference diffusion is unstable"
    area = np.zeros_like(h)
    for _ in range(steps):
        h = h + uplift * dt_yr
        flow.update_routes(h)
        area = flow.accumulate(1.0)
        h = h - spl.erode(h, area, dt_yr)
        g = h.copy()
        g[0, :], g[-1, :] = g[1, :], g[-2, :]
        g[:, 0], g[:, -1] = g[:, 1], g[:, -2]
        lap = g[:-2, 1:-1] + g[2:, 1:-1] + g[1:-1, :-2] + g[1:-1, 2:] - 4.0 * g[1:-1, 1:-1]
        h[1:-1, 1:-1] += c * lap
    return h, area


def _t10_case(subdir: str, layers: str, kd: float, d8: bool) -> dict:
    ny, nx, dx = 64, 64, 1000.0
    # One receiver per cell makes both MFD laws equal: (A w)^m (fastscapelib) and A^m w (ours, goSPL).
    flow_args = ["--mfd-p=0"] if d8 else []
    base = OUT_ROOT / (subdir + ("_d8" if d8 else ""))
    u_rate, k, dt_yr, steps = 1.0e-3, 2.0e-6, 15000.0, 400
    start_m, uplift, k_mult, precip = sp.block_uplift(
        ny, nx, base_m=10.0, uplift_rate=u_rate, k_mult_val=1.0, precip_val=1.0, border_px=1
    )
    rng = np.random.default_rng(10)
    noise = rng.uniform(0.0, 2.0, size=(ny, nx)).astype(np.float32)
    noise[0, :] = noise[-1, :] = noise[:, 0] = noise[:, -1] = 0.0
    start_m = (start_m + noise).astype(np.float32)
    # fastscapelib has no frost band (near -2 C it raises K and D): a hot sea level keeps it above the relief.
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=uplift, k_mult=k_mult, precip=precip,
                               sea_level_temp_c=200.0)
    out_dir = run_patch(
        "T10",
        [
            f"--layers={layers},lakes",
            "--soil-rate=0",
            "--deposition-g=0",
            "--headwater-m=0",
            "--channel-head-c-m2=0",
            "--channel-head-km2=0",
            "--stream-n=1", f"--base-k={k}",
            f"--diffusivity={kd}",
            # fastscapelib diffuses linearly: a steep threshold keeps the Roering factor near 1.
            "--talus-deg=80",
            # fastscapelib cuts sediment and bedrock at one K.
            "--sediment-k-factor=1",
            f"--steps={steps}",
            f"--dt-yr={dt_yr}",
            "--perturb-m=0",
            "--audit",
        ] + flow_args,
        patch_dir,
        base / "out",
    )
    h_gpu = np.load(out_dir / "height_m.npy").astype(np.float64)
    a_gpu = np.load(out_dir / "area_m2.npy").astype(np.float64)
    breaks = int(load_audit(out_dir).get("total_breaks", -1))
    h_ref, a_ref = _fastscape_core(start_m, uplift.astype(np.float64), dx, k, kd, dt_yr, steps, d8)

    inner = np.zeros((ny, nx), dtype=bool)
    inner[3 : ny - 3, 3 : nx - 3] = True
    relief_ref = float(h_ref[inner].max() - 10.0)

    def river_ksn(h: np.ndarray, area: np.ndarray) -> float:
        slope = compute_steepest_slope(h, dx)
        chan = inner & (area >= 1.6e7) & (slope > 1.0e-6)
        return float(np.median(slope[chan] * np.sqrt(area[chan])))

    return {
        "breaks": breaks,
        "mean_rel": float(np.mean(h_gpu[inner]) - np.mean(h_ref[inner])) / float(np.mean(h_ref[inner]) - 10.0),
        "rms_rel": float(np.sqrt(np.mean((h_gpu[inner] - h_ref[inner]) ** 2))) / relief_ref,
        "ksn_gpu": river_ksn(h_gpu, a_gpu),
        "ksn_ref": river_ksn(h_ref, a_ref),
        "mean_gpu": float(np.mean(h_gpu[inner])),
        "mean_ref": float(np.mean(h_ref[inner])),
    }


def test_t10_fastscape_core() -> TestResult:
    """Differential test of the core solvers against fastscapelib, same patch and start height, 6 My to steady
    state, single-direction flow (D8) on both sides. The two codes use different MFD laws: fastscapelib cuts with
    (A w)^m, we cut with A^m w (the goSPL form, kept on purpose, so one channel's cut does not depend on how the grid
    splits its flow). With one receiver they are equal, so D8 compares the solvers only.
    Run F (uplift, fluvial): median ksn of rivers over 16 km2 within 5 %. Run C (plus diffuse, kd 10): mean height
    within 10 %. Run M (run C with MFD p 1.1) is reported, not gated: it shows the law difference (+82 % on
    2026-12-20)."""
    t0 = time.perf_counter()
    f = _t10_case("t10_fastscape_fluvial", "uplift,fluvial", 0.0, True)
    c = _t10_case("t10_fastscape_core", "uplift,fluvial,diffuse", 10.0, True)
    m = _t10_case("t10_fastscape_core", "uplift,fluvial,diffuse", 10.0, False)
    ksn_rel = abs(f["ksn_gpu"] - f["ksn_ref"]) / f["ksn_ref"]
    breaks = f["breaks"] + c["breaks"] + m["breaks"]
    passed = breaks == 0 and ksn_rel <= 0.05 and abs(c["mean_rel"]) <= 0.10
    return TestResult(
        name="T10 fastscapelib core",
        passed=passed,
        measured=(f"F ksn {f['ksn_gpu']:.0f}/{f['ksn_ref']:.0f}; C mean {c['mean_rel']*100:+.1f}% "
                  f"rms {c['rms_rel']*100:.1f}%; M(MFD) mean {m['mean_rel']*100:+.0f}% breaks={breaks}"),
        target="D8: F ksn<=5%, C mean<=10%, breaks=0",
        elapsed_s=time.perf_counter() - t0,
    )


def main() -> int:
    if not EXE_PATH.exists():
        print(f"ERROR: PlanetErosionPatch.exe not found at {EXE_PATH}", file=sys.stderr)
        return 1

    start_all = time.perf_counter()
    results: list[TestResult] = []
    wanted = sys.argv[1:]

    # Each test writes to its own folder and runs its own processes, so they run side by side. The slow ones start first.
    # The exact area solver was removed on 2026-12-20 (it left cells far from a divide at one cell of area).
    tests: list[Callable[[], TestResult]] = [
        test_t10_fastscape_core,
        test_t3_stream_power,
        test_t8_resolution_invariance,
        test_t16_cascade_edge,
        test_t18_border_inlet,
        test_t11_sediment_steady_state,
        test_t12_roering_hillslope,
        test_t1_drainage_area,
        test_t2_depression_fill,
        test_t4_diffusion_parabola,
        test_t5_talus_repose,
        test_t6_orographic,
        test_t7_coastal,
        test_t13_lake_water_balance,
        test_t14_single_outlet,
        test_t15_bridged_lake,
        test_t17_border_water,
        test_t19_subsided_coast,
        test_t20_lake_into_lake,
        test_t21_long_river,
        test_t22_closed_basin_sediment,
        test_t23_river_under_ice,
        test_t24_glacier_overdeepening,
        test_t25_wall_wear_at_two_cell_sizes,
        test_t26_child_follows_parent_rain,
        test_t27_patch_under_parent,
        test_t28_rebound,
        test_t29_child_starts_with_ice,
        test_t30_inherited_lakes,
        test_t31_layers_travel_with_the_rock,
        test_t32_a_stack_for_each_terrane,
        test_t33_a_volcano_grows,
        test_t34_folds_grow_where_the_crust_is_squeezed,
        test_t35_rivers_leave_the_grid,
        test_t36_old_faults_heal,
        test_t37_deep_basement_hardens,
        test_t38_only_soil_creeps,
        test_t39_cover_knows_its_rock,
        test_t40_rock_without_cracks_is_hard,
        test_t41_soil_creeps_the_same_in_every_direction,
        test_t42_ice_does_not_hold_itself_up,
        test_t43_the_defaults_keep_the_mass,
        test_t44_no_direction_is_special,
        test_t45_rivers_cut_their_banks,
        test_t46_thin_soil_does_not_soften_rock,
        test_t47_red_beds_in_dry_basins,
        test_t48_steepness_power,
    ]

    # Names on the command line select tests: test_erosion_passes.py t21 t22
    if wanted:
        tests = [test for test in tests if test.__name__.split("_")[1] in wanted]

    with ThreadPoolExecutor(max_workers=k_ParallelTests) as pool:
        futures = [pool.submit(test) for test in tests]

        for test, future in zip(tests, futures):
            try:
                outcome = future.result()
            except Exception as error:  # a crash is one failure, not the end of the suite
                name = test.__name__.split("_", 1)[1]
                outcome = TestResult(name=name.replace("t", "T", 1).replace("_", " "), passed=False, measured=str(error)[:600], target="no crash", elapsed_s=0.0)

            results.append(outcome)

    results.sort(key=lambda result: int(result.name[1:].split()[0]))

    total_s = time.perf_counter() - start_all
    print(f"{'Test':<22} {'Status':<6} {'Time':>6}  {'Measured':<52} {'Target'}")
    print("-" * 124)
    for r in results:
        status = "PASS" if r.passed else "FAIL"
        print(f"{r.name:<22} {status:<6} {r.elapsed_s:>5.2f}s  {r.measured:<52} {r.target}")
    print("-" * 124)
    passed_count = sum(1 for r in results if r.passed)
    print(f"Summary: {passed_count}/{len(results)} passed in {total_s:.2f}s")
    return 0 if passed_count == len(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
