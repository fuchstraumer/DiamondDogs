"""Analytic pass/fail unit tests and planted-bug self-checks for measure_dem.py."""

from __future__ import annotations

import math
import os
import sys
import unittest

import fastscapelib as fs
import numpy as np

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import measure_dem as md


def _make_fluvial_steady_state(
    ny: int = 96,
    nx: int = 96,
    dx_m: float = 250.0,
    ksn_true: float = 120.0,
    theta_ref: float = 0.45,
    a0_m2: float = 1e6,
) -> np.ndarray:
    """Build a synthetic 1D-draining surface whose elevation follows z = z0 + ksn * chi exactly.

    Because flow is strictly monotonic westward (all rows identical), recomputing
    D8 routes on z recovers the exact same flow tree, so measure_grid must recover
    ksn_true and chi_r2 ~ 1.0.
    """
    yy, xx = np.mgrid[0:ny, 0:nx]
    # Purely eastward-rising ramp so every cell routes straight West to x=0.
    h_init = xx.astype(np.float64) * dx_m

    grid = fs.RasterGrid([ny, nx], [dx_m, dx_m], fs.RasterBoundaryStatus(fs.NodeStatus.FIXED_VALUE))
    fg = fs.FlowGraph(grid, [fs.SingleFlowRouter(), fs.PFloodSinkResolver()])
    fg.update_routes(np.ascontiguousarray(h_init, dtype=np.float64))
    area = fg.accumulate(1.0)
    impl = fg.impl()
    receivers = np.asarray(impl.receivers[:, 0], dtype=np.int64).copy()
    receivers_dist = np.asarray(impl.receivers_distance[:, 0], dtype=np.float64).copy()
    dfs_indices = np.asarray(impl.dfs_indices, dtype=np.int64).copy()

    chi, _, _, _ = md.compute_chi_and_lengths(
        receivers, receivers_dist, dfs_indices, area.ravel(), dx_m, theta_ref=theta_ref, a0_m2=a0_m2
    )
    # Assign exact steady-state elevation z = z0 + ksn * chi.
    z = 10.0 + ksn_true * chi.reshape(ny, nx)
    # Slight cross-row nudge at y borders isn't needed; make top/bottom rows higher only if desired.
    return z


