#!/usr/bin/env python3
"""
SONNISS GDC Audio Curator — Local Preview, Tagging & Collation Server.

Zero external dependencies (Python 3.9+ stdlib only).
Usage:
    python scripts/sonniss_curator/server.py
    python scripts/sonniss_curator/server.py --source "C:\\Users\\fuchs\\Downloads" --port 8765
"""

import argparse
import csv
import hashlib
import json
import mimetypes
import os
import re
import shutil
import struct
import sys
import threading
import urllib.parse
import webbrowser
from datetime import datetime, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

AUDIO_EXTS = {".wav", ".mp3", ".flac", ".ogg", ".aif", ".aiff", ".m4a"}

PRESET_TAGS = [
    {"id": "ambiance-music", "label": "Ambiance / Music", "key": "1", "color": "#8b5cf6"},
    {"id": "nature-env", "label": "Nature / Env", "key": "2", "color": "#10b981"},
    {"id": "water", "label": "Water", "key": "3", "color": "#06b6d4"},
    {"id": "footsteps-foley", "label": "Footsteps / Foley", "key": "4", "color": "#f59e0b"},
    {"id": "whoosh-wind", "label": "Whoosh / Wind", "key": "5", "color": "#ec4899"},
    {"id": "ui-sfx", "label": "UI SFX", "key": "6", "color": "#3b82f6"},
]

AUTO_TAG_KEYWORDS = {
    "ambiance-music": [
        "ambience", "ambient", "ambiance", "atmos", "atmosphere", "drone", "soundscape",
        "soundtrack", "texture", "room tone", "roomtone", "ethereal", "meditative",
        "pad", "bed", "calm", "peaceful", "music", "score", "underscore", "loop",
    ],
    "nature-env": [
        "nature", "forest", "woods", "jungle", "rain", "storm", "thunder", "weather",
        "bird", "insect", "cricket", "meadow", "mountain", "desert", "cave", "night",
        "outdoor", "countryside", "field", "swamp", "marsh", "wildlife", "foliage",
        "leaves", "snow", "blizzard", "campfire", "fire", "volcano", "canal", "park",
        "rural", "wilderness", "tree", "jungle", "cicada", "frog", "owl",
    ],
    "water": [
        "water", "wave", "ocean", "sea", "river", "stream", "creek", "brook", "lake",
        "pond", "waterfall", "splash", "shore", "beach", "surf", "underwater", "drip",
        "coast", "harbor", "tide", "puddle", "rapids", "seaside", "rain", "bubble",
    ],
    "footsteps-foley": [
        "footstep", "footsteps", "step", "walk", "run", "sprint", "foley", "gravel",
        "mud", "sand", "snow", "cloth", "movement", "boot", "shoe", "grass", "dirt",
        "leaves", "wood", "stone", "concrete", "jump", "land",
    ],
    "whoosh-wind": [
        "whoosh", "woosh", "swish", "swoosh", "wind", "gust", "breeze", "air",
        "passby", "pass by", "whip", "gale", "howl", "transition", "fly", "draft",
    ],
    "ui-sfx": [
        "ui", "user interface", "interface", "button", "click", "hover", "menu",
        "select", "confirm", "cancel", "hud", "notification", "alert", "chime",
        "beep", "blip", "hologram", "glitch", "cyber", "popup", "toggle", "switch",
    ],
}


