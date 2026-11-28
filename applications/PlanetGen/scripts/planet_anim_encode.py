"""Stack each frame (equal-earth map on top, north and south caps below) and encode one video per layer.

usage: planet_anim_encode.py FRAME_DIR OUT_DIR TAG FPS

Needs ffmpeg on PATH. Writes a 4096 and a 2048 video per layer.
"""
import os, subprocess, sys

frames, out, tag, fps = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
os.makedirs(out, exist_ok=True)

for layer in ("atlas", "plates", "age"):
    inputs = []
    for view in ("ee", "pn", "ps"):
        inputs += ["-framerate", fps, "-i", os.path.join(frames, f"{layer}_{view}_%04d.png")]
    stack = "[1:v][2:v]hstack=inputs=2[caps];[0:v][caps]vstack=inputs=2[full];[full]split=2[a][b];[b]scale=2048:2048:flags=lanczos[half]"
    full = os.path.join(out, f"{tag}_{layer}_4096.mp4")
    half = os.path.join(out, f"{tag}_{layer}_2048.mp4")
    cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y"] + inputs + [
        "-filter_complex", stack,
        "-map", "[a]", "-c:v", "libx264", "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-movflags", "+faststart", full,
        "-map", "[half]", "-c:v", "libx264", "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-movflags", "+faststart", half,
    ]
    print(layer, flush=True)
    subprocess.run(cmd, check=True)
    print(f"  {full} {os.path.getsize(full) // (1 << 20)} MB, {half} {os.path.getsize(half) // (1 << 20)} MB", flush=True)
