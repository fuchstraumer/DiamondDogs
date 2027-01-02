#!/usr/bin/env python3
"""Assemble a labeled 4x2 contact sheet from MeshletDrawTest --dump-smoke tiles
and compare it against a tracked baseline PNG.

Usage:
    python scripts/dev/check_smoke_sheet.py --dump-dir <dir>
    python scripts/dev/check_smoke_sheet.py --dump-dir <dir> --update-baseline
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

DEFAULT_BASELINE = Path("tests/integration_tests/MeshletDrawTest/smoke_baseline.png")
GRID_COLS = 4
GRID_ROWS = 2
BANNER_HEIGHT = 20
DIFF_GAIN = 16


def load_rgba_tile(path: Path, width: int, height: int) -> np.ndarray:
    raw = path.read_bytes()
    expected = width * height * 4
    if len(raw) != expected:
        raise ValueError(f"{path}: expected {expected} bytes, got {len(raw)}")
    return np.frombuffer(raw, dtype=np.uint8).reshape((height, width, 4))


def compute_diff_stats(a: np.ndarray, b: np.ndarray) -> tuple[int, float, int]:
    diff = np.abs(a[:, :, :3].astype(np.int16) - b[:, :, :3].astype(np.int16))
    max_delta = int(diff.max())
    rms = float(np.sqrt(np.mean(diff.astype(np.float64) ** 2)))
    nonzero_pixels = int(np.count_nonzero(diff.max(axis=2) > 0))
    return max_delta, rms, nonzero_pixels


def make_amplified_diff_tile(a: np.ndarray, b: np.ndarray, gain: int = DIFF_GAIN) -> np.ndarray:
    diff = np.abs(a[:, :, :3].astype(np.int16) - b[:, :, :3].astype(np.int16))
    amp = np.clip(diff * gain, 0, 255).astype(np.uint8)
    alpha = np.full((a.shape[0], a.shape[1], 1), 255, dtype=np.uint8)
    return np.concatenate([amp, alpha], axis=2)


def make_placeholder_tile(width: int, height: int, text: str) -> np.ndarray:
    img = Image.new("RGBA", (width, height), (24, 26, 32, 255))
    draw = ImageDraw.Draw(img)
    draw.text((16, height // 2 - 6), text, fill=(180, 185, 195, 255))
    return np.array(img, dtype=np.uint8)


def stamp_label(tile: np.ndarray, label: str) -> Image.Image:
    img = Image.fromarray(tile, mode="RGBA")
    draw = ImageDraw.Draw(img)
    draw.rectangle([(0, 0), (img.width - 1, BANNER_HEIGHT - 1)], fill=(12, 14, 18, 220))
    draw.text((6, 4), label, fill=(235, 240, 248, 255))
    return img


def assemble_sheet(
    tiles: list[tuple[str, np.ndarray]],
    width: int,
    height: int,
) -> Image.Image:
    sheet = Image.new("RGB", (width * GRID_COLS, height * GRID_ROWS), (10, 12, 16))
    for idx, (label, arr) in enumerate(tiles[: GRID_COLS * GRID_ROWS]):
        col = idx % GRID_COLS
        row = idx // GRID_COLS
        labeled = stamp_label(arr, label).convert("RGB")
        sheet.paste(labeled, (col * width, row * height))
    return sheet


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Verify MeshletDrawTest visual smoke contact sheet.")
    parser.add_argument("--dump-dir", type=Path, required=True, help="Directory written by --dump-smoke")
    parser.add_argument(
        "--baseline",
        type=Path,
        default=DEFAULT_BASELINE,
        help="Tracked baseline contact sheet PNG",
    )
    parser.add_argument("--out-sheet", type=Path, default=None, help="Output contact sheet PNG path")
    parser.add_argument("--out-diff", type=Path, default=None, help="Output amplified diff PNG path")
    parser.add_argument(
        "--update-baseline",
        action="store_true",
        help="Write the assembled contact sheet to --baseline after parity checks pass",
    )
    parser.add_argument("--max-delta", type=int, default=1, help="Max allowed per-channel baseline delta")
    parser.add_argument("--max-rms", type=float, default=0.5, help="Max allowed baseline RMS delta")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    manifest_path = args.dump_dir / "manifest.json"
    if not manifest_path.is_file():
        print(f"[FAIL] Missing manifest: {manifest_path}", file=sys.stderr)
        return 1

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    width = int(manifest["width"])
    height = int(manifest["height"])
    supports_ms = bool(manifest.get("supports_mesh_shader", False))

    loaded: dict[str, tuple[str, np.ndarray]] = {}
    for entry in manifest["tiles"]:
        tile_id = entry["id"]
        label = entry["label"]
        rel_file = entry["file"]
        if rel_file:
            arr = load_rgba_tile(args.dump_dir / rel_file, width, height)
        else:
            arr = make_placeholder_tile(width, height, "MeshShader n/a")
        loaded[tile_id] = (label, arr)

    ml_arr = loaded["lambert_meshlets"][1]
    idx_arr = loaded["parity_indexed"][1]
    idx_max, idx_rms, idx_nz = compute_diff_stats(idx_arr, ml_arr)
    diff_idx_ml = make_amplified_diff_tile(idx_arr, ml_arr)
    print(
        f"[Parity] Indexed vs Meshlets: maxDelta={idx_max}, rms={idx_rms:.4f}, "
        f"nonzeroPixels={idx_nz}"
    )

    parity_ok = idx_max <= args.max_delta and idx_rms <= args.max_rms

    if supports_ms:
        ms_arr = loaded["parity_meshshaders"][1]
        ms_max, ms_rms, ms_nz = compute_diff_stats(ml_arr, ms_arr)
        diff_ml_ms = make_amplified_diff_tile(ml_arr, ms_arr)
        print(
            f"[Parity] Meshlets vs MeshShaders: maxDelta={ms_max}, rms={ms_rms:.4f}, "
            f"nonzeroPixels={ms_nz}"
        )
        if ms_max > args.max_delta or ms_rms > args.max_rms:
            parity_ok = False
    else:
        diff_ml_ms = make_placeholder_tile(width, height, "MeshShader n/a")

    ordered_tiles: list[tuple[str, np.ndarray]] = [
        loaded["lambert_meshlets"],
        loaded["normals_meshlets"],
        loaded["meshlet_ids"],
        loaded["lod_levels"],
        loaded["parity_indexed"],
        loaded["parity_meshshaders"],
        (f"Diff Idx-ML x{DIFF_GAIN} (max={idx_max})", diff_idx_ml),
        (
            f"Diff ML-MS x{DIFF_GAIN}" + (f" (max={ms_max})" if supports_ms else " (n/a)"),
            diff_ml_ms,
        ),
    ]

    sheet = assemble_sheet(ordered_tiles, width, height)
    out_sheet = args.out_sheet or (args.dump_dir / "smoke_sheet.png")
    out_sheet.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_sheet)
    print(f"[Smoke] Wrote contact sheet: {out_sheet} ({sheet.width}x{sheet.height})")

    if not parity_ok:
        print("[FAIL] Path parity check exceeded tolerance", file=sys.stderr)
        return 1

    if args.update_baseline:
        args.baseline.parent.mkdir(parents=True, exist_ok=True)
        sheet.save(args.baseline)
        print(f"[Smoke] Updated baseline: {args.baseline}")
        return 0

    if not args.baseline.is_file():
        print(
            f"[FAIL] Baseline missing: {args.baseline} (run with --update-baseline to create)",
            file=sys.stderr,
        )
        return 1

    base_img = Image.open(args.baseline).convert("RGB")
    if base_img.size != sheet.size:
        print(
            f"[FAIL] Baseline size {base_img.size} != sheet size {sheet.size}",
            file=sys.stderr,
        )
        return 1

    cur_np = np.array(sheet, dtype=np.uint8)
    base_np = np.array(base_img, dtype=np.uint8)
    # Pad alpha channel for compute_diff_stats reuse.
    cur_rgba = np.pad(cur_np, ((0, 0), (0, 0), (0, 1)), constant_values=255)
    base_rgba = np.pad(base_np, ((0, 0), (0, 0), (0, 1)), constant_values=255)
    b_max, b_rms, b_nz = compute_diff_stats(cur_rgba, base_rgba)
    print(
        f"[Baseline] vs {args.baseline}: maxDelta={b_max}, rms={b_rms:.4f}, "
        f"nonzeroPixels={b_nz}"
    )

    if b_max > args.max_delta or b_rms > args.max_rms:
        out_diff = args.out_diff or (args.dump_dir / "smoke_diff.png")
        diff_arr = make_amplified_diff_tile(cur_rgba, base_rgba)[:, :, :3]
        Image.fromarray(diff_arr, mode="RGB").save(out_diff)
        print(f"[FAIL] Visual regression vs baseline! Amplified diff written to {out_diff}", file=sys.stderr)
        return 1

    print("[PASS] Smoke contact sheet matches baseline")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