class TestMeasureDem(unittest.TestCase):
    def test_tilted_plane(self) -> None:
        ny, nx = 128, 128
        dx_m = 250.0
        target_deg = 20.0
        slope = math.tan(math.radians(target_deg))
        _, xx = np.mgrid[0:ny, 0:nx]
        # Increases eastward (+x), so steepest descent flows strictly westward (W).
        h = slope * (xx * dx_m)

        rec = md.measure_grid(h, dx_m, name="tilted_plane", channel_km2=1.0)

        # Slope mode 1-deg bin center is within 0.6 deg of target (e.g. [19,20)->19.5 or [20,21)->20.5).
        self.assertAlmostEqual(rec["slope_mode_deg"], target_deg, delta=0.6)
        self.assertAlmostEqual(rec["slope_deg"]["p50"], target_deg, delta=0.1)
        self.assertAlmostEqual(rec["slope_gt_35_frac"], 0.0, places=6)
        self.assertAlmostEqual(rec["slope_gt_40_frac"], 0.0, places=6)

        # Single flow direction: 100% West (since z increases with +x).
        fd = rec["drainage"]["flow_direction"]
        self.assertAlmostEqual(fd["fractions"]["W"], 1.0, places=6)
        self.assertAlmostEqual(fd["cardinal_frac"], 1.0, places=6)
        self.assertAlmostEqual(fd["diagonal_frac"], 0.0, places=6)
        self.assertIsNone(fd["anisotropy_max_over_min"])

        # Hypsometric integral for a linear ramp is 0.50; curve is linear from 1.0 -> 0.0.
        self.assertAlmostEqual(rec["hypsometric_integral"], 0.50, delta=0.01)
        hc = rec["hypsometric_curve"]
        self.assertEqual(len(hc), 11)
        self.assertAlmostEqual(hc[0], 1.0, delta=1e-6)
        self.assertAlmostEqual(hc[5], 0.5, delta=0.01)
        self.assertAlmostEqual(hc[10], 0.0, delta=1e-6)

    def test_radial_cone(self) -> None:
        ny, nx = 257, 257
        dx_m = 250.0
        half = (nx - 1) // 2
        yy, xx = np.mgrid[0:ny, 0:nx]
        r = np.hypot((xx - half) * dx_m, (yy - half) * dx_m)
        radius = half * dx_m
        height = 1000.0
        h = np.maximum(0.0, height * (1.0 - r / radius))

        # Use a circular mask inside radius to avoid flat zero corners dominating HI.
        rec = md.measure_grid(h, dx_m, name="radial_cone", ocean_threshold_m=0.0, channel_km2=1.0)

        fd = rec["drainage"]["flow_direction"]
        self.assertIsNotNone(fd["anisotropy_max_over_min"])
        self.assertLess(fd["anisotropy_max_over_min"], 1.5)

        # Analytic HI of a right circular cone is 1/3 ~ 0.333.
        self.assertAlmostEqual(rec["hypsometric_integral"], 1.0 / 3.0, delta=0.02)

    def test_fluvial_steady_state_chi(self) -> None:
        ksn_true = 120.0
        theta_ref = 0.45
        h = _make_fluvial_steady_state(ny=96, nx=96, dx_m=250.0, ksn_true=ksn_true, theta_ref=theta_ref)

        rec = md.measure_grid(h, 250.0, name="steady_state", channel_km2=0.5, theta_ref=theta_ref)
        dr = rec["drainage"]

        self.assertIsNotNone(dr["ksn_m_09"])
        self.assertIsNotNone(dr["chi_r2"])
        rel_err = abs(dr["ksn_m_09"] - ksn_true) / ksn_true
        self.assertLess(rel_err, 0.05, msg=f"ksn={dr['ksn_m_09']:.2f} vs true={ksn_true:.2f}")
        self.assertGreater(dr["chi_r2"], 0.98, msg=f"chi_r2={dr['chi_r2']:.4f}")
        self.assertIsNotNone(dr["hack_exponent"])
        self.assertEqual(len(dr["width_function_16"]), 16)
        self.assertAlmostEqual(sum(dr["width_function_16"]), 1.0, delta=1e-6)

    def test_synthetic_sine_ridges_psd_peak(self) -> None:
        ny, nx = 256, 256
        dx_m = 250.0
        wl_true_km = 4.0
        wl_true_m = wl_true_km * 1000.0
        yy, xx = np.mgrid[0:ny, 0:nx]
        # Strong 4 km sine ridges rotated slightly to avoid single-axis artifact, plus mild red noise.
        theta = math.radians(23.0)
        u = (xx * math.cos(theta) + yy * math.sin(theta)) * dx_m
        rng = np.random.default_rng(42)
        noise = rng.normal(0.0, 2.0, size=(ny, nx))
        h = 100.0 * np.sin(2.0 * math.pi * u / wl_true_m) + noise

        rec = md.measure_grid(h, dx_m, name="sine_ridges", channel_km2=1.0)
        ps = rec["power_spectrum"]

        self.assertIsNotNone(ps["spectral_peak_wl_km"])
        self.assertEqual(len(ps["wavenumber_per_km"]), len(ps["psd_m4"]))
        rel_err = abs(ps["spectral_peak_wl_km"] - wl_true_km) / wl_true_km
        self.assertLess(
            rel_err,
            0.15,
            msg=f"spectral_peak_wl_km={ps['spectral_peak_wl_km']:.3f} vs true={wl_true_km:.3f}",
        )

    def test_planted_bug_self_check(self) -> None:
        """Verify our assertions catch a planted perturbation in ksn and HI."""
        ksn_true = 120.0
        h = _make_fluvial_steady_state(ny=96, nx=96, dx_m=250.0, ksn_true=ksn_true, theta_ref=0.45)
        rec = md.measure_grid(h, 250.0, name="planted_bug", channel_km2=0.5, theta_ref=0.45)

        # Planted bug 1: scale ksn by 1.20x (20% bias) -> must fail the 5% tolerance.
        perturbed_ksn = rec["drainage"]["ksn_m_09"] * 1.20
        with self.assertRaises(AssertionError):
            self.assertLess(abs(perturbed_ksn - ksn_true) / ksn_true, 0.05)

        # Planted bug 2: shift HI by +0.10 -> must fail the 0.02 cone tolerance.
        ny, nx = 129, 129
        dx_m = 250.0
        _, xx = np.mgrid[0:ny, 0:nx]
        plane = np.tan(math.radians(15.0)) * xx * dx_m
        plane_rec = md.measure_grid(plane, dx_m, name="plane_bug", channel_km2=1.0)
        perturbed_hi = plane_rec["hypsometric_integral"] + 0.10
        with self.assertRaises(AssertionError):
            self.assertAlmostEqual(perturbed_hi, 0.50, delta=0.02)

    def test_markdown_table_contains_new_columns(self) -> None:
        ny, nx = 64, 64
        dx_m = 250.0
        _, xx = np.mgrid[0:ny, 0:nx]
        h = 0.2 * xx * dx_m
        rec = md.measure_grid(h, dx_m, name="smoke", level=1, channel_km2=1.0)
        table = md.to_markdown_table([rec])
        for col in ("ksn", "chi_R2", "Mode(deg)", "Card%", "Aniso", "PSD_beta", "Hack_h"):
            self.assertIn(col, table)


if __name__ == "__main__":
    unittest.main(verbosity=2)
