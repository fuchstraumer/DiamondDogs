"""Local dark-theme browser inspector for PlanetContinuumSphere captures.

Usage:
    python applications/PlanetGen/scripts/continuum/continuum_inspector.py [captures_root] [--port 8766] [--no-browser]

Features:
    - Auto-discovers continuum capture runs containing sheet_NNN_MMMmy.png and/or summary.json
    - Serves individual 3x2 sheet PNGs with immutable caching (client crops all 6 layers with zero extra requests)
    - Supports both intra-run layer wipe (e.g. Atlas vs Strain) and cross-run wipe (e.g. Run A vs Run B)
    - Live /api/probe for exact (lat, lon) -> nested HEALPix cell index (HEALPix.slang) and raw .f32 field readback
    - Threaded HTTP server with Range requests for MP4 playback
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

TWO_PI = 2.0 * math.pi
HALF_PI = 0.5 * math.pi
INV_HALF_PI = 1.0 / HALF_PI

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
HTML_PATH = os.path.join(SCRIPT_DIR, "continuum_inspector.html")

_SHEET_RE = re.compile(r"^sheet_(?P<idx>\d{3,6})_(?P<my>\d+)my\.png$", re.IGNORECASE)


def _spread_bits_16(v: int) -> int:
    v &= 0xFFFF
    v = (v | (v << 8)) & 0x00FF00FF
    v = (v | (v << 4)) & 0x0F0F0F0F
    v = (v | (v << 2)) & 0x33333333
    v = (v | (v << 1)) & 0x55555555
    return v


def _wrap_longitude(lon: float) -> float:
    return lon - TWO_PI * math.floor((lon + math.pi) / TWO_PI)


def equirect_uv_to_sphere(u: float, v: float) -> tuple[float, float, float, float, float]:
    """Equirectangular UV in [0, 1]^2 -> (x, y, z, lat_rad, lon_rad)."""
    lon = _wrap_longitude((u - 0.5) * TWO_PI)
    lat = (0.5 - v) * math.pi
    cl = math.cos(lat)
    return cl * math.cos(lon), cl * math.sin(lon), math.sin(lat), lat, lon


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


def _read_png_dimensions(path: str) -> tuple[int, int]:
    """Read PNG width/height from the IHDR header without loading pixel data."""
    try:
        with open(path, "rb") as f:
            sig = f.read(24)
            if len(sig) == 24 and sig[:8] == b"\x89PNG\r\n\x1a\n" and sig[12:16] == b"IHDR":
                w = int.from_bytes(sig[16:20], "big")
                h = int.from_bytes(sig[20:24], "big")
                return w, h
    except OSError:
        pass
    return 2304, 768


class RawFieldCache:
    """Thread-safe LRU cache of memmapped continuum raw float32 frame dumps."""

    def __init__(self, max_items: int = 8) -> None:
        self._lock = threading.Lock()
        self._cache: OrderedDict[str, dict[str, np.ndarray]] = OrderedDict()
        self._max_items = max_items

    def get(self, run_dir: str, cell_count: int) -> dict[str, np.ndarray] | None:
        with self._lock:
            if run_dir in self._cache:
                self._cache.move_to_end(run_dir)
                return self._cache[run_dir]

        raw_dir = os.path.join(run_dir, "raw")
        search_dir = raw_dir if os.path.isdir(raw_dir) else run_dir
        fields: dict[str, np.ndarray] = {}
        for name, fname in (
            ("thickness_km", "thickness.f32"),
            ("volc_km", "volc.f32"),
            ("trait", "trait.f32"),
            ("edot", "edot.f32"),
        ):
            fpath = os.path.join(search_dir, fname)
            if os.path.isfile(fpath) and cell_count > 0:
                size_floats = os.path.getsize(fpath) // 4
                if size_floats >= cell_count and size_floats % cell_count == 0:
                    n_frames = size_floats // cell_count
                    arr = np.memmap(fpath, dtype=np.float32, mode="r", shape=(n_frames, cell_count))
                    fields[name] = arr

        if not fields:
            return None

        with self._lock:
            self._cache[run_dir] = fields
            while len(self._cache) > self._max_items:
                self._cache.popitem(last=False)
            return fields


def discover_runs(captures_root: str) -> list[dict[str, Any]]:
    """Walk captures_root and return continuum runs sorted newest-first."""
    runs: list[dict[str, Any]] = []
    if not os.path.isdir(captures_root):
        return runs

    for dirpath, dirnames, filenames in os.walk(captures_root):
        # Skip heavy non-run folders
        dirnames[:] = [d for d in dirnames if d not in ("solve_dump", "after_init", "__pycache__") and not d.startswith("after_iter")]

        sheets: list[tuple[int, int, str]] = []
        for fn in filenames:
            m = _SHEET_RE.match(fn)
            if m:
                sheets.append((int(m.group("idx")), int(m.group("my")), fn))

        is_visdev = (not sheets) and ("visdev_panels.png" in filenames)
        if not sheets and not is_visdev:
            continue

        rel = os.path.relpath(dirpath, captures_root).replace("\\", "/")
        if rel == ".":
            rel = os.path.basename(os.path.abspath(captures_root))

        if is_visdev:
            vmeta: dict[str, Any] = {}
            vmeta_path = os.path.join(dirpath, "visdev_meta.json")
            if os.path.isfile(vmeta_path):
                try:
                    with open(vmeta_path, "r", encoding="utf-8") as f:
                        vmeta = json.load(f)
                except (OSError, json.JSONDecodeError):
                    vmeta = {}
            vpath = os.path.join(dirpath, "visdev_panels.png")
            sheet_w, sheet_h = _read_png_dimensions(vpath)
            mtime = os.path.getmtime(vpath)
            t_my = int(round(float(vmeta.get("t_my", 0.0))))
            runs.append(
                {
                    "id": rel,
                    "name": rel,
                    "kind": "visdev",
                    "mtime": mtime,
                    "sheet_w": sheet_w,
                    "sheet_h": sheet_h,
                    "panel_w": sheet_w // 3,
                    "panel_h": sheet_h // 2,
                    "frame_count": 1,
                    "frames": [{"idx": 0, "my": t_my, "file": "visdev_panels.png"}],
                    "has_polar": False,
                    "polar_file": None,
                    "has_raw": False,
                    "mp4s": [],
                    "gifs": [],
                    "summary": {
                        "name": f"visdev ({vmeta.get('source_run', 'steppes')})",
                        "order": vmeta.get("order", 7),
                        "visdev": vmeta,
                    },
                }
            )
            continue

        sheets.sort(key=lambda t: t[0])

        summary: dict[str, Any] = {}
        summary_path = os.path.join(dirpath, "summary.json")
        if os.path.isfile(summary_path):
            try:
                with open(summary_path, "r", encoding="utf-8") as f:
                    summary = json.load(f)
            except (OSError, json.JSONDecodeError):
                summary = {}

        first_path = os.path.join(dirpath, sheets[0][2])
        sheet_w, sheet_h = _read_png_dimensions(first_path)
        mtime = max(os.path.getmtime(os.path.join(dirpath, sheets[-1][2])), os.path.getmtime(dirpath))

        polar_file = None
        for cand in ("sheet_polar_final.png", "polar_final.png"):
            if os.path.isfile(os.path.join(dirpath, cand)):
                polar_file = cand
                break
        has_polar = polar_file is not None
        mp4s = sorted(fn for fn in filenames if fn.lower().endswith(".mp4"))
        gifs = sorted(fn for fn in filenames if fn.lower().endswith(".gif"))

        raw_dir = os.path.join(dirpath, "raw")
        has_raw = os.path.isfile(os.path.join(raw_dir, "thickness.f32")) or os.path.isfile(
            os.path.join(dirpath, "thickness.f32")
        )

        frames = [{"idx": idx, "my": my, "file": fn} for idx, my, fn in sheets]
        runs.append(
            {
                "id": rel,
                "name": rel,
                "mtime": mtime,
                "sheet_w": sheet_w,
                "sheet_h": sheet_h,
                "panel_w": sheet_w // 3,
                "panel_h": sheet_h // 2,
                "frame_count": len(frames),
                "frames": frames,
                "has_polar": has_polar,
                "polar_file": polar_file,
                "has_raw": has_raw,
                "mp4s": mp4s,
                "gifs": gifs,
                "summary": summary,
            }
        )

    runs.sort(key=lambda r: (r["id"].split("/")[0], r["mtime"]), reverse=True)
    return runs


class InspectorState:
    def __init__(self, captures_root: str) -> None:
        self.captures_root = os.path.abspath(captures_root)
        self.raw_cache = RawFieldCache(max_items=8)
        self._lock = threading.Lock()
        self._runs: list[dict[str, Any]] = []
        self._runs_by_id: dict[str, dict[str, Any]] = {}
        self.refresh()

    def refresh(self) -> list[dict[str, Any]]:
        runs = discover_runs(self.captures_root)
        with self._lock:
            self._runs = runs
            self._runs_by_id = {r["id"]: r for r in runs}
        return runs

    def get_runs(self) -> list[dict[str, Any]]:
        with self._lock:
            return list(self._runs)

    def get_run(self, run_id: str) -> dict[str, Any] | None:
        with self._lock:
            return self._runs_by_id.get(run_id)

    def resolve_run_file(self, run_id: str, rel_file: str) -> str | None:
        run = self.get_run(run_id)
        if run is None:
            return None
        base = os.path.abspath(os.path.join(self.captures_root, run_id))
        target = os.path.abspath(os.path.join(base, rel_file))
        if not (target == base or target.startswith(base + os.sep)):
            return None
        if not os.path.isfile(target):
            return None
        return target


class ContinuumInspectorHandler(http.server.BaseHTTPRequestHandler):
    state: InspectorState

    def log_message(self, format: str, *args: Any) -> None:
        return

    def _send_json(self, obj: Any, status: int = 200) -> None:
        payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(payload)

    def _send_file(self, path: str, immutable: bool = False) -> None:
        if not os.path.isfile(path):
            self.send_error(404, "File not found")
            return

        ctype, _ = mimetypes.guess_type(path)
        if ctype is None:
            ctype = "application/octet-stream"
        file_size = os.path.getsize(path)
        range_hdr = self.headers.get("Range")

        if range_hdr and range_hdr.startswith("bytes="):
            spec = range_hdr[6:].split(",")[0].strip()
            start_s, _, end_s = spec.partition("-")
            start = int(start_s) if start_s else 0
            end = int(end_s) if end_s else file_size - 1
            start = max(0, min(start, file_size - 1))
            end = max(start, min(end, file_size - 1))
            length = end - start + 1

            self.send_response(206)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
            self.send_header("Content-Length", str(length))
            self.send_header("Accept-Ranges", "bytes")
            self.end_headers()

            with open(path, "rb") as f:
                f.seek(start)
                remaining = length
                while remaining > 0:
                    chunk = f.read(min(65536, remaining))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remaining -= len(chunk)
            return

        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(file_size))
        self.send_header("Accept-Ranges", "bytes")
        if immutable:
            self.send_header("Cache-Control", "public, max-age=86400")
        else:
            self.send_header("Cache-Control", "no-cache")
        self.end_headers()

        with open(path, "rb") as f:
            while True:
                chunk = f.read(65536)
                if not chunk:
                    break
                self.wfile.write(chunk)

    def do_GET(self) -> None:
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)

        if path in ("/", "/index.html"):
            self._send_file(HTML_PATH, immutable=False)
            return

        if path == "/api/runs":
            if qs.get("refresh", ["0"])[0] == "1":
                self.state.refresh()
            self._send_json(
                {
                    "captures_root": self.state.captures_root,
                    "runs": self.state.get_runs(),
                }
            )
            return

        if path == "/api/file":
            run_id = qs.get("run", [""])[0]
            rel_file = qs.get("file", [""])[0]
            resolved = self.state.resolve_run_file(run_id, rel_file)
            if resolved is None:
                self.send_error(404, "Capture file not found")
                return
            self._send_file(resolved, immutable=rel_file.lower().endswith(".png"))
            return

        if path == "/api/probe":
            run_id = qs.get("run", [""])[0]
            run = self.state.get_run(run_id)
            if run is None:
                self._send_json({"ok": False, "error": "Unknown run"}, status=404)
                return

            try:
                u = float(qs.get("u", ["0.5"])[0])
                v = float(qs.get("v", ["0.5"])[0])
                frame_idx = int(qs.get("frame", ["0"])[0])
            except ValueError:
                self._send_json({"ok": False, "error": "Invalid query"}, status=400)
                return

            u = max(0.0, min(1.0, u))
            v = max(0.0, min(1.0, v))
            wx, wy, wz, lat_rad, lon_rad = equirect_uv_to_sphere(u, v)

            summary = run.get("summary") or {}
            order = int(summary.get("order", 7))
            cell_count = int(summary.get("cell_count", 12 * (4 ** order)))
            pix = healpix_vec_to_pix(wx, wy, wz, order)

            result: dict[str, Any] = {
                "ok": True,
                "lat_deg": round(math.degrees(lat_rad), 3),
                "lon_deg": round(math.degrees(lon_rad), 3),
                "order": order,
                "pix": pix,
                "dir": [round(wx, 5), round(wy, 5), round(wz, 5)],
                "fields": None,
            }

            if run.get("has_raw"):
                run_dir = os.path.abspath(os.path.join(self.state.captures_root, run_id))
                raw_fields = self.state.raw_cache.get(run_dir, cell_count)
                if raw_fields:
                    sampled: dict[str, float] = {}
                    for fname, arr in raw_fields.items():
                        fi = max(0, min(frame_idx, arr.shape[0] - 1))
                        sampled[fname] = round(float(arr[fi, pix]), 5)
                    result["fields"] = sampled

            self._send_json(result)
            return

        self.send_error(404, "Not found")


class ThreadedTCPServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main() -> None:
    parser = argparse.ArgumentParser(description="PlanetContinuumSphere Capture & Telemetry Inspector")
    default_root = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "..", "..", "..", "build", "planetgen_captures"))
    parser.add_argument("captures_root", nargs="?", default=default_root, help="Root directory containing capture runs")
    parser.add_argument("--port", type=int, default=8766, help="HTTP port (default 8766)")
    parser.add_argument("--no-browser", action="store_true", help="Do not auto-open the web browser")
    args = parser.parse_args()

    state = InspectorState(args.captures_root)
    handler_cls = functools.partial(ContinuumInspectorHandler)
    ContinuumInspectorHandler.state = state

    url = f"http://127.0.0.1:{args.port}/"
    print(f"Continuum Inspector: {url}")
    print(f"Captures root:       {state.captures_root} ({len(state.get_runs())} continuum runs found)")

    with ThreadedTCPServer(("127.0.0.1", args.port), handler_cls) as httpd:
        if not args.no_browser:
            threading.Timer(0.35, lambda: webbrowser.open(url)).start()
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nShutting down Continuum Inspector.")


if __name__ == "__main__":
    main()
