#!/usr/bin/env python3
"""
Fast seed-spread runner for PlanetContinuumSphere.

Runs a range or list of noise_earth seeds at a chosen land fraction and atlas
palette, optionally dumps raw frames at the end for climate_visdev.py, and
stitches a labeled contact sheet (sweep_atlas_grid.png) of every seed's final
Atlas panel so you can pick a favorite world at a glance.

Example:
    C:\\Python313\\python.exe applications\\PlanetGen\\scripts\\continuum\\seed_sweep.py ^
        --seeds 1-8 --land-fraction 0.55 --palette steppes --order 7 --span-my 350
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import math
import os
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_EXE = (
    REPO_ROOT
    / "build"
    / "ninja-msvc"
    / "applications"
    / "PlanetGen"
    / "Release"
    / "PlanetContinuumSphere.exe"
)


def parse_seeds(spec: str) -> list[int]:
    seeds: list[int] = []
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            lo_s, hi_s = part.split("-", 1)
            lo, hi = int(lo_s.strip()), int(hi_s.strip())
            step = 1 if hi >= lo else -1
            seeds.extend(range(lo, hi + step, step))
        else:
            seeds.append(int(part))
    if not seeds:
        raise ValueError(f"Empty --seeds specification: {spec!r}")
    return seeds


def find_final_sheet(run_dir: Path) -> Path | None:
    sheets = sorted(run_dir.glob("sheet_*.png"))
    sheets = [p for p in sheets if "polar" not in p.name]
    return sheets[-1] if sheets else None


def extract_atlas_panel(sheet_path: Path) -> Image.Image:
    """Slice top-left panel (panel 0 = Atlas) from a 3x2 PlanetContinuumSphere sheet."""
    with Image.open(sheet_path) as img:
        w, h = img.size
        pw, ph = w // 3, h // 2
        return img.crop((1, 1, pw - 1, ph - 1)).convert("RGB")


def load_summary_label(run_dir: Path, seed: int) -> str:
    summary_path = run_dir / "summary.json"
    if not summary_path.exists():
        return f"seed={seed}"
    try:
        data = json.loads(summary_path.read_text(encoding="utf-8"))
        tmax = data.get("final_tmax", data.get("final_T_max_km", 0.0))
        land = data.get("final_land_frac", 0.0) * 100.0
        shelf_list = data.get("shelf", [])
        if shelf_list:
            last = shelf_list[-1]
            shelf_pct = last.get("shelf_frac", 0.0) * 100.0
            width_km = last.get("mean_shelf_width_km", 0.0)
            return f"seed={seed} | land={land:.1f}% | shelf={shelf_pct:.1f}% ({width_km:.0f} km) | Tmax={tmax:.1f} km"
        return f"seed={seed} | land={land:.1f}% | Tmax={tmax:.1f} km"
    except Exception:
        return f"seed={seed}"


def build_contact_sheet(
    entries: list[tuple[int, Path, str]],
    out_path: Path,
    cols: int,
    title: str,
) -> None:
    if not entries:
        return
    panels: list[tuple[Image.Image, str]] = []
    for _seed, sheet_path, label in entries:
        panels.append((extract_atlas_panel(sheet_path), label))

    pw, ph = panels[0][0].size
    cols = max(1, min(cols, len(panels)))
    rows = math.ceil(len(panels) / cols)
    pad = 10
    header_h = 36
    label_h = 26

    canvas_w = pad + cols * (pw + pad)
    canvas_h = header_h + pad + rows * (ph + label_h + pad)
    canvas = Image.new("RGB", (canvas_w, canvas_h), (18, 20, 24))
    draw = ImageDraw.Draw(canvas)
    font = ImageFont.load_default()

    draw.text((pad, 10), title, fill=(235, 232, 220), font=font)

    for idx, (panel, label) in enumerate(panels):
        r = idx // cols
        c = idx % cols
        x = pad + c * (pw + pad)
        y = header_h + pad + r * (ph + label_h + pad)
        canvas.paste(panel, (x, y))
        draw.rectangle([x, y + ph, x + pw, y + ph + label_h], fill=(28, 30, 36))
        draw.text((x + 8, y + ph + 6), label, fill=(230, 224, 210), font=font)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def main() -> int:
    parser = argparse.ArgumentParser(description="Run a PlanetContinuumSphere seed sweep and stitch an Atlas contact sheet.")
    parser.add_argument("--seeds", default="1-6", help="Seed range or comma list, e.g. '1-8' or '2,5,9,14'")
    parser.add_argument("--land-fraction", type=float, default=0.55, help="Initial land fraction (default: 0.55)")
    parser.add_argument("--palette", choices=["earth", "steppes"], default="steppes", help="Atlas palette (default: steppes)")
    parser.add_argument("--order", type=int, default=7, help="HEALPix order (default: 7)")
    parser.add_argument("--span-my", type=float, default=350.0, help="Simulation span in My (default: 350)")
    parser.add_argument("--capture-every-my", type=float, default=50.0, help="Capture cadence in My (default: 50 for fast sweeps)")
    parser.add_argument("--basal-drag", type=float, default=1e15, help="Basal drag in Pa s/m (default: 1e15)")
    parser.add_argument("--argand", type=float, default=3.0, help="Argand number Ar (lower = taller/narrower mountains, higher = flatter plateaus; default: 3.0)")
    parser.add_argument("--rift-onset", type=float, default=0.15, help="M1 rift onset strain (default: 0.15)")
    parser.add_argument("--sheet-scale", type=int, default=1, help="Sheet scale 1..4 (default: 1)")
    parser.add_argument("--dump-raw-final", action="store_true", default=True, help="Dump raw frames for the final 25 My (default: on)")
    parser.add_argument("--no-dump-raw", dest="dump_raw_final", action="store_false", help="Disable raw frame dumps")
    parser.add_argument("--validation", choices=["none", "full"], default="none", help="Vulkan validation (default: none for fast sweeps)")
    parser.add_argument("--cols", type=int, default=3, help="Columns in sweep_atlas_grid.png (default: 3)")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE, help="Path to PlanetContinuumSphere.exe")
    parser.add_argument("--out-dir", type=Path, default=None, help="Output root directory")
    parser.add_argument("--skip-existing", action="store_true", help="Reuse existing seed directories that already have a final sheet")
    args = parser.parse_args()

    seeds = parse_seeds(args.seeds)
    if not args.exe.exists():
        print(f"ERROR: executable not found: {args.exe}", file=sys.stderr)
        return 1

    today = dt.date.today().isoformat()
    lf_tag = f"lf{int(round(args.land_fraction * 100)):02d}"
    out_root = (args.out_dir or (
        REPO_ROOT / "build" / "planetgen_captures" / today / f"sweep_{args.palette}_o{args.order}_{lf_tag}"
    )).resolve()
    out_root.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"

    entries: list[tuple[int, Path, str]] = []
    for idx, seed in enumerate(seeds, start=1):
        seed_dir = out_root / f"s{seed}_o{args.order}_{int(round(args.span_my))}my"
        existing = find_final_sheet(seed_dir) if args.skip_existing else None

        if existing is not None:
            print(f"[{idx}/{len(seeds)}] seed={seed}: reusing {seed_dir.name}")
        else:
            cmd = [
                str(args.exe),
                "--scene=noise_earth",
                f"--order={args.order}",
                f"--seed={seed}",
                f"--land-fraction={args.land_fraction:.3f}",
                f"--palette={args.palette}",
                f"--span-my={args.span_my:.1f}",
                f"--capture-every-my={args.capture_every_my:.1f}",
                f"--basal-drag={args.basal_drag:.6g}",
                f"--argand={args.argand:.4g}",
                f"--rift-onset={args.rift_onset:.4g}",
                f"--sheet-scale={args.sheet_scale}",
                f"--validation={args.validation}",
                f"--out-dir={seed_dir}",
            ]
            if args.dump_raw_final:
                raw_lo = max(0.0, args.span_my - max(args.capture_every_my, 10.0))
                cmd.append(f"--dump-raw-window={raw_lo:.1f},{args.span_my + 1.0:.1f}")

            print(f"[{idx}/{len(seeds)}] seed={seed}: running -> {seed_dir}")
            res = subprocess.run(cmd, cwd=str(args.exe.parent), env=env)
            if res.returncode != 0:
                print(f"WARNING: seed={seed} exited with code {res.returncode}", file=sys.stderr)
                continue

        final_sheet = find_final_sheet(seed_dir)
        if final_sheet is not None:
            label = load_summary_label(seed_dir, seed)
            entries.append((seed, final_sheet, label))
            print(f"    -> {label}")

    grid_path = out_root / "sweep_atlas_grid.png"
    title = (
        f"Seed Sweep | palette={args.palette} | order={args.order} | "
        f"land_fraction={args.land_fraction:.2f} | span={args.span_my:.0f} My | seeds={args.seeds}"
    )
    build_contact_sheet(entries, grid_path, args.cols, title)
    print(f"\nWrote contact sheet: {grid_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
