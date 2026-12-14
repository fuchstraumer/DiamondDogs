"""Animations from PlanetContinuumSphere sheet captures.

Usage: python make_sheet_video.py <capture dir> <My per frame>

Writes <capture dir>/sheet.mp4 (the whole 3 x 2 sheet, panel labels and the time burned in) and
<capture dir>/atlas_mantle.gif (the atlas and mantle panels, every 5th frame, half size). Needs ffmpeg on PATH.
"""
import glob
import os
import subprocess
import sys

FPS = 25
GIF_FPS = 12
GIF_EVERY = 5
FONT = "C\\:/Windows/Fonts/arial.ttf"
LABELS = ["Atlas", "Thickness", "Mantle (red up, blue down, drive)", "Trait", "Strain rate", "Motion (crust velocity)"]


def label_filter(width, height, my_per_frame):
    panel_w = width // 3
    panel_h = height // 2
    parts = []

    for i, text in enumerate(LABELS):
        x = (i % 3) * panel_w + 10
        y = (i // 3) * panel_h + 8
        parts.append(f"drawtext=fontfile='{FONT}':text='{text}':x={x}:y={y}:fontsize=20:fontcolor=white:"
                     "box=1:boxcolor=black@0.5:boxborderw=4")

    parts.append(f"drawtext=fontfile='{FONT}':text='t = %{{eif\\:n*{my_per_frame}\\:d}} My':x=w-tw-14:y=h-th-12:"
                 "fontsize=28:fontcolor=white:box=1:boxcolor=black@0.6:boxborderw=6")
    return ",".join(parts)


def main(capture_dir, my_per_frame):
    frames = sorted(glob.glob(os.path.join(capture_dir, "sheet_[0-9]*.png")))
    list_path = os.path.join(capture_dir, "frames.txt")

    with open(list_path, "w") as f:
        for path in frames:
            f.write(f"file '{os.path.basename(path)}'\nduration {1.0 / FPS}\n")

    from PIL import Image
    width, height = Image.open(frames[0]).size
    mp4 = os.path.join(capture_dir, "sheet.mp4")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-f", "concat", "-safe", "0", "-i", list_path,
                    "-vf", label_filter(width, height, my_per_frame), "-r", str(FPS), "-c:v", "libx264",
                    "-pix_fmt", "yuv420p", "-crf", "18", mp4], check=True, cwd=capture_dir)

    gif = os.path.join(capture_dir, "atlas_mantle.gif")
    crop = (f"select='not(mod(n\\,{GIF_EVERY}))',setpts=N/{GIF_FPS}/TB,split[x][y];"
            f"[x]crop={width // 3}:{height // 2}:0:0[a];"
            f"[y]crop={width // 3}:{height // 2}:{2 * width // 3}:0[m];[a][m]hstack,scale=iw/2:-1,"
            f"drawtext=fontfile='{FONT}':text='t = %{{eif\\:n*{GIF_EVERY * my_per_frame}\\:d}} My':x=w-tw-8:y=h-th-6:"
            "fontsize=16:fontcolor=white:box=1:boxcolor=black@0.6:boxborderw=3,"
            "split[s0][s1];[s0]palettegen=max_colors=128[p];[s1][p]paletteuse=dither=bayer")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-f", "concat", "-safe", "0", "-i", list_path,
                    "-filter_complex", "[0:v]" + crop, gif], check=True, cwd=capture_dir)
    os.remove(list_path)
    print(mp4)
    print(gif)


if __name__ == "__main__":
    main(sys.argv[1], int(sys.argv[2]))
