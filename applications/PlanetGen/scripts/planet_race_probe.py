"""Runs K identical PlanetGenLoom tool apps in lockstep and reports the first dump where any two runs differ.

usage: planet_race_probe.py <exe> <out_dir> --runs=K --steps=N --chunk=C [--dense-from=S] [--stage=end] [--keep=1]
       [--extra=--arg ...]

The earth preset at order 7, dt 0.5, with rift, erosion and plumes off unless --extra turns them on. Every run must
give the same dump after every chunk; the first difference prints the fields and points that differ.
"""
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from planet_healpix_analysis import load_pghp
from planet_regression import JsonRpcClient


def option(name, fallback):
    for arg in sys.argv[3:]:
        if arg.startswith(f"--{name}="):
            return arg.split("=", 1)[1]
    return fallback


def launch(exe, out_dir, extra):
    os.makedirs(out_dir, exist_ok=True)
    env = os.environ.copy()
    env["VK_LOADER_LAYERS_DISABLE"] = "VK_LAYER_OBS_HOOK"
    cmd = [exe, "--preset=earth", "--shaping=earth", "--order=7", "--dt=0.5", "--plumes=none", "--rift=off",
           "--erosion=off", "--tool-port=0", "--width=256", "--height=128", f"--capture-dir={out_dir}"] + extra
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1, env=env)
    deadline = time.time() + 60.0

    while time.time() < deadline:
        line = proc.stdout.readline()
        match = re.search(r"ToolServer listening on 127\.0\.0\.1:(\d+)", line or "")
        if match:
            return proc, JsonRpcClient("127.0.0.1", int(match.group(1)))
        if not line:
            break

    raise RuntimeError("tool app did not start")


def describe(a, b):
    parts = []
    for field in a.dtype.names:
        differ = a[field] != b[field]
        if np.issubdtype(a[field].dtype, np.floating):
            differ &= ~(np.isnan(a[field]) & np.isnan(b[field]))
        count = int(np.count_nonzero(differ))
        if count:
            idx = np.nonzero(differ)[0][:6]
            parts.append(f"{field}: {count} cells, e.g. {list(zip(idx.tolist(), a[field][idx].tolist(), b[field][idx].tolist()))}")
    return parts


def main():
    exe, out_root = sys.argv[1], sys.argv[2]
    runs = int(option("runs", "3"))
    steps = int(option("steps", "200"))
    chunk = int(option("chunk", "10"))
    stage = option("stage", "end")
    dense_from = int(option("dense-from", "1000000"))
    extra = [arg.split("=", 1)[1] for arg in sys.argv[3:] if arg.startswith("--extra=")]
    apps = [launch(exe, os.path.join(out_root, f"run{k}"), extra) for k in range(runs)]
    done = 0
    previous = None

    try:
        while done < steps:
            count = 1 if done >= dense_from else chunk
            for _, client in apps:
                client.call("planet.step", {"Steps": count, "Dt": 0.5})
            done += count
            paths = [client.call("planet.dump_state", {"Name": f"s{done:04d}", "Stage": stage})["Path"] for _, client in apps]
            cells = [load_pghp(path)[1] for path in paths]
            if option("keep", "0") != "1":
                for path in paths:
                    os.remove(path)
            bad = [(0, k) for k in range(1, runs) if cells[0].tobytes() != cells[k].tobytes()]

            if bad:
                print(f"first divergence in the dump after step {done} (stage {stage}):")
                for i, k in bad:
                    print(f"  run{i} vs run{k}:")
                    for line in describe(cells[i], cells[k]):
                        print(f"    {line}")
                if previous is not None:
                    i, k = bad[0]
                    differ = np.nonzero(np.any(cells[i].view(np.uint8).reshape(len(cells[i]), -1) !=
                                               cells[k].view(np.uint8).reshape(len(cells[k]), -1), axis=1))[0]
                    print(f"  differing points: {differ[:10].tolist()}")
                    print("  previous dump (equal in all runs) at those points:")
                    for point in differ[:8]:
                        print(f"    {point}: prev {previous[point].tolist()}")
                        print(f"    {' ' * len(str(point))}  run{i} {cells[i][point].tolist()}")
                        print(f"    {' ' * len(str(point))}  run{k} {cells[k][point].tolist()}")
                return

            previous = cells[0]
            print(f"step {done}: {runs} runs equal", flush=True)

        print(f"no divergence in {steps} steps")
    finally:
        for proc, client in apps:
            client.close()
            proc.kill()


main()
