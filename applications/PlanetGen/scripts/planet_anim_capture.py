"""Frame capture for the PlanetGen animations: equal-earth map plus both polar caps, for several layers.

usage: planet_anim_capture.py EXE OUT_DIR PRESET DT FRAME_MY END_MY [FRAMES_LIMIT]

Runs PlanetGenLoom headless at order 8, 4096 x 2048, with rift, erosion and plumes on. Encode the frames with
planet_anim_encode.py.
"""
import os, re, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from planet_regression import JsonRpcClient

EXE, OUT, PRESET = sys.argv[1], sys.argv[2], sys.argv[3]
DT, FRAME_MY, END_MY = float(sys.argv[4]), float(sys.argv[5]), float(sys.argv[6])
LIMIT = int(sys.argv[7]) if len(sys.argv) > 7 else None
W, H = 4096, 2048
LAYERS = {"atlas": 7, "plates": 1, "age": 2}
EQUAL_EARTH, POLAR_NORTH, POLAR_SOUTH = 1, 4, 5

os.makedirs(OUT, exist_ok=True)
env = os.environ.copy()
env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"
proc = subprocess.Popen([EXE, f"--preset={PRESET}", "--order=8", f"--dt={DT}", f"--width={W}", f"--height={H}",
                         "--plumes=default", "--rift=on", "--erosion=on", "--tool-port=0", f"--capture-dir={OUT}"],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1, env=env)
port = None
while port is None:
    line = proc.stdout.readline()
    if not line:
        print(proc.stderr.read()); raise SystemExit(1)
    m = re.search(r"listening on 127\.0\.0\.1:(\d+)", line)
    port = int(m.group(1)) if m else None
c = JsonRpcClient("127.0.0.1", port)

frames = int(round(END_MY / FRAME_MY)) + 1
steps_per_frame = int(round(FRAME_MY / DT))
start = time.time()

try:
    for k in range(frames if LIMIT is None else min(frames, LIMIT)):
        if k > 0:
            c.call("planet.step", {"Steps": steps_per_frame, "Dt": DT})

        for layer, mode in LAYERS.items():
            c.call("planet.capture", {"Downsample": 1, "Mode": mode, "Projection": EQUAL_EARTH,
                                      "Name": f"{layer}_ee_{k:04d}"})
            # the polar projections draw a 2048 px disk in the middle of the 4096 x 2048 map: take that square
            c.call("planet.capture_region", {"X": (W - H) // 2, "Y": 0, "Width": H, "Height": H, "Mode": mode,
                                             "Projection": POLAR_NORTH, "Name": f"{layer}_pn_{k:04d}"})
            c.call("planet.capture_region", {"X": (W - H) // 2, "Y": 0, "Width": H, "Height": H, "Mode": mode,
                                             "Projection": POLAR_SOUTH, "Name": f"{layer}_ps_{k:04d}"})

        if k % 20 == 0:
            elapsed = time.time() - start
            print(f"frame {k}/{frames - 1} ({k * FRAME_MY:.1f} My), {elapsed:.0f} s elapsed", flush=True)
finally:
    c.call("planet.quit"); c.close(); proc.communicate(timeout=120)

print(f"done in {time.time() - start:.0f} s")
