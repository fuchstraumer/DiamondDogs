"""Side-by-side contact sheet of two sphere runs: atlas and thickness panels at chosen times.

Usage: python compare_runs.py <out png> <label A>=<dir A> <label B>=<dir B> <My,My,...>
Each run directory holds sheet_<index>_<My>my.png (3 x 2 panels: atlas, thickness, mantle / traits, edot, overlay).
"""

import sys
from pathlib import Path

from PIL import Image, ImageDraw

PANELS = (("Atlas", 0, 0), ("Thickness", 1, 0), ("Edot", 1, 1))


def find_sheet(run_dir, my):
    matches = sorted(run_dir.glob(f"sheet_*_{my:03d}my.png"))
    return matches[0] if matches else None


def main():
    out_path = Path(sys.argv[1])
    runs = [(arg.split("=", 1)[0], Path(arg.split("=", 1)[1])) for arg in sys.argv[2:4]]
    times = [int(t) for t in sys.argv[4].split(",")]
    first = Image.open(find_sheet(runs[0][1], times[0]))
    pw = first.width // 3
    ph = first.height // 2
    scale = 0.5
    cw = int(pw * scale)
    ch = int(ph * scale)
    header = 22
    columns = [(panel, label, run_dir) for panel in PANELS for label, run_dir in runs]
    sheet = Image.new("RGB", (cw * len(columns), header + ch * len(times)), (16, 16, 20))
    draw = ImageDraw.Draw(sheet)

    for col, (panel, label, _) in enumerate(columns):
        draw.text((col * cw + 6, 5), f"{panel[0]} ({label})", fill=(230, 230, 230))

    for row, my in enumerate(times):
        for col, ((_, px, py), label, run_dir) in enumerate(columns):
            path = find_sheet(run_dir, my)

            if path is None:
                continue

            img = Image.open(path).crop((px * pw, py * ph, (px + 1) * pw, (py + 1) * ph)).resize((cw, ch))
            sheet.paste(img, (col * cw, header + row * ch))

        draw.text((6, header + row * ch + 4), f"{my} My", fill=(255, 255, 120))

    sheet.save(out_path)


if __name__ == "__main__":
    main()
