"""server.py <folder with tile runs> [--port=8765]: serves the viewer on this computer only (127.0.0.1).

Every run in the folder that has web/index.json becomes a place. /probe reads its numbers from the .npy files of the finest tile there.
"""
import functools
import http.server
import json
import pathlib
import sys
import urllib.parse

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from tile_grid import MARGIN, load_levels  # noqa: E402

RUNS = pathlib.Path(sys.argv[1]).resolve()
PORT = next((int(a.split("=")[1]) for a in sys.argv[2:] if a.startswith("--port=")), 8765)
PROBE = ("height_m", "lake_depth_m", "ice_m", "sediment_m", "wear_m", "area_m2", "precip_eff", "rock_family", "rock_layer", "ocean")
TYPES = {".html": "text/html", ".css": "text/css", ".js": "text/javascript", ".json": "application/json", ".png": "image/png", ".bin": "application/octet-stream"}


@functools.lru_cache(maxsize=256)
def field(path: str) -> np.ndarray:
    return np.load(path, mmap_mode="r")


@functools.lru_cache(maxsize=8)
def tiles_of(name: str) -> list:
    """Finest first."""
    return [t for _, tiles in sorted(load_levels(RUNS / name).items(), reverse=True) for t in tiles]


def places() -> list[str]:
    return sorted(p.parent.parent.name for p in RUNS.glob("*/web/index.json"))


def probe(name: str, x_m: float, y_m: float) -> dict:
    found, at, dx = None, (0, 0), 0.0

    for tile in tiles_of(name):
        x, y = int((x_m - tile.x_m) / tile.dx + 0.5), int((y_m - tile.y_m) / tile.dx + 0.5)

        if MARGIN <= x < MARGIN + tile.core and MARGIN <= y < MARGIN + tile.core:
            found, at, dx = tile.folder, (y, x), tile.dx
            break

    if found is None:
        for level, cells in (("level_1", 768), ("level_0", 768)):
            run = json.loads((RUNS / name / level / "run.json").read_text())
            x, y = int((x_m - run["origin_x_m"]) / run["dx_m"] + 0.5), int((y_m - run["origin_y_m"]) / run["dx_m"] + 0.5)

            if 0 <= x < cells and 0 <= y < cells:
                found, at, dx = RUNS / name / level, (y, x), run["dx_m"]
                break

    if found is None:
        return {}

    return {"tile": found.name, "dx": dx} | {k: float(field(str(found / f"{k}.npy"))[at]) for k in PROBE}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_: object) -> None:
        pass

    def send(self, body: bytes, kind: str) -> None:
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        url = urllib.parse.urlparse(self.path)
        parts = [p for p in url.path.split("/") if p]

        if parts == ["places"]:
            self.send(json.dumps([json.loads((RUNS / p / "web/index.json").read_text()) for p in places()]).encode(), TYPES[".json"])
            return

        if len(parts) == 2 and parts[0] == "probe" and parts[1] in places():
            query = urllib.parse.parse_qs(url.query)
            self.send(json.dumps(probe(parts[1], float(query["x"][0]), float(query["y"][0]))).encode(), TYPES[".json"])
            return

        if len(parts) == 3 and parts[0] == "data" and parts[1] in places():
            base = RUNS / parts[1] / "web"
        elif len(parts) <= 1:
            base = HERE
            parts = parts or ["index.html"]
        else:
            self.send_error(404)
            return

        path = (base / parts[-1]).resolve()

        if path.parent != base.resolve() or path.suffix not in TYPES or not path.is_file():
            self.send_error(404)
            return

        self.send(path.read_bytes(), TYPES[path.suffix])


if __name__ == "__main__":
    print(f"http://127.0.0.1:{PORT}  places: {', '.join(places()) or 'none yet'}", flush=True)
    http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
