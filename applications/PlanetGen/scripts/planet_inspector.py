"""Local dark-theme browser inspector for PlanetGen capture sequences, MP4s, and .pghp telemetry dumps.

Usage:
    python applications/PlanetGen/scripts/planet_inspector.py [captures_root] [--port 8765] [--no-browser]

Features:
    - Auto-discovers PNG capture sequences (regression runs + animation frame dumps) and MP4 videos
    - Threaded HTTP server with Range requests (smooth MP4 seeking) and immutable-friendly caching
    - Exact GPU-faithful inverse projections (RenderMap.slang) + HealpixVecToPix (HEALPix.slang)
    - Live /api/probe and /api/probe_box queries directly against native .pghp binary HEALPix dumps
"""

from __future__ import annotations

import argparse
import functools
import http.server
import json
import math
import mimetypes
import os
import re
import socketserver
import sys
import threading
import urllib.parse
import webbrowser
from collections import OrderedDict
from typing import Any

import numpy as np

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import planet_healpix_analysis as pha

TWO_PI = 2.0 * math.pi
HALF_PI = 0.5 * math.pi
INV_HALF_PI = 1.0 / HALF_PI

SHORT_PROJ_MAP = {
    "ee": "equal_earth",
    "eq": "equirectangular",
    "mo": "mollweide",
    "or": "orthographic",
    "pn": "polar_north",
    "ps": "polar_south",
}

KNOWN_PROJECTIONS = {
    "equirectangular",
    "equal_earth",
    "mollweide",
    "orthographic",
    "polar_north",
    "polar_south",
}

OROGENY_NAMES = {
    0: "None",
    1: "Andean",
    2: "Himalayan",
    3: "IslandArc",
    4: "Volcanic",
}

FRONT_NAMES = {
    0: "None",
    1: "SubductionOverlap",
    2: "SubductionBorder",
    3: "Collision",
}

# Match patterns like:
#   age_equal_earth_0400.png
#   plates_polar_north_0400.png
#   age_ee_0012.png
#   atlas_0200.png
_PNG_RE_FULL = re.compile(
    r"^(?P<layer>[a-zA-Z0-9]+)_(?P<proj>equirectangular|equal_earth|mollweide|orthographic|polar_north|polar_south)_(?P<idx>\d{3,6})\.png$"
)
_PNG_RE_SHORT = re.compile(
    r"^(?P<layer>[a-zA-Z0-9]+)_(?P<proj>ee|eq|mo|or|pn|ps)_(?P<idx>\d{3,6})\.png$"
)
_PNG_RE_BARE = re.compile(r"^(?P<layer>[a-zA-Z0-9]+)_(?P<idx>\d{3,6})\.png$")
_PGHP_RE = re.compile(r"^state_(?P<idx>\d{3,6})\.pghp$")
_MP4_RE = re.compile(
    r"^(?P<prefix>.+?)_(?P<layer>atlas|plates|age|elevation|relief|thickness|fronts|boundaries|tiles|plumes|voronoi|raw)(?:_(?P<res>\d+))?\.mp4$",
    re.IGNORECASE,
)


def _spread_bits_16(v: int) -> int:
    v &= 0xFFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def _wrap_longitude(lon: float) -> float:
    return lon - TWO_PI * math.floor((lon + math.pi) / TWO_PI)