def parse_wav_metadata(path: str):
    """Fast RIFF/WAV header parser returning (duration_sec, sample_rate, channels, bits)."""
    try:
        with open(path, "rb") as f:
            header = f.read(12)
            if len(header) < 12 or header[0:4] != b"RIFF" or header[8:12] != b"WAVE":
                return None, None, None, None
            channels = sample_rate = bits = byte_rate = None
            data_size = None
            while True:
                chunk_hdr = f.read(8)
                if len(chunk_hdr) < 8:
                    break
                cid, csize = struct.unpack("<4sI", chunk_hdr)
                if cid == b"fmt ":
                    fmt_data = f.read(min(csize, 16))
                    if len(fmt_data) >= 16:
                        _, channels, sample_rate, byte_rate, _, bits = struct.unpack("<HHIIHH", fmt_data)
                    if csize > 16:
                        f.seek(csize - 16, os.SEEK_CUR)
                elif cid == b"data":
                    data_size = csize
                    break
                else:
                    f.seek(csize + (csize & 1), os.SEEK_CUR)
            if data_size is not None and byte_rate and byte_rate > 0:
                return round(data_size / byte_rate, 2), sample_rate, channels, bits
            return None, sample_rate, channels, bits
    except Exception:
        return None, None, None, None


def detect_auto_tags(pack_name: str, filename: str):
    title = pack_name.split(" - ", 1)[1] if " - " in pack_name else pack_name
    haystack = f"{title} {os.path.splitext(filename)[0]}".lower()
    matched = []
    for tag_id, kws in AUTO_TAG_KEYWORDS.items():
        for kw in kws:
            if re.search(r"(?:^|[^a-z0-9])" + re.escape(kw), haystack):
                matched.append(tag_id)
                break
    return matched


def extract_year(bundle_name: str) -> str:
    m = re.search(r"(20\d\d)", bundle_name)
    return m.group(1) if m else "2015"


