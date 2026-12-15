"""E0 sweep: run e0_reference.py for every K and strata model on one patch, then the metrics and a contact sheet.

One command for a calibration or an A/B. Each combination runs as its own process (--jobs at a time) into
<out>/k<K>_<model>/. Then e0_metrics.py writes <out>/metrics.png and one line per run (kept in <out>/metrics.txt),
and the sheet <out>/sheet.png shows each run's eroded view, and its geology view when it has a strata model, with a
label.

Usage:
  python e0_sweep.py --patch <file.npz> --my <My> --dt-yr <yr> --kd <m^2/yr> --seed <int>
                     --k <K1,K2,...> --strata <none|model.json,...> --talus-passes <N> --channel-km2 <km^2> --jobs <N> --out <dir>
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
LABEL_HEIGHT_PX = 18
GAP_PX = 6


def run_name(k, strata):
    model = "uniform" if strata == "none" else os.path.splitext(os.path.basename(strata))[0]
    return f"k{k}_{model}"


def reference_command(args, k, strata, out_dir):
    return [sys.executable, os.path.join(HERE, "e0_reference.py"), "--patch", args.patch, "--my", str(args.my),
            "--dt-yr", str(args.dt_yr), "--k", k, "--kd", str(args.kd), "--seed", str(args.seed),
            "--strata", strata, "--talus-passes", str(args.talus_passes), "--out", out_dir]


def run_all(commands, jobs):
    """Runs (name, command) pairs, at most `jobs` at a time. Returns the names that failed."""
    waiting = list(commands)
    running = []
    failed = []

    while waiting or running:
        while waiting and len(running) < jobs:
            name, command = waiting.pop(0)
            log = open(command[-1] + ".log", "w")
            running.append((name, subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT), log))
            print(f"started {name}")

        for entry in list(running):
            name, process, log = entry

            if process.poll() is not None:
                log.close()
                running.remove(entry)
                print(f"{'done' if process.returncode == 0 else 'FAILED'} {name} (exit {process.returncode})")

                if process.returncode != 0:
                    failed.append(name)

        time.sleep(1.0)

    return failed


def contact_sheet(out, names):
    tiles = []

    for name in names:
        views = [os.path.join(out, name, view) for view in ("1_eroded.png", "2_geology.png")]
        images = [Image.open(view) for view in views if os.path.exists(view)]

        if images:
            tiles.append((name, images))

    if not tiles:
        return None

    width, height = tiles[0][1][0].size
    columns = max(len(images) for _, images in tiles)
    sheet = Image.new("RGB", (columns * (width + GAP_PX), len(tiles) * (height + LABEL_HEIGHT_PX + GAP_PX)), (255, 255, 255))
    draw = ImageDraw.Draw(sheet)

    for row, (name, images) in enumerate(tiles):
        top = row * (height + LABEL_HEIGHT_PX + GAP_PX)
        draw.text((4, top + 3), name, fill=(0, 0, 0))

        for column, image in enumerate(images):
            sheet.paste(image.resize((width, height)), (column * (width + GAP_PX), top + LABEL_HEIGHT_PX))

    path = os.path.join(out, "sheet.png")
    sheet.save(path)
    return path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--patch", required=True)
    parser.add_argument("--my", type=float, required=True)
    parser.add_argument("--dt-yr", type=float, required=True)
    parser.add_argument("--kd", type=float, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--k", required=True, help="comma-separated stream power K values")
    parser.add_argument("--strata", required=True, help="comma-separated: none, or strata model JSON files")
    parser.add_argument("--talus-passes", type=int, required=True, help="passed to e0_reference.py")
    parser.add_argument("--channel-km2", type=float, required=True, help="drainage density threshold for the metrics")
    parser.add_argument("--jobs", type=int, required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    commands = []

    for k in args.k.split(","):
        for strata in args.strata.split(","):
            name = run_name(k, strata)
            commands.append((name, reference_command(args, k, strata, os.path.join(args.out, name))))

    names = [name for name, _ in commands]
    failed = run_all(commands, args.jobs)
    finished = [name for name in names if name not in failed]

    if finished:
        metrics = subprocess.run([sys.executable, os.path.join(HERE, "e0_metrics.py"), "--channel-km2", str(args.channel_km2),
                                  "--out", os.path.join(args.out, "metrics.png")] + [os.path.join(args.out, n) for n in finished],
                                 capture_output=True, text=True)
        print(metrics.stdout)
        open(os.path.join(args.out, "metrics.txt"), "w").write(metrics.stdout + metrics.stderr)

    sheet = contact_sheet(args.out, finished)
    print(f"sheet: {sheet}; failed: {failed if failed else 'none'}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