def project_uv_to_sphere(
    u: float,
    v: float,
    projection: str,
    width: int,
    height: int,
    center_lon_rad: float = 0.0,
    center_lat_rad: float = 0.0,
) -> tuple[bool, float, float, float, float, float]:
    """Exact transcription of ProjectUvToSphere from RenderMap.slang.

    Returns (valid, x, y, z, lat_rad, lon_rad).
    """
    if projection == "equirectangular":
        lon = _wrap_longitude(center_lon_rad + (u - 0.5) * TWO_PI)
        lat = (0.5 - v) * math.pi
        cl = math.cos(lat)
        return True, cl * math.cos(lon), cl * math.sin(lon), math.sin(lat), lat, lon

    map_aspect = float(width) / max(float(height), 1.0)

    if projection == "equal_earth":
        a1 = 1.340264
        a2 = -0.081106
        a3 = 0.000893
        a4 = 0.003796
        m_factor = 0.8660254037844386
        max_theta = math.pi / 3.0
        mt2 = max_theta * max_theta
        mt6 = mt2 * mt2 * mt2
        y_max = max_theta * (a1 + a2 * mt2 + mt6 * (a3 + a4 * mt2))
        x_max = (4.0 * m_factor * math.pi) / (3.0 * a1)
        proj_aspect = x_max / y_max

        nx = (u - 0.5) * 2.0
        ny = (0.5 - v) * 2.0
        if map_aspect > proj_aspect:
            nx *= map_aspect / proj_aspect
        else:
            ny *= proj_aspect / map_aspect

        x = nx * x_max
        y = ny * y_max
        if abs(y) > y_max:
            return False, 0.0, 0.0, 0.0, 0.0, 0.0

        theta = max(-max_theta, min(max_theta, y / a1))
        for _ in range(6):
            t2 = theta * theta
            t6 = t2 * t2 * t2
            f_val = theta * (a1 + a2 * t2 + t6 * (a3 + a4 * t2)) - y
            df_val = a1 + 3.0 * a2 * t2 + t6 * (7.0 * a3 + 9.0 * a4 * t2)
            theta = max(-max_theta, min(max_theta, theta - f_val / df_val))

        t2 = theta * theta
        t6 = t2 * t2 * t2
        df_val = a1 + 3.0 * a2 * t2 + t6 * (7.0 * a3 + 9.0 * a4 * t2)
        cos_theta = math.cos(theta)
        delta_lon = (3.0 * x * df_val) / (4.0 * m_factor * max(cos_theta, 1.0e-6))
        if abs(delta_lon) > math.pi:
            return False, 0.0, 0.0, 0.0, 0.0, 0.0

        sin_lat = max(-1.0, min(1.0, math.sin(theta) / m_factor))
        lat = math.asin(sin_lat)
        lon = _wrap_longitude(center_lon_rad + delta_lon)
        cos_lat = math.sqrt(max(1.0 - sin_lat * sin_lat, 0.0))
        return True, cos_lat * math.cos(lon), cos_lat * math.sin(lon), sin_lat, lat, lon

    if projection == "mollweide":
        nx = (u - 0.5) * 2.0
        ny = (0.5 - v) * 2.0
        if map_aspect > 2.0:
            nx *= map_aspect * 0.5
        else:
            ny *= 2.0 / map_aspect
        if nx * nx + ny * ny > 1.0:
            return False, 0.0, 0.0, 0.0, 0.0, 0.0

        theta = math.asin(max(-1.0, min(1.0, ny)))
        cos_theta = math.cos(theta)
        delta_lon = math.pi * nx / max(cos_theta, 1.0e-6)
        if abs(delta_lon) > math.pi:
            return False, 0.0, 0.0, 0.0, 0.0, 0.0

        sin_lat = max(-1.0, min(1.0, (2.0 * theta + math.sin(2.0 * theta)) / math.pi))
        lat = math.asin(sin_lat)
        lon = _wrap_longitude(center_lon_rad + delta_lon)
        cos_lat = math.sqrt(max(1.0 - sin_lat * sin_lat, 0.0))
        return True, cos_lat * math.cos(lon), cos_lat * math.sin(lon), sin_lat, lat, lon

    px = (u - 0.5) * 2.0
    py = (0.5 - v) * 2.0
    if map_aspect > 1.0:
        px *= map_aspect
    else:
        py /= map_aspect

    r2 = px * px + py * py
    if r2 > 1.0:
        return False, 0.0, 0.0, 0.0, 0.0, 0.0

    if projection == "orthographic":
        pz = math.sqrt(max(1.0 - r2, 0.0))
        sc_lat, cc_lat = math.sin(center_lat_rad), math.cos(center_lat_rad)
        sc_lon, cc_lon = math.sin(center_lon_rad), math.cos(center_lon_rad)
        fx, fy, fz = cc_lat * cc_lon, cc_lat * sc_lon, sc_lat
        rx, ry, rz = (0.0, 0.0, 1.0) if abs(fz) < 0.999 else (0.0, 1.0, 0.0)
        ex = ry * fz - rz * fy
        ey = rz * fx - rx * fz
        ez = rx * fy - ry * fx
        el = math.sqrt(ex * ex + ey * ey + ez * ez)
        ex, ey, ez = ex / el, ey / el, ez / el
        nx_v = fy * ez - fz * ey
        ny_v = fz * ex - fx * ez
        nz_v = fx * ey - fy * ex
        wx = fx * pz + ex * px + nx_v * py
        wy = fy * pz + ey * px + ny_v * py
        wz = fz * pz + ez * px + nz_v * py
        wl = math.sqrt(wx * wx + wy * wy + wz * wz)
        wx, wy, wz = wx / wl, wy / wl, wz / wl
        lat = math.asin(max(-1.0, min(1.0, wz)))
        lon = math.atan2(wy, wx)
        return True, wx, wy, wz, lat, lon

    # PolarNorth / PolarSouth (Lambert azimuthal equal-area hemisphere)
    z_abs = 1.0 - r2
    sin_colat = math.sqrt(max(1.0 - z_abs * z_abs, 0.0))
    phi = math.atan2(py, px) + center_lon_rad
    sp, cp = math.sin(phi), math.cos(phi)
    if projection == "polar_north":
        wx, wy, wz = sin_colat * cp, sin_colat * sp, z_abs
    else:
        wx, wy, wz = sin_colat * cp, -sin_colat * sp, -z_abs
    lat = math.asin(max(-1.0, min(1.0, wz)))
    lon = math.atan2(wy, wx)
    return True, wx, wy, wz, lat, lon