class CuratorApp:
    def __init__(self, source_dir: str, state_path: str, default_export_dir: str):
        self.source_dir = os.path.abspath(source_dir)
        self.state_path = os.path.abspath(state_path)
        self.default_export_dir = os.path.abspath(default_export_dir)
        self.lock = threading.Lock()
        self.tracks = []
        self.tracks_by_id = {}
        self.state = {"decisions": {}, "updated_at": None}
        self._load_state()
        self.scan_library()

    def _load_state(self):
        if os.path.isfile(self.state_path):
            try:
                with open(self.state_path, "r", encoding="utf-8") as f:
                    data = json.load(f)
                if isinstance(data, dict) and isinstance(data.get("decisions"), dict):
                    self.state = data
            except Exception as e:
                print(f"[warn] Failed to load state {self.state_path}: {e}", file=sys.stderr)

    def _save_state(self):
        self.state["updated_at"] = datetime.now(timezone.utc).isoformat()
        tmp = self.state_path + ".tmp"
        os.makedirs(os.path.dirname(self.state_path), exist_ok=True)
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(self.state, f, indent=2)
        os.replace(tmp, self.state_path)

    def scan_library(self):
        tracks = []
        by_id = {}
        if not os.path.isdir(self.source_dir):
            self.tracks = []
            self.tracks_by_id = {}
            return

        # Find all Sonniss* directories (or scan source_dir directly if none match)
        entries = sorted(os.listdir(self.source_dir))
        sonniss_dirs = [
            os.path.join(self.source_dir, e)
            for e in entries
            if e.lower().startswith("sonniss") and os.path.isdir(os.path.join(self.source_dir, e))
        ]
        scan_roots = sonniss_dirs if sonniss_dirs else [self.source_dir]

        for root_dir in scan_roots:
            bundle = os.path.basename(root_dir)
            year = extract_year(bundle)
            for dirpath, _, filenames in os.walk(root_dir):
                for fname in sorted(filenames):
                    ext = os.path.splitext(fname)[1].lower()
                    if ext not in AUDIO_EXTS:
                        continue
                    full_path = os.path.join(dirpath, fname)
                    rel_to_bundle = os.path.relpath(full_path, root_dir)
                    parts = Path(rel_to_bundle).parts
                    pack = parts[0] if len(parts) > 1 else "(root)"
                    rel_id_src = f"{bundle}/{rel_to_bundle}".replace("\\", "/")
                    tid = hashlib.sha1(rel_id_src.encode("utf-8")).hexdigest()[:12]

                    try:
                        size = os.path.getsize(full_path)
                    except OSError:
                        size = 0

                    dur = sr = ch = bits = None
                    if ext == ".wav":
                        dur, sr, ch, bits = parse_wav_metadata(full_path)

                    auto_tags = detect_auto_tags(pack, fname)
                    item = {
                        "id": tid,
                        "bundle": bundle,
                        "year": year,
                        "pack": pack,
                        "filename": fname,
                        "ext": ext.lstrip("."),
                        "rel_path": rel_id_src,
                        "full_path": full_path,
                        "size": size,
                        "duration": dur,
                        "sample_rate": sr,
                        "channels": ch,
                        "bits": bits,
                        "auto_tags": auto_tags,
                    }
                    tracks.append(item)
                    by_id[tid] = item

        with self.lock:
            self.tracks = tracks
            self.tracks_by_id = by_id

    def get_library_payload(self):
        with self.lock:
            decisions = self.state.get("decisions", {})
            items = []
            for t in self.tracks:
                dec = decisions.get(t["id"], {})
                items.append({
                    "id": t["id"],
                    "bundle": t["bundle"],
                    "year": t["year"],
                    "pack": t["pack"],
                    "filename": t["filename"],
                    "ext": t["ext"],
                    "size": t["size"],
                    "duration": t["duration"],
                    "sample_rate": t["sample_rate"],
                    "channels": t["channels"],
                    "bits": t["bits"],
                    "auto_tags": t["auto_tags"],
                    "status": dec.get("status", "unreviewed"),
                    "tags": dec.get("tags", []),
                    "note": dec.get("note", ""),
                })
            return {
                "source_dir": self.source_dir,
                "default_export_dir": self.default_export_dir,
                "preset_tags": PRESET_TAGS,
                "tracks": items,
            }

    def update_decision(self, tid: str, status=None, tags=None, note=None):
        with self.lock:
            if tid not in self.tracks_by_id:
                return None
            decisions = self.state.setdefault("decisions", {})
            cur = decisions.get(tid, {"status": "unreviewed", "tags": [], "note": ""})
            if status is not None:
                cur["status"] = status
            if tags is not None:
                cur["tags"] = sorted(set(str(x).strip() for x in tags if str(x).strip()))
            if note is not None:
                cur["note"] = str(note)
            if cur["status"] == "unreviewed" and not cur["tags"] and not cur["note"]:
                decisions.pop(tid, None)
            else:
                decisions[tid] = cur
            self._save_state()
            return cur

    def bulk_update(self, track_ids, status=None, add_tags=None, remove_tags=None):
        with self.lock:
            decisions = self.state.setdefault("decisions", {})
            updated = 0
            for tid in track_ids:
                if tid not in self.tracks_by_id:
                    continue
                cur = decisions.get(tid, {"status": "unreviewed", "tags": [], "note": ""})
                if status is not None:
                    cur["status"] = status
                tag_set = set(cur.get("tags", []))
                if add_tags:
                    tag_set.update(str(x).strip() for x in add_tags if str(x).strip())
                if remove_tags:
                    tag_set.difference_update(str(x).strip() for x in remove_tags)
                cur["tags"] = sorted(tag_set)
                decisions[tid] = cur
                updated += 1
            self._save_state()
            return updated

    def collate(self, dest_dir: str, mode: str = "copy", organize_by_tag: bool = True, dry_run: bool = False):
        dest_dir = os.path.abspath(dest_dir)
        with self.lock:
            decisions = self.state.get("decisions", {})
            kept = []
            for t in self.tracks:
                dec = decisions.get(t["id"])
                if dec and dec.get("status") == "keep":
                    kept.append((t, dec))

        total_bytes = sum(t["size"] for t, _ in kept)
        plan = []
        used_targets = set()

        for t, dec in kept:
            tags = dec.get("tags") or t["auto_tags"] or ["untagged"]
            primary_tag = tags[0]
            safe_pack = re.sub(r'[<>:"/\\|?*]+', "_", t["pack"]).strip(" .")
            if organize_by_tag:
                sub = os.path.join(primary_tag, safe_pack)
            else:
                sub = safe_pack
            target_path = os.path.join(dest_dir, sub, t["filename"])
            # Avoid collisions
            base, ext = os.path.splitext(target_path)
            counter = 2
            while target_path.lower() in used_targets:
                target_path = f"{base}_{counter}{ext}"
                counter += 1
            used_targets.add(target_path.lower())
            plan.append((t, dec, target_path, primary_tag))

        if dry_run:
            by_tag = {}
            for _, _, _, ptag in plan:
                by_tag[ptag] = by_tag.get(ptag, 0) + 1
            return {
                "dry_run": True,
                "dest_dir": dest_dir,
                "mode": mode,
                "count": len(plan),
                "total_bytes": total_bytes,
                "by_tag": by_tag,
            }

        os.makedirs(dest_dir, exist_ok=True)
        done = 0
        errors = []
        manifest_rows = []

        for t, dec, target_path, primary_tag in plan:
            src = t["full_path"]
            if not os.path.isfile(src):
                errors.append(f"Missing source: {src}")
                continue
            try:
                os.makedirs(os.path.dirname(target_path), exist_ok=True)
                if mode == "move":
                    shutil.move(src, target_path)
                else:
                    shutil.copy2(src, target_path)
                done += 1
                manifest_rows.append({
                    "collated_path": os.path.relpath(target_path, dest_dir).replace("\\", "/"),
                    "primary_tag": primary_tag,
                    "all_tags": ";".join(dec.get("tags") or t["auto_tags"]),
                    "bundle": t["bundle"],
                    "year": t["year"],
                    "pack": t["pack"],
                    "filename": t["filename"],
                    "duration_sec": t["duration"] if t["duration"] is not None else "",
                    "size_bytes": t["size"],
                    "note": dec.get("note", ""),
                })
            except Exception as e:
                errors.append(f"{t['filename']}: {e}")

        # Write manifest.csv and manifest.json in dest_dir
        if manifest_rows:
            csv_path = os.path.join(dest_dir, "manifest.csv")
            with open(csv_path, "w", newline="", encoding="utf-8") as f:
                w = csv.DictWriter(f, fieldnames=list(manifest_rows[0].keys()))
                w.writeheader()
                w.writerows(manifest_rows)
            json_path = os.path.join(dest_dir, "manifest.json")
            with open(json_path, "w", encoding="utf-8") as f:
                json.dump(manifest_rows, f, indent=2)

        if mode == "move" and done > 0:
            self.scan_library()

        return {
            "dry_run": False,
            "dest_dir": dest_dir,
            "mode": mode,
            "count": done,
            "total_bytes": total_bytes,
            "errors": errors,
        }


