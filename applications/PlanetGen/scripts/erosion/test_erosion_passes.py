"""Isolated pass validation tests (T1-T9) for PlanetErosionPatch.

Runs each synthetic patch test against analytic/reference answers, prints a
pass/fail summary table, and exits 0 if every test passes or 1 otherwise.
"""

from __future__ import annotations

import json
import math
import os
import subprocess
import sys
import time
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
EXE_PATH = RELEASE_DIR / "PlanetErosionPatch.exe"
OUT_ROOT = REPO_ROOT / "build" / "planetgen_captures" / "2026-12-20" / "synth_tests"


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
        cwd=str(RELEASE_DIR),
        env=env,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"{test_name}: PlanetErosionPatch exited {proc.returncode}\n"
            f"CMD: {' '.join(cmd)}\nSTDOUT:\n{proc.stdout[-2000:]}\nSTDERR:\n{proc.stderr[-2000:]}"
        )
    return out_dir


def load_audit(out_dir: Path) -> dict:
    return json.loads((out_dir / "audit.json").read_text(encoding="utf-8"))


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
        ["--layers=none", "--steps=1", "--perturb-m=0", "--area-mode=exact", "--area-passes=16", "--mfd-p=0"],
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
        ["--layers=none", "--steps=1", "--perturb-m=0", "--fill-passes=16"],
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


def _run_t3_steady_state(area_mode: str, subdir: str) -> tuple[float, float, int, float, Path]:
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / subdir
    u_rate = 1.0e-3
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
        f"T3-{area_mode}",
        [
            "--layers=uplift,fluvial",
            "--lake-fill=0",
            "--channel-head-c-m2=0",
            "--channel-head-km2=0",
            f"--base-k={base_k}",
            f"--area-mode={area_mode}",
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


def test_t3_stream_power(area_mode: str = "exact", label: str = "T3 Stream Power ksn", subdir: str = "t3_stream_power") -> tuple[TestResult, float]:
    t0 = time.perf_counter()
    ksn_mean, theta, total_breaks, n_chan, _ = _run_t3_steady_state(area_mode, subdir)
    target_ksn = 500.0
    rel_err = abs(ksn_mean - target_ksn) / target_ksn
    passed = (total_breaks == 0) and (rel_err <= 0.15) and (0.35 <= theta <= 0.65)
    return (
        TestResult(
            name=label,
            passed=passed,
            measured=f"ksn={ksn_mean:.1f} ({rel_err*100:.1f}%) theta={theta:.3f} breaks={total_breaks} n={int(n_chan)}",
            target="ksn=500+-15%, theta in [0.35,0.65], breaks=0",
            elapsed_s=time.perf_counter() - t0,
        ),
        ksn_mean,
    )


def test_t4_diffusion_parabola() -> TestResult:
    t0 = time.perf_counter()
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / "t4_diffusion"
    u_rate = 1.0e-3
    diff_d = 200.0
    start_m, uplift = sp.ridge_1d(ny, nx, base_m=0.0, uplift_rate=u_rate, border_x=1)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, uplift_m_yr=uplift)
    out_dir = run_patch(
        "T4",
        [
            "--layers=uplift,diffuse",
            f"--diffusivity={diff_d}",
            "--steps=400",
            "--dt-yr=25000",
            "--perturb-m=0",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    # All 4 domain borders are fixed to border_h (0.5 m min-height clamp in PlanetErosionPatch),
    # so the analytic steady state is the 2D Poisson solution -D * laplacian(h) = U on [0, a]^2.
    border_h = float(h[0, 0])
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
        measured=f"rms={rms:.1f} m ({rms_pct*100:.2f}% of peak {peak:.0f} m), h_mid={h[31,31]:.0f} m",
        target="RMS <= 5.0% of 2D Poisson peak",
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
            "--layers=talus",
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
            "--layers=orographic",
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
    t0 = time.perf_counter()
    ny, nx, dx = 64, 64, 1000.0
    base = OUT_ROOT / "t7_coastal"
    start_m, ocean_base_m = sp.circular_island(ny, nx, dx_m=dx, radius_m=20000.0, height_m=500.0)
    patch_dir = sp.write_patch(base / "patch", start_m, dx_m=dx, ocean_base_m=ocean_base_m)
    out_dir = run_patch(
        "T7",
        [
            "--layers=coastal",
            "--coastal-strength=1.0",
            "--steps=20",
            "--perturb-m=0",
            "--audit",
        ],
        patch_dir,
        base / "out",
    )
    h = np.load(out_dir / "height_m.npy").astype(np.float64)
    audit = load_audit(out_dir)
    coastal_breaks = audit_pass_breaks(audit, "Coastal")
    is_land = ocean_base_m < -1.0e20
    net_delta = float((h[is_land] - start_m[is_land].astype(np.float64)).sum())
    passed = (coastal_breaks == 0) and (net_delta <= 0.0)
    return TestResult(
        name="T7 Coastal",
        passed=passed,
        measured=f"net_land_dh={net_delta:.2f} m*px coastal_breaks={coastal_breaks}",
        target="net_land_dh<=0, breaks=0",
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
                "--layers=uplift,fluvial,diffuse",
                "--lake-fill=0",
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


def test_t9_planted_bug_self_check(t3_ksn: float) -> TestResult:
    t0 = time.perf_counter()
    wrong_target = 250.0
    rel_err = abs(t3_ksn - wrong_target) / wrong_target
    caught = rel_err > 0.15
    return TestResult(
        name="T9 Planted-Bug Check",
        passed=caught,
        measured=f"ksn={t3_ksn:.1f} vs wrong=250.0 ({rel_err*100:.1f}%)",
        target="must FAIL 15% check",
        elapsed_s=time.perf_counter() - t0,
    )


def main() -> int:
    if not EXE_PATH.exists():
        print(f"ERROR: PlanetErosionPatch.exe not found at {EXE_PATH}", file=sys.stderr)
        return 1

    start_all = time.perf_counter()
    results: list[TestResult] = []

    results.append(test_t1_drainage_area())
    results.append(test_t2_depression_fill())
    t3_res, _t3_exact_ksn = test_t3_stream_power("exact", "T3 Stream Power (exact)", "t3_stream_power")
    results.append(t3_res)
    t3b_res, t3_jacobi_ksn = test_t3_stream_power("jacobi", "T3b Stream Power (jacobi)", "t3b_stream_power_jacobi")
    results.append(t3b_res)
    results.append(test_t4_diffusion_parabola())
    results.append(test_t5_talus_repose())
    results.append(test_t6_orographic())
    results.append(test_t7_coastal())
    results.append(test_t8_resolution_invariance())
    results.append(test_t9_planted_bug_self_check(t3_jacobi_ksn))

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