def healpix_vec_to_pix(dx: float, dy: float, dz: float, order: int) -> int:
    """Exact transcription of HealpixVecToPix from HEALPix.slang."""
    side = 1 << order
    max_coord = side - 1
    abs_z = abs(dz)

    phi = math.atan2(dy, dx)
    if phi < 0.0:
        phi += TWO_PI

    quarter_turns = min(phi * INV_HALF_PI, 3.9999995)

    if abs_z <= 2.0 / 3.0 + 1.0e-11:
        belt_along = float(side) * (0.5 + quarter_turns)
        belt_across = float(side) * dz * 0.75
        diag_desc = int(belt_along - belt_across)
        diag_asc = int(belt_along + belt_across)
        desc_band = diag_desc >> order
        asc_band = diag_asc >> order

        if desc_band == asc_band:
            base_face = desc_band | 4
        elif desc_band < asc_band:
            base_face = desc_band
        else:
            base_face = asc_band + 8

        face_x = diag_asc & max_coord
        face_y = side - (diag_desc & max_coord) - 1
    else:
        quadrant = min(int(quarter_turns), 3)
        q_frac = quarter_turns - float(quadrant)
        one_minus_abs_z = (dx * dx + dy * dy) / (1.0 + abs_z)
        radial_pix = float(side) * math.sqrt(max(0.0, 3.0 * one_minus_abs_z))
        cw = min(int(q_frac * radial_pix), max_coord)
        ccw = min(int((1.0 - q_frac) * radial_pix), max_coord)

        if dz >= 0.0:
            base_face = quadrant
            face_x = side - ccw - 1
            face_y = side - cw - 1
        else:
            base_face = quadrant + 8
            face_x = cw
            face_y = ccw

    return (base_face << (2 * order)) | _spread_bits_16(face_x) | (_spread_bits_16(face_y) << 1)


def _read_ocean_order_row(pghp_path: str) -> dict[str, Any] | None:
    """The planet_ocean_order.py scalars for this dump's frame, from ocean_order.csv beside it (None if absent)."""
    m = _PGHP_RE.match(os.path.basename(pghp_path))
    csv_path = os.path.join(os.path.dirname(pghp_path), "ocean_order.csv")

    if not m or not os.path.exists(csv_path):
        return None

    frame = int(m.group("idx"))

    with open(csv_path, "r", encoding="utf-8") as f:
        header = f.readline().strip().split(",")

        for line in f:
            values = line.strip().split(",")

            if values and values[0].isdigit() and int(values[0]) == frame:
                return {k: round(float(v), 4) for k, v in zip(header, values)}

    return None


class PghpCache:
    """Thread-safe LRU cache of loaded .pghp snapshots for sub-millisecond hover/click probing."""

    def __init__(self, max_items: int = 8) -> None:
        self._lock = threading.Lock()
        self._cache: OrderedDict[str, tuple[dict[str, Any], np.ndarray]] = OrderedDict()
        self._max_items = max_items

    def get(self, path: str) -> tuple[dict[str, Any], np.ndarray]:
        with self._lock:
            hit = self._cache.get(path)
            if hit is not None:
                self._cache.move_to_end(path)
                return hit

        loaded = pha.load_pghp(path)
        with self._lock:
            self._cache[path] = loaded
            self._cache.move_to_end(path)
            while len(self._cache) > self._max_items:
                self._cache.popitem(last=False)
        return loaded


