"""Full-layer frame capture for visual inspection: every map layer in equal-earth, four layers in both polar caps, and a
.pghp state dump per frame, in the layout planet_inspector.py reads.

usage: planet_anim_capture_full.py EXE OUT_DIR PRESET SEED ORDER DT FRAME_MY END_MY

Runs PlanetGenLoom headless at 4096 x 2048 with rift, erosion and plumes on. Run planet_ocean_order.py on OUT_DIR
afterwards for the coherence, isochron and defects layers.
"""
import os, re, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from planet_regression import JsonRpcClient

EXE, OUT, PRESET = sys.argv[1], sys.argv[2], sys.argv[3]
SEED, ORDER = int(sys.argv[4]), int(sys.argv[5])
DT, FRAME_MY, END_MY = float(sys.argv[6]), float(sys.argv[7]), float(sys.argv[8])
W, H = 4096, 2048
EE_LAYERS = {"atlas": 7, "plates": 1, "age": 2, "elevation": 0, "relief": 3, "thickness": 11, "fronts": 4, "plumes": 6, "boundaries": 9, "tiles": 10}
POLAR_LAYERS = ("atlas", "plates", "age", "fronts")
EQUAL_EARTH, POLAR_NORTH, POLAR_SOUTH = 1, 4, 5

os.makedirs(OUT, exist_ok=True)
env = os.environ.copy()
env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"
proc = subprocess.Popen([EXE, f"--preset={PRESET}", f"--seed={SEED}", f"--order={ORDER}", f"--dt={DT}",
                         f"--width={W}", f"--height={H}", "--plumes=default", "--rift=on", "--erosion=on",
                         "--tool-port=0", f"--capture-dir={OUT}"],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1, env=env)
port = None

while port is None:
    line = proc.stdout.readline()

    if not line:
        print(proc.stderr.read())
        raise SystemExit(1)

    m = re.search(r"listening on 127\.0\.0\.1:(\d+)", line)
    port = int(m.group(1)) if m else None

c = JsonRpcClient("127.0.0.1", port)
frames = int(round(END_MY / FRAME_MY)) + 1
steps_per_frame = int(round(FRAME_MY / DT))
start = time.time()

try:
    for k in range(frames):
        if k > 0:
            c.call("planet.step", {"Steps": steps_per_frame, "Dt": DT})

        for layer, mode in EE_LAYERS.items():
            c.call("planet.capture", {"Downsample": 1, "Mode": mode, "Projection": EQUAL_EARTH,
                                      "Name": f"{layer}_ee_{k:04d}"})

            if layer in POLAR_LAYERS:
                # the polar projections draw a 2048 px disk in the middle of the 4096 x 2048 map: take that square
                c.call("planet.capture_region", {"X": (W - H) // 2, "Y": 0, "Width": H, "Height": H, "Mode": mode,
                                                 "Projection": POLAR_NORTH, "Name": f"{layer}_pn_{k:04d}"})
                c.call("planet.capture_region", {"X": (W - H) // 2, "Y": 0, "Width": H, "Height": H, "Mode": mode,
                                                 "Projection": POLAR_SOUTH, "Name": f"{layer}_ps_{k:04d}"})

        c.call("planet.dump_state", {"Name": f"state_{k:04d}"})

        if k % 10 == 0:
            print(f"frame {k}/{frames - 1} ({k * FRAME_MY:.1f} My), {time.time() - start:.0f} s elapsed", flush=True)
finally:
    c.call("planet.quit")
    c.close()
    proc.communicate(timeout=120)

print(f"done in {time.time() - start:.0f} s")