def make_handler(app: CuratorApp, ui_path: str):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass  # keep terminal clean

        def _send_json(self, obj, status=HTTPStatus.OK):
            data = json.dumps(obj).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def _read_json_body(self):
            length = int(self.headers.get("Content-Length", "0") or "0")
            raw = self.rfile.read(length) if length > 0 else b"{}"
            return json.loads(raw.decode("utf-8"))

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path

            if path == "/" or path == "/index.html":
                with open(ui_path, "rb") as f:
                    data = f.read()
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return

            if path == "/api/library":
                self._send_json(app.get_library_payload())
                return

            if path.startswith("/api/audio/"):
                tid = path[len("/api/audio/"):]
                track = app.tracks_by_id.get(tid)
                if not track or not os.path.isfile(track["full_path"]):
                    self.send_error(HTTPStatus.NOT_FOUND, "Audio file not found")
                    return
                self._serve_audio_file(track["full_path"])
                return

            self.send_error(HTTPStatus.NOT_FOUND)

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path

            if path == "/api/decision":
                body = self._read_json_body()
                res = app.update_decision(
                    body.get("id", ""),
                    status=body.get("status"),
                    tags=body.get("tags"),
                    note=body.get("note"),
                )
                if res is None:
                    self._send_json({"error": "Track not found"}, HTTPStatus.NOT_FOUND)
                else:
                    self._send_json({"ok": True, "decision": res})
                return

            if path == "/api/bulk":
                body = self._read_json_body()
                count = app.bulk_update(
                    body.get("ids", []),
                    status=body.get("status"),
                    add_tags=body.get("add_tags"),
                    remove_tags=body.get("remove_tags"),
                )
                self._send_json({"ok": True, "updated": count})
                return

            if path == "/api/collate":
                body = self._read_json_body()
                res = app.collate(
                    dest_dir=body.get("dest_dir") or app.default_export_dir,
                    mode=body.get("mode", "copy"),
                    organize_by_tag=bool(body.get("organize_by_tag", True)),
                    dry_run=bool(body.get("dry_run", False)),
                )
                self._send_json(res)
                return

            if path == "/api/rescan":
                app.scan_library()
                self._send_json({"ok": True, "count": len(app.tracks)})
                return

            self.send_error(HTTPStatus.NOT_FOUND)

        def _serve_audio_file(self, filepath: str):
            file_size = os.path.getsize(filepath)
            ctype, _ = mimetypes.guess_type(filepath)
            if not ctype:
                ctype = "audio/wav"

            range_header = self.headers.get("Range")
            if range_header and range_header.startswith("bytes="):
                rng = range_header[6:].strip()
                start_s, end_s = rng.split("-", 1)
                start = int(start_s) if start_s else 0
                end = int(end_s) if end_s else file_size - 1
                end = min(end, file_size - 1)
                if start > end or start >= file_size:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", f"bytes */{file_size}")
                    self.end_headers()
                    return
                length = end - start + 1
                self.send_response(HTTPStatus.PARTIAL_CONTENT)
                self.send_header("Content-Type", ctype)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
                self.send_header("Content-Length", str(length))
                self.end_headers()
                with open(filepath, "rb") as f:
                    f.seek(start)
                    remaining = length
                    while remaining > 0:
                        chunk = f.read(min(65536, remaining))
                        if not chunk:
                            break
                        try:
                            self.wfile.write(chunk)
                        except (BrokenPipeError, ConnectionResetError):
                            return
                        remaining -= len(chunk)
            else:
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", ctype)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Length", str(file_size))
                self.end_headers()
                with open(filepath, "rb") as f:
                    while True:
                        chunk = f.read(65536)
                        if not chunk:
                            break
                        try:
                            self.wfile.write(chunk)
                        except (BrokenPipeError, ConnectionResetError):
                            return

    return Handler


def main():
    parser = argparse.ArgumentParser(description="SONNISS GDC Audio Curator")
    parser.add_argument("--source", default=os.path.join(os.path.expanduser("~"), "Downloads"), help="Folder containing Sonniss GDC bundles")
    parser.add_argument("--export", default=os.path.join(os.path.expanduser("~"), "Downloads", "DiamondDogs_Audio_Collated"), help="Default collated export folder")
    parser.add_argument("--state", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "curator_state.json"), help="Path to JSON state file")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true")
    args = parser.parse_args()

    ui_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "index.html")
    app = CuratorApp(args.source, args.state, args.export)
    print(f"Indexed {len(app.tracks)} audio files from {app.source_dir}")
    url = f"http://{args.host}:{args.port}/"
    print(f"SONNISS Audio Curator running at {url}  (Ctrl+C to stop)")

    server = ThreadingHTTPServer((args.host, args.port), make_handler(app, ui_path))
    if not args.no_browser:
        threading.Timer(0.6, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down.")
        server.server_close()


if __name__ == "__main__":
    main()