def scan_runs(root_dir: str) -> dict[str, dict[str, Any]]:
    """Scans `root_dir` recursively for PNG sequence runs and MP4 video runs."""
    runs: dict[str, dict[str, Any]] = {}
    root_abs = os.path.abspath(root_dir)

    for dirpath, dirnames, filenames in os.walk(root_abs):
        # Skip hidden / build temp noise if any
        dirnames[:] = sorted(d for d in dirnames if not d.startswith("."))

        # Classify files in this directory
        frames_by_key: dict[tuple[str, str], dict[int, str]] = {}  # (proj, layer) -> {idx: fname}
        pghps: dict[int, str] = {}
        mp4s: list[dict[str, str]] = []
        has_report = "regression_report.json" in filenames

        for fname in filenames:
            low = fname.lower()
            if low.startswith("sheet_") or low.startswith("compare_") or low.startswith("forensic_"):
                continue

            if low.endswith(".pghp"):
                m = _PGHP_RE.match(fname)
                if m:
                    pghps[int(m.group("idx"))] = fname
                continue

            if low.endswith(".mp4"):
                m = _MP4_RE.match(fname)
                if m:
                    layer = m.group("layer").lower()
                    res = m.group("res") or "default"
                    prefix = m.group("prefix")
                    mp4s.append({"file": fname, "layer": layer, "res": res, "prefix": prefix})
                else:
                    mp4s.append({"file": fname, "layer": os.path.splitext(fname)[0], "res": "default", "prefix": ""})
                continue

            if not low.endswith(".png"):
                continue

            m = _PNG_RE_FULL.match(fname)
            if m:
                layer = m.group("layer").lower()
                proj = m.group("proj").lower()
                idx = int(m.group("idx"))
                frames_by_key.setdefault((proj, layer), {})[idx] = fname
                continue

            m = _PNG_RE_SHORT.match(fname)
            if m:
                layer = m.group("layer").lower()
                proj = SHORT_PROJ_MAP[m.group("proj").lower()]
                idx = int(m.group("idx"))
                frames_by_key.setdefault((proj, layer), {})[idx] = fname
                continue

            m = _PNG_RE_BARE.match(fname)
            if m:
                layer = m.group("layer").lower()
                idx = int(m.group("idx"))
                frames_by_key.setdefault(("equirectangular", layer), {})[idx] = fname

        rel = os.path.relpath(dirpath, root_abs).replace("\\", "/")
        if rel == ".":
            rel = os.path.basename(root_abs)

        if frames_by_key:
            # Organize by projection -> layer -> sorted frame indices
            projections: dict[str, dict[str, Any]] = {}
            all_indices_set: set[int] = set()
            for (proj, layer), idx_map in frames_by_key.items():
                p_entry = projections.setdefault(proj, {"layers": {}, "indices": set()})
                p_entry["layers"][layer] = idx_map
                p_entry["indices"].update(idx_map.keys())
                all_indices_set.update(idx_map.keys())

            proj_out: dict[str, Any] = {}
            layer_order = ["atlas", "age", "plates", "elevation", "thickness", "relief", "fronts", "boundaries", "tiles", "plumes", "coherence", "isochron", "defects",
                           "voronoi", "raw"]
            for proj, p_entry in sorted(projections.items()):
                sorted_layers = sorted(
                    p_entry["layers"].keys(),
                    key=lambda x: (layer_order.index(x) if x in layer_order else 99, x),
                )
                proj_out[proj] = {
                    "layers": sorted_layers,
                    "indices": sorted(p_entry["indices"]),
                    "files": {
                        lyr: {str(k): v for k, v in p_entry["layers"][lyr].items()}
                        for lyr in sorted_layers
                    },
                }

            # Detect whether indices represent My ages or animation frame numbers
            sorted_all = sorted(all_indices_set)
            is_anim = len(sorted_all) > 40 and sorted_all[0] == 0 and (len(sorted_all) > 1 and sorted_all[1] == 1)
            mtime = os.path.getmtime(dirpath)

            # Read optional regression_report.json metadata
            meta: dict[str, Any] = {}
            if has_report:
                try:
                    with open(os.path.join(dirpath, "regression_report.json"), "r", encoding="utf-8") as f:
                        rep = json.load(f)
                    meta = {
                        "preset": rep.get("preset"),
                        "order": rep.get("order"),
                        "dt": rep.get("dt"),
                        "seed": rep.get("seed"),
                    }
                except Exception:
                    pass

            runs[rel] = {
                "id": rel,
                "kind": "sequence",
                "abs_dir": dirpath,
                "mtime": mtime,
                "is_anim": is_anim,
                "frame_count": len(sorted_all),
                "has_pghp": len(pghps) > 0,
                "pghps": {str(k): v for k, v in sorted(pghps.items())},
                "projections": proj_out,
                "meta": meta,
            }

        elif mp4s:
            # Group MP4s by resolution
            res_groups: dict[str, dict[str, str]] = {}
            for item in mp4s:
                res_groups.setdefault(item["res"], {})[item["layer"]] = item["file"]
            runs[rel] = {
                "id": rel,
                "kind": "video",
                "abs_dir": dirpath,
                "mtime": os.path.getmtime(dirpath),
                "has_pghp": False,
                "resolutions": {
                    r: dict(sorted(layers.items()))
                    for r, layers in sorted(res_groups.items(), reverse=True)
                },
            }

    return runs


