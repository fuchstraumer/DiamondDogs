"""Sparse tile pool sizing (T12 prep 2).

Runs PlanetGenLoom headless with telemetry, steps to the end age, and reads the tile occupancy counters at each
checkpoint. The counters are (plate, tile) pairs with one or more live cells, for 4x4, 8x8 and 16x16 tiles in nested
HEALPix order, and the pairs that became occupied since the step before ("new"). The GPU keeps the peaks over the run.

For each tile size the script prints the peak occupied tiles, the pool bytes for the per-cell state at that peak,
the dense bytes for the same state, and the fill (live cells / cells in occupied tiles).

    python planet_tile_probe.py <PlanetGenLoom.exe> --order=7 --seed=42 --dt=0.5 --end=400 --every=50
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from planet_regression import JsonRpcClient  # noqa: E402

TILE_NAMES = ("4x4", "8x8", "16x16")
TILE_CELLS = (16, 64, 256)

# Per-cell plate-frame state that tiles would page: CrustState (16 B) + CrustFlags (1 B with 8-bit storage).
BYTES_PER_CELL = 17


def launch(exe: str, args: argparse.Namespace) -> tuple[subprocess.Popen, int]:
    cmd = [
        exe,
        "--preset=earth",
        "--shaping=earth",
        f"--order={args.order}",
        f"--dt={args.dt}",
        f"--seed={args.seed}",
        "--rift=on",
        "--erosion=on",
        "--plumes=default",
        "--validation=none",
        "--tool-port=0",
        "--telemetry",
    ]
    env = os.environ.copy()
    env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)

    deadline = time.time() + 60.0

    while time.time() < deadline:
        line = proc.stdout.readline()

        if not line:
            break

        match = re.search(r"ToolServer listening on 127\.0\.0\.1:(\d+)", line)

        if match:
            return proc, int(match.group(1))

    proc.kill()
    raise RuntimeError("PlanetGenLoom did not print its tool port")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("--order", type=int, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--dt", type=float, required=True)
    parser.add_argument("--end", type=float, required=True, help="end age in My")
    parser.add_argument("--every", type=float, required=True, help="checkpoint interval in My")
    parser.add_argument("--json", default="", help="write all checkpoints to this file")
    args = parser.parse_args()

    proc, port = launch(os.path.abspath(args.exe), args)
    client = JsonRpcClient("127.0.0.1", port)
    rows = []

    try:
        steps_done = 0
        total_steps = int(round(args.end / args.dt))
        steps_per_checkpoint = max(1, int(round(args.every / args.dt)))

        while steps_done < total_steps:
            chunk = min(steps_per_checkpoint, total_steps - steps_done)
            client.call("planet.step", {"Steps": chunk, "Dt": args.dt})
            steps_done += chunk
            tm = client.call("planet.telemetry")
            rows.append(tm)
            print(f"{tm['Time']:7.1f} My  live {tm['PlateFrameLiveCells']:>9}  "
                  f"occ {tm['TileOccupied']}  new {tm['TileNew']}", flush=True)
    finally:
        client.close()
        proc.kill()

    last = rows[-1]
    point_count = last["WorldCells"]
    plate_slots = len(last["PlateCellCounts"])
    peak_live = last["PeakPlateFrameLiveCells"]

    print()
    print(f"order {args.order} seed {args.seed} dt {args.dt}: N={point_count}, plate slots (telemetry view)={plate_slots}, "
          f"peak live plate-frame cells={peak_live} ({peak_live / point_count:.3f} N)")
    print(f"{'tile':>6} {'peak occ':>9} {'peak new/step':>14} {'pool cells':>11} {'/ N':>6} {'fill':>6} "
          f"{'pool MiB':>9}")

    for i, name in enumerate(TILE_NAMES):
        peak_occ = last["PeakTileOccupied"][i]
        peak_new = last["PeakTileNew"][i]
        pool_cells = peak_occ * TILE_CELLS[i]
        fill = peak_live / pool_cells if pool_cells else 0.0
        pool_mib = pool_cells * BYTES_PER_CELL / (1024 * 1024)
        print(f"{name:>6} {peak_occ:>9} {peak_new:>14} {pool_cells:>11} {pool_cells / point_count:>6.2f} "
              f"{fill:>6.2f} {pool_mib:>9.1f}")

    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(rows, handle, indent=1)

    return 0


if __name__ == "__main__":
    sys.exit(main())