class InspectorState:
    def __init__(self, root_dir: str) -> None:
        self.root_dir = os.path.abspath(root_dir)
        self.pghp_cache = PghpCache(max_items=8)
        self._stats_lock = threading.Lock()
        self._stats_cache: OrderedDict[str, dict[str, Any]] = OrderedDict()
        self._lock = threading.Lock()
        self.runs = scan_runs(self.root_dir)

    def get_frame_stats(self, pghp_path: str) -> dict[str, Any]:
        with self._stats_lock:
            hit = self._stats_cache.get(pghp_path)
            if hit is not None:
                self._stats_cache.move_to_end(pghp_path)
                return hit

        header, cells = self.pghp_cache.get(pghp_path)
        n_total = max(len(cells), 1)
        is_cont = (cells["flags"] & 2) != 0
        is_oc = ~is_cont

        def _quantiles(arr: np.ndarray, decimals: int = 2) -> dict[str, float] | None:
            if arr.size == 0:
                return None
            q_min, q_med, q_p95, q_max = np.percentile(arr, [0.0, 50.0, 95.0, 100.0])
            return {
                "min": round(float(q_min), decimals),
                "mean": round(float(np.mean(arr)), decimals),
                "med": round(float(q_med), decimals),
                "p95": round(float(q_p95), decimals),
                "max": round(float(q_max), decimals),
            }

        oc_ages = cells["crust_age_my"][is_oc]
        elev = cells["elevation_km"]
        relief = cells["relief_km"]
        relief_nz = relief[relief > 0.001]
        swell = cells["swell_km"]
        fronts = cells["front"]
        volc_mask = (cells["orogeny"] == 4) & (relief > 0.05)

        _, pcounts = np.unique(cells["owner_plate"], return_counts=True)
        shares = pcounts.astype(np.float64) / float(n_total)
        hhi = float(np.sum(shares * shares))

        stats: dict[str, Any] = {
            "ok": True,
            "has_pghp": True,
            "order": header["order"],
            "step": header["step"],
            "time_my": round(float(header["time_my"]), 2),
            "land_pct": round(100.0 * float(np.mean(is_cont)), 2),
            "age": _quantiles(oc_ages, 1),
            "age_gt_180_pct": round(100.0 * float(np.mean(oc_ages > 180.0)), 2) if oc_ages.size > 0 else 0.0,
            "elevation": _quantiles(elev, 2),
            "relief": _quantiles(relief_nz, 2),
            "relief_nz_pct": round(100.0 * float(relief_nz.size) / float(n_total), 2),
            "plumes": {
                "swell_max_km": round(float(np.max(swell)), 2),
                "volc_cells": int(np.count_nonzero(volc_mask)),
                "volc_age": _quantiles(cells["orogeny_age_my"][volc_mask], 1),
            },
            "fronts": {
                "subduction_overlap": int(np.count_nonzero(fronts == 1)),
                "subduction_border": int(np.count_nonzero(fronts == 2)),
                "collision": int(np.count_nonzero(fronts == 3)),
            },
            "plates": {
                "active": int(len(pcounts)),
                "max_pct": round(100.0 * float(np.max(shares)), 1) if shares.size > 0 else 0.0,
                "n_eff": round(1.0 / hhi, 1) if hhi > 0.0 else 0.0,
            },
            "ocean_order": _read_ocean_order_row(pghp_path),
        }

        with self._stats_lock:
            self._stats_cache[pghp_path] = stats
            self._stats_cache.move_to_end(pghp_path)
            while len(self._stats_cache) > 64:
                self._stats_cache.popitem(last=False)
        return stats

    def refresh(self) -> dict[str, dict[str, Any]]:
        runs = scan_runs(self.root_dir)
        with self._lock:
            self.runs = runs
        return runs

    def get_run(self, run_id: str) -> dict[str, Any] | None:
        with self._lock:
            return self.runs.get(run_id)

    def list_runs_public(self) -> list[dict[str, Any]]:
        with self._lock:
            items = list(self.runs.values())
        items.sort(key=lambda r: (r["mtime"], r["id"]), reverse=True)
        out: list[dict[str, Any]] = []
        for r in items:
            pub = {k: v for k, v in r.items() if k != "abs_dir"}
            pub["rel_root"] = os.path.relpath(r["abs_dir"], os.getcwd()).replace("\\", "/")
            out.append(pub)
        return out


class InspectorHandler(http.server.BaseHTTPRequestHandler):
    state: InspectorState
    html_bytes: bytes

    def log_message(self, format: str, *args: Any) -> None:
        # Keep console quiet except for real errors
        pass

    def _send_json(self, payload: Any, status: int = 200) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, path: str, immutable: bool = False) -> None:
        if not os.path.isfile(path):
            self.send_error(404, "File not found")
            return

        file_size = os.path.getsize(path)
        ctype, _ = mimetypes.guess_type(path)
        if ctype is None:
            ctype = "application/octet-stream"

        range_header = self.headers.get("Range")
        if range_header and range_header.startswith("bytes="):
            spec = range_header[6:].split(",")[0].strip()
            start_s, end_s = spec.split("-", 1)
            start = int(start_s) if start_s else 0
            end = int(end_s) if end_s else file_size - 1
            start = max(0, min(start, file_size - 1))
            end = max(start, min(end, file_size - 1))
            length = end - start + 1

            self.send_response(206)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
            self.send_header("Content-Length", str(length))
            self.end_headers()
            try:
                with open(path, "rb") as f:
                    f.seek(start)
                    remaining = length
                    while remaining > 0:
                        chunk = f.read(min(262144, remaining))
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                        remaining -= len(chunk)
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                pass
            return

        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(file_size))
        if immutable:
            self.send_header("Cache-Control", "public, max-age=3600")
        self.end_headers()
        try:
            with open(path, "rb") as f:
                while True:
                    chunk = f.read(262144)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass

    def do_GET(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)

        if path == "/" or path == "/index.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(self.html_bytes)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(self.html_bytes)
            return

        if path == "/api/runs":
            if qs.get("refresh", ["0"])[0] == "1":
                self.state.refresh()
            self._send_json({
                "root": self.state.root_dir,
                "runs": self.state.list_runs_public(),
            })
            return

        if path == "/api/file":
            run_id = qs.get("run", [""])[0]
            fname = qs.get("name", [""])[0]
            run = self.state.get_run(run_id)
            if run is None or "/" in fname or "\\" in fname or ".." in fname:
                self.send_error(404, "Invalid run or file")
                return
            full = os.path.join(run["abs_dir"], fname)
            self._send_file(full, immutable=True)
            return

        if path == "/api/probe":
            self._handle_probe(qs)
            return

        if path == "/api/probe_box":
            self._handle_probe_box(qs)
            return

        if path == "/api/frame_stats":
            run_id = qs.get("run", [""])[0]
            idx_s = qs.get("idx", [""])[0]
            run = self.state.get_run(run_id)
            if not run or idx_s not in run.get("pghps", {}):
                self._send_json({"ok": True, "has_pghp": False})
                return
            pghp_path = os.path.join(run["abs_dir"], run["pghps"][idx_s])
            self._send_json(self.state.get_frame_stats(pghp_path))
            return

        self.send_error(404, "Not found")

    def _handle_probe(self, qs: dict[str, list[str]]) -> None:
        run_id = qs.get("run", [""])[0]
        idx_s = qs.get("idx", [""])[0]
        proj = qs.get("proj", ["equal_earth"])[0]
        try:
            u = float(qs.get("u", ["0.5"])[0])
            v = float(qs.get("v", ["0.5"])[0])
            w = int(qs.get("w", ["1024"])[0])
            h = int(qs.get("h", ["512"])[0])
        except ValueError:
            self._send_json({"ok": False, "error": "bad coordinates"}, status=400)
            return

        valid, wx, wy, wz, lat_rad, lon_rad = project_uv_to_sphere(u, v, proj, w, h)
        if not valid:
            self._send_json({"ok": True, "on_globe": False})
            return

        result: dict[str, Any] = {
            "ok": True,
            "on_globe": True,
            "lat_deg": round(math.degrees(lat_rad), 3),
            "lon_deg": round(math.degrees(lon_rad), 3),
            "vec": [round(wx, 5), round(wy, 5), round(wz, 5)],
            "has_pghp": False,
        }

        run = self.state.get_run(run_id)
        if run and idx_s in run.get("pghps", {}):
            pghp_path = os.path.join(run["abs_dir"], run["pghps"][idx_s])
            header, cells = self.state.pghp_cache.get(pghp_path)
            order = header["order"]
            pix = healpix_vec_to_pix(wx, wy, wz, order)
            cell = cells[pix]
            flags = int(cell["flags"])
            is_cont = (flags & 2) != 0
            plate = int(cell["owner_plate"])

            # Check 4 cardinal neighbors for boundary / local age contrast
            _, _, nb4 = pha.get_healpix_geometry(order)
            nbs = nb4[pix]
            nb_plates = [int(cells[int(n)]["owner_plate"]) for n in nbs]
            nb_ages = [round(float(cells[int(n)]["crust_age_my"]), 2) for n in nbs]
            is_pb = any(p != plate for p in nb_plates)

            result["has_pghp"] = True
            result["pghp_file"] = run["pghps"][idx_s]
            result["header"] = header
            result["healpix_pix"] = int(pix)
            result["cell"] = {
                "owner_plate": plate,
                "alive": bool(flags & 1),
                "continental": is_cont,
                "crust_type": "Continental" if is_cont else "Oceanic",
                "elevation_km": round(float(cell["elevation_km"]), 3),
                "relief_km": round(float(cell["relief_km"]), 3),
                "swell_km": round(float(cell["swell_km"]), 3),
                "crust_age_my": round(float(cell["crust_age_my"]), 2),
                "orogeny_id": int(cell["orogeny"]),
                "orogeny": OROGENY_NAMES.get(int(cell["orogeny"]), str(int(cell["orogeny"]))),
                "orogeny_age_my": round(float(cell["orogeny_age_my"]), 2),
                "front_id": int(cell["front"]),
                "front": FRONT_NAMES.get(int(cell["front"]), str(int(cell["front"]))),
                "on_plate_boundary": is_pb,
                "neighbor_plates": nb_plates,
                "neighbor_ages_my": nb_ages,
            }

        self._send_json(result)

    def _handle_probe_box(self, qs: dict[str, list[str]]) -> None:
        run_id = qs.get("run", [""])[0]
        idx_s = qs.get("idx", [""])[0]
        proj = qs.get("proj", ["equal_earth"])[0]
        try:
            u0 = float(qs.get("u0", ["0"])[0])
            v0 = float(qs.get("v0", ["0"])[0])
            u1 = float(qs.get("u1", ["0"])[0])
            v1 = float(qs.get("v1", ["0"])[0])
            w = int(qs.get("w", ["1024"])[0])
            h = int(qs.get("h", ["512"])[0])
        except ValueError:
            self._send_json({"ok": False, "error": "bad box"}, status=400)
            return

        u_lo, u_hi = min(u0, u1), max(u0, u1)
        v_lo, v_hi = min(v0, v1), max(v0, v1)

        # Sample a 32x32 grid inside the ROI box to get exact lat/lon bounds and unique HEALPix pixels
        samples = 32
        lats: list[float] = []
        lons: list[float] = []
        vecs: list[tuple[float, float, float]] = []
        for iy in range(samples):
            v = v_lo + (v_hi - v_lo) * (iy + 0.5) / samples
            for ix in range(samples):
                u = u_lo + (u_hi - u_lo) * (ix + 0.5) / samples
                valid, wx, wy, wz, lat_r, lon_r = project_uv_to_sphere(u, v, proj, w, h)
                if valid:
                    lats.append(math.degrees(lat_r))
                    lons.append(math.degrees(lon_r))
                    vecs.append((wx, wy, wz))

        if not vecs:
            self._send_json({"ok": True, "on_globe": False})
            return

        out: dict[str, Any] = {
            "ok": True,
            "on_globe": True,
            "lat_min": round(min(lats), 2),
            "lat_max": round(max(lats), 2),
            "lon_min": round(min(lons), 2),
            "lon_max": round(max(lons), 2),
            "has_pghp": False,
        }

        run = self.state.get_run(run_id)
        if run and idx_s in run.get("pghps", {}):
            pghp_path = os.path.join(run["abs_dir"], run["pghps"][idx_s])
            header, cells = self.state.pghp_cache.get(pghp_path)
            order = header["order"]
            pix_set = sorted({healpix_vec_to_pix(wx, wy, wz, order) for wx, wy, wz in vecs})
            pix_arr = np.array(pix_set, dtype=np.int64)
            sub = cells[pix_arr]
            is_cont = (sub["flags"] & 2) != 0
            is_oc = ~is_cont
            plates, pcounts = np.unique(sub["owner_plate"], return_counts=True)
            plate_pairs = sorted(
                [(int(p), int(c)) for p, c in zip(plates, pcounts)],
                key=lambda kv: kv[1],
                reverse=True,
            )[:8]

            oc_ages = sub["crust_age_my"][is_oc]
            elevs = sub["elevation_km"]
            fronts = sub["front"]
            out["has_pghp"] = True
            out["order"] = order
            out["step"] = header["step"]
            out["time_my"] = header["time_my"]
            out["unique_cells"] = len(pix_set)
            out["sample_pix_first"] = int(pix_set[0])
            out["sample_pix_last"] = int(pix_set[-1])
            out["land_frac"] = round(float(np.mean(is_cont)), 4)
            out["plates_top"] = [{"plate": p, "cells": c} for p, c in plate_pairs]
            out["elev_min_km"] = round(float(np.min(elevs)), 2)
            out["elev_max_km"] = round(float(np.max(elevs)), 2)
            out["relief_max_km"] = round(float(np.max(sub["relief_km"])), 2)
            out["fronts"] = {
                "subduction_overlap": int(np.count_nonzero(fronts == 1)),
                "subduction_border": int(np.count_nonzero(fronts == 2)),
                "collision": int(np.count_nonzero(fronts == 3)),
            }
            if oc_ages.size > 0:
                out["ocean_age_min_my"] = round(float(np.min(oc_ages)), 1)
                out["ocean_age_med_my"] = round(float(np.median(oc_ages)), 1)
                out["ocean_age_p95_my"] = round(float(np.percentile(oc_ages, 95)), 1)
                out["ocean_age_max_my"] = round(float(np.max(oc_ages)), 1)

        self._send_json(out)


class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main() -> int:
    parser = argparse.ArgumentParser(description="PlanetGen browser sequence & .pghp telemetry inspector.")
    parser.add_argument(
        "root",
        nargs="?",
        default=os.path.join("build", "planetgen_captures"),
        help="Root directory to scan for capture sequences and MP4s (default: build/planetgen_captures)",
    )
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true", help="Do not open a browser tab automatically")
    args = parser.parse_args()

    if not os.path.isdir(args.root):
        print(f"Capture root directory does not exist: {args.root}", file=sys.stderr)
        return 1

    html_path = os.path.join(SCRIPT_DIR, "planet_inspector.html")
    with open(html_path, "rb") as f:
        html_bytes = f.read()

    state = InspectorState(args.root)
    print(f"PlanetGen Inspector: found {len(state.runs)} run(s) under {os.path.abspath(args.root)}")

    handler_cls = type(
        "BoundInspectorHandler",
        (InspectorHandler,),
        {"state": state, "html_bytes": html_bytes},
    )

    server = ThreadedHTTPServer((args.host, args.port), handler_cls)
    actual_port = server.server_address[1]
    url = f"http://{args.host}:{actual_port}/"
    print(f"Serving PlanetGen Inspector at {url}  (Ctrl+C to stop)")

    if not args.no_browser:
        webbrowser.open(url)

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down inspector.")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
