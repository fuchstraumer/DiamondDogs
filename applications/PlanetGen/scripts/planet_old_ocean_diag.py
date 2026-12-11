"""Old-ocean diagnostics D1-D4 for one PlanetGenLoom batch run made with --diag-dir (and --diag-dump-every).

usage: planet_old_ocean_diag.py RUN_DIR AGES [--old-my=180]
  RUN_DIR holds plates.csv, kills.csv and state_<My>.pghp (the batch loop writes them).
  AGES: comma-separated My of the dumps to study, e.g. 200,400.

D1  Where the old ocean is, at each dump: its plate, its distance to the nearest ridge, trench and transform, the
    slab and rift terms of that plate, and whether that plate moves toward its convergent boundaries.
D2  The age of the ocean that the trenches consume (kills.csv) against the age of the ocean that exists.
D3  The force terms per plate over time (plates.csv): slab, rift, the balance target, the speed.
D4  Plate deaths and births: the step where a plate's cell count reaches 0 (or leaves 0), and the likely cause.

Boundaries come from the dump and the pole rates of the same step. Two 4-neighbour cells with different owners make
a boundary; the relative surface velocity along the normal between them gives its class. Closing faster than
CLASS_KM_MY is convergent, opening faster is divergent (a ridge), and a boundary whose tangential speed is larger than
its normal speed is a transform. Distances are breadth-first hops on the 4-neighbour graph, times the cell size.
"""
import argparse
import csv
import math
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from planet_healpix_analysis import PGHP_FLAG_ALIVE, PGHP_FLAG_CONTINENTAL, get_healpix_geometry, load_pghp

RADIUS_KM = 6370.0
CLASS_KM_MY = 2.0
NO_PLATE = 255
MAX_HOPS = 600


def read_plates(path):
    """Returns {step: {plate: row}} with float values, and the dt between rows."""
    out = defaultdict(dict)
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            step = int(row["step"])
            plate = int(row["plate"])
            out[step][plate] = {key: float(value) for key, value in row.items()}
    return out


def read_kills(path):
    """Returns (bin_my list, cause names, {step: {plate: np.array(age bins)}}, {step: {plate: {cause: cells}}})."""
    out = defaultdict(dict)
    causes = defaultdict(dict)
    with open(path, newline="") as handle:
        reader = csv.reader(handle)
        header = next(reader)
        age_columns = [i for i, name in enumerate(header) if name.startswith("age")]
        cause_columns = [i for i, name in enumerate(header) if i >= 3 and not name.startswith("age") and "_age" not in name
                         and not name.startswith("class_") and not name.startswith("closing_")]
        bins = [int(header[i][3:]) for i in age_columns]
        names = [header[i] for i in cause_columns]
        for row in reader:
            step = int(row[0])
            plate = int(row[2])
            out[step][plate] = np.array([int(row[i]) for i in age_columns], dtype=np.int64)
            causes[step][plate] = {header[i]: int(row[i]) for i in cause_columns}
    return bins, names, out, causes


def unit_vectors(order):
    z, phi, neighbors = get_healpix_geometry(order)
    sin_theta = np.sqrt(np.maximum(1.0 - z * z, 0.0))
    pos = np.stack([sin_theta * np.cos(phi), sin_theta * np.sin(phi), z], axis=1)
    return pos, neighbors


def bfs_hops(neighbors, seeds):
    """Hop distance from every cell to the nearest seed cell (MAX_HOPS when none is reached)."""
    n = neighbors.shape[0]
    dist = np.full(n, MAX_HOPS, dtype=np.int32)
    frontier = np.flatnonzero(seeds)
    dist[frontier] = 0
    hop = 0
    while frontier.size and hop < MAX_HOPS - 1:
        hop += 1
        candidates = neighbors[frontier].ravel()
        candidates = candidates[candidates >= 0]
        candidates = np.unique(candidates)
        fresh = candidates[dist[candidates] == MAX_HOPS]
        dist[fresh] = hop
        frontier = fresh
    return dist


def plate_omega(plate_row):
    """Rotation vector in rad/My (pole axis times rate) from a plates.csv row."""
    rate = plate_row["speed_km_my"] / RADIUS_KM
    return np.array([plate_row["pole_x"], plate_row["pole_y"], plate_row["pole_z"]]) * rate


def classify_boundaries(owner, pos, neighbors, plates_at_step):
    """Per cell: True where the cell lies on a ridge, trench (convergent) or transform boundary, and the per-plate
    boundary lengths (in cell edges) of each class plus the plate's own normal speed at its convergent edges."""
    n = owner.shape[0]
    omegas = np.zeros((256, 3))
    for plate, row in plates_at_step.items():
        omegas[plate] = plate_omega(row)

    ridge = np.zeros(n, dtype=bool)
    trench = np.zeros(n, dtype=bool)
    transform = np.zeros(n, dtype=bool)
    per_plate = defaultdict(lambda: {"conv": 0, "div": 0, "trans": 0, "slow": 0, "toward_sum": 0.0})

    for direction in range(neighbors.shape[1]):
        other = neighbors[:, direction]
        valid = (other >= 0)
        cells = np.flatnonzero(valid)
        other = other[valid]
        a = owner[cells]
        b = owner[other]
        edge = (a != b) & (a != NO_PLATE) & (b != NO_PLATE)
        cells = cells[edge]
        other = other[edge]
        a = a[edge].astype(np.int64)
        b = b[edge].astype(np.int64)

        p = pos[cells]
        normal = pos[other] - p
        normal -= (normal * p).sum(axis=1, keepdims=True) * p
        normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-12)
        va = np.cross(omegas[a], p) * RADIUS_KM
        vb = np.cross(omegas[b], p) * RADIUS_KM
        rel = va - vb
        closing = (rel * normal).sum(axis=1)
        tangential = np.linalg.norm(rel - closing[:, None] * normal, axis=1)
        own_toward = (va * normal).sum(axis=1)

        is_trans = (tangential > np.abs(closing)) & (tangential > CLASS_KM_MY)
        is_conv = (~is_trans) & (closing > CLASS_KM_MY)
        is_div = (~is_trans) & (closing < -CLASS_KM_MY)
        is_slow = ~(is_trans | is_conv | is_div)

        trench[cells[is_conv]] = True
        ridge[cells[is_div]] = True
        transform[cells[is_trans]] = True

        for plate in np.unique(a):
            mine = a == plate
            stats = per_plate[int(plate)]
            stats["conv"] += int(np.count_nonzero(mine & is_conv))
            stats["div"] += int(np.count_nonzero(mine & is_div))
            stats["trans"] += int(np.count_nonzero(mine & is_trans))
            stats["slow"] += int(np.count_nonzero(mine & is_slow))
            stats["toward_sum"] += float(own_toward[mine & is_conv].sum())

    return ridge, trench, transform, per_plate


def nearest_step(plates, time_my):
    return min(plates, key=lambda step: abs(next(iter(plates[step].values()))["time_my"] - time_my))


def d1(run_dir, age_my, plates, old_my):
    header, cells = load_pghp(os.path.join(run_dir, f"state_{age_my:04d}.pghp"))
    order = header["order"]
    pos, neighbors = unit_vectors(order)
    cell_km = math.sqrt(4.0 * math.pi / header["point_count"]) * RADIUS_KM
    step = nearest_step(plates, header["time_my"])
    at_step = {plate: row for plate, row in plates[step].items() if row["cells"] > 0}

    owner = cells["owner_plate"]
    alive = (cells["flags"] & PGHP_FLAG_ALIVE) != 0
    ocean = alive & ((cells["flags"] & PGHP_FLAG_CONTINENTAL) == 0)
    age = cells["crust_age_my"].astype(np.float64)
    old = ocean & (age > old_my)
    initial = ocean & (age >= header["time_my"] - 0.5)

    ridge, trench, transform, per_plate = classify_boundaries(owner, pos, neighbors, at_step)
    dump_front = (cells["front"] == 1) | (cells["front"] == 2)
    d_ridge = bfs_hops(neighbors, ridge) * cell_km
    d_trench = bfs_hops(neighbors, trench | dump_front) * cell_km
    d_trans = bfs_hops(neighbors, transform) * cell_km
    any_boundary = np.minimum(np.minimum(d_ridge, d_trench), d_trans)

    print(f"\n--- D1 at {header['time_my']:.0f} My (plates row step {step}), cell {cell_km:.1f} km")
    print(f"ocean {100 * ocean.mean():.1f}% of surface; old (> {old_my} My) {100 * old.sum() / ocean.sum():.1f}% of ocean; "
          f"initial crust (age >= t, never consumed) {100 * initial.sum() / ocean.sum():.1f}% of ocean, "
          f"{100 * initial.sum() / max(old.sum(), 1):.0f}% of the old ocean")

    def quant(values):
        q = np.quantile(values, [0.1, 0.5, 0.9])
        return f"p10 {q[0]:5.0f}  p50 {q[1]:5.0f}  p90 {q[2]:5.0f} km"

    young = ocean & (age < 60.0)
    print(f"distance to nearest ridge      old: {quant(d_ridge[old])} | young<60: {quant(d_ridge[young])}")
    print(f"distance to nearest trench     old: {quant(d_trench[old])} | young<60: {quant(d_trench[young])}")
    print(f"distance to nearest transform  old: {quant(d_trans[old])} | young<60: {quant(d_trans[young])}")
    print(f"distance to any boundary       old: {quant(any_boundary[old])} | young<60: {quant(any_boundary[young])}")

    print("plate  cells  ocean%  old%ofPlateOcean  share_of_old  speed |slab| |rift| |target| drag  "
          "edges conv/div/trans/slow  toward_conv")
    total_old = max(old.sum(), 1)
    rows = []
    for plate, row in sorted(at_step.items()):
        mine = owner == plate
        plate_ocean = np.count_nonzero(mine & ocean)
        plate_old = np.count_nonzero(mine & old)
        stats = per_plate.get(plate, {"conv": 0, "div": 0, "trans": 0, "slow": 0, "toward_sum": 0.0})
        slab = math.sqrt(row["slab_x"] ** 2 + row["slab_y"] ** 2 + row["slab_z"] ** 2)
        rift = math.sqrt(row["rift_x"] ** 2 + row["rift_y"] ** 2 + row["rift_z"] ** 2)
        target = math.sqrt(row["target_x"] ** 2 + row["target_y"] ** 2 + row["target_z"] ** 2)
        toward = stats["toward_sum"] / stats["conv"] if stats["conv"] else float("nan")
        rows.append((plate_old, plate, row, plate_ocean, stats, slab, rift, target, toward, np.count_nonzero(mine)))

    for plate_old, plate, row, plate_ocean, stats, slab, rift, target, toward, visible in sorted(rows, key=lambda r: -r[0]):
        print(f"{plate:5d} {visible:6d} {100 * plate_ocean / max(visible, 1):6.0f} {100 * plate_old / max(plate_ocean, 1):17.0f} "
              f"{100 * plate_old / total_old:13.1f} {row['speed_km_my']:6.1f} {slab:5.1f} {rift:6.1f} {target:8.1f} "
              f"{row['basal_drag']:4.2f}  {stats['conv']:5d}/{stats['div']:4d}/{stats['trans']:4d}/{stats['slow']:4d}  {toward:10.1f}")

    no_slab_old = sum(r[0] for r in rows if r[5] < 1.0)
    print(f"old ocean on plates with |slab| < 1 km/My: {100 * no_slab_old / total_old:.1f}%")
    return age, ocean


def d2(run_dir, bins, kills, plates, dumps):
    print("\n--- D2 trench kills by crust age (cells), against the ocean that exists")
    totals = np.zeros(len(bins), dtype=np.int64)
    windows = {}
    for step, per_plate in kills.items():
        for counts in per_plate.values():
            totals += counts
    for age_my, (age, ocean) in dumps.items():
        window = np.zeros(len(bins), dtype=np.int64)
        time_steps = sorted(plates)
        dt = plates[time_steps[1]][0]["time_my"] - plates[time_steps[0]][0]["time_my"]
        lo_step = int(round((age_my - 50) / dt))
        hi_step = int(round(age_my / dt))
        for step, per_plate in kills.items():
            if lo_step < step <= hi_step:
                for counts in per_plate.values():
                    window += counts
        windows[age_my] = window

    # the last kill bin (bins[-1]) is open-ended, so the last group starts there
    edges = [0, 30, 60, 90, 120, 150, 180, 250, bins[-1]]
    def group(hist):
        out = []
        for lo, hi in zip(edges, edges[1:] + [10_000]):
            out.append(sum(h for b, h in zip(bins, hist) if lo <= b < hi))
        return np.array(out, dtype=np.float64)

    labels = [f"{lo}-{hi}" for lo, hi in zip(edges, edges[1:])] + [f">={edges[-1]}"]
    print("age bin My         " + " ".join(f"{label:>8s}" for label in labels))
    print("kills, whole run   " + " ".join(f"{v:8.0f}" for v in group(totals)))
    for age_my, window in windows.items():
        age, ocean = dumps[age_my]
        area = np.array([np.count_nonzero(ocean & (age >= lo) & (age < hi))
                         for lo, hi in zip(edges, edges[1:] + [10_000])], dtype=np.float64)
        kill = group(window)
        print(f"kills {age_my - 50}-{age_my} My    " + " ".join(f"{v:8.0f}" for v in kill))
        print(f"  kill share %     " + " ".join(f"{100 * v / max(kill.sum(), 1):8.1f}" for v in kill))
        print(f"  area at {age_my} %   " + " ".join(f"{100 * v / max(area.sum(), 1):8.1f}" for v in area))
        hazard = kill / np.maximum(area, 1) / 50.0 * 100.0
        print(f"  consumed %/My    " + " ".join(f"{v:8.3f}" for v in hazard))

    # Whole-ocean consumption rate per 50 My window: trench kills / ocean cells / My. With a rate h that does not
    # depend on age, a steady state has P(age > A) = exp(-h A).
    time_steps = sorted(plates)
    dt = plates[time_steps[1]][0]["time_my"] - plates[time_steps[0]][0]["time_my"]
    ocean_cells = next(iter(dumps.values()))[1].sum()
    print("window My   trench kills   h %/My   exp(-h*180) %")
    for lo in range(0, int(round(time_steps[-1] * dt)), 50):
        window = sum(int(c.sum()) for step, per_plate in kills.items() if lo / dt < step <= (lo + 50) / dt
                     for c in per_plate.values())
        h = window / ocean_cells / 50.0
        print(f"{lo:4d}-{lo + 50:<4d} {window:13d} {100 * h:8.3f} {100 * math.exp(-180.0 * h):14.1f}")


def d3(plates):
    print("\n--- D3 force budget over time (area-weighted means over live plates, km/My)")
    print("time   plates  |slab|  |rift|  |target|  speed  drag  brake>0  slab<1km/My(area%)  rift-driven(area%)")
    for step in sorted(plates):
        rows = [r for r in plates[step].values() if r["cells"] > 0]
        time_my = rows[0]["time_my"] if rows else 0.0
        if int(round(time_my)) % 25 != 0 or abs(time_my - round(time_my)) > 1e-3:
            continue
        area = np.array([r["cells"] for r in rows])
        w = area / area.sum()
        slab = np.array([math.sqrt(r["slab_x"] ** 2 + r["slab_y"] ** 2 + r["slab_z"] ** 2) for r in rows])
        rift = np.array([math.sqrt(r["rift_x"] ** 2 + r["rift_y"] ** 2 + r["rift_z"] ** 2) for r in rows])
        target = np.array([math.sqrt(r["target_x"] ** 2 + r["target_y"] ** 2 + r["target_z"] ** 2) for r in rows])
        speed = np.array([r["speed_km_my"] for r in rows])
        drag = np.array([r["basal_drag"] for r in rows])
        brake = np.array([r["brake_weight"] for r in rows])
        print(f"{time_my:5.0f} {len(rows):7d} {np.dot(w, slab):7.1f} {np.dot(w, rift):7.1f} {np.dot(w, target):9.1f} "
              f"{np.dot(w, speed):6.1f} {np.dot(w, drag):5.2f} {np.count_nonzero(brake > 0):8d} "
              f"{100 * w[slab < 1.0].sum():19.0f} {100 * w[rift > slab].sum():19.0f}")


def d4(plates, kills, causes, point_count):
    print("\n--- D4 plate deaths and births")
    steps = sorted(plates)
    previous = {}
    deaths = []
    kill_window = 10
    for step in steps:
        now = {plate: int(r["cells"]) for plate, r in plates[step].items()}
        time_my = next(iter(plates[step].values()))["time_my"]
        for plate, cells in now.items():
            before = previous.get(plate, 0)
            if before > 0 and cells == 0:
                recent = sum(int(kills.get(s, {}).get(plate, np.zeros(1)).sum()) for s in range(step - kill_window + 1, step + 1))
                last = int(kills.get(step, {}).get(plate, np.zeros(1)).sum())
                cleared = causes.get(step, {}).get(plate, {})
                losses = dict(cleared)
                losses["trench"] = last
                cause = max(losses, key=losses.get) if any(losses.values()) else "none counted"
                share = before / point_count
                detail = " ".join(f"{name}={value}" for name, value in losses.items() if value)
                print(f"{time_my:6.1f} My  plate {plate:2d} died: {before} cells ({100 * share:.2f}% of sphere) the step before; "
                      f"cause {cause} [{detail}]; trench kills last {kill_window} steps {recent}")
                deaths.append((time_my, plate, before, cause))
            elif before == 0 and cells > 0 and step != steps[0]:
                print(f"{time_my:6.1f} My  plate {plate:2d} born: {cells} cells ({100 * cells / point_count:.2f}%)")
        previous = now

    big = [d for d in deaths if d[2] / point_count >= 0.01]
    by_cause = defaultdict(int)
    for d in big:
        by_cause[d[3]] += 1
    print(f"deaths of plates >= 1% of the sphere: {len(big)}; by cause: {dict(by_cause)}")
    totals = defaultdict(int)
    for per_plate in causes.values():
        for counts in per_plate.values():
            for name, value in counts.items():
                totals[name] += value
    trench_total = sum(int(c.sum()) for per_plate in kills.values() for c in per_plate.values())
    print(f"cells lost over the run: trench {trench_total}, " + ", ".join(f"{k} {v}" for k, v in totals.items()))
    print("live plates:", ", ".join(
        f"{plates[s][0]['time_my']:.0f}My={sum(1 for r in plates[s].values() if r['cells'] > 0)}"
        for s in steps if abs(plates[s][0]["time_my"] % 50) < 1e-3))


def main():
    parser = argparse.ArgumentParser(description="Old-ocean diagnostics D1-D4 for one --diag-dir run.")
    parser.add_argument("run_dir")
    parser.add_argument("ages")
    parser.add_argument("--old-my", type=float, required=True)
    args = parser.parse_args()

    plates = read_plates(os.path.join(args.run_dir, "plates.csv"))
    bins, _, kills, causes = read_kills(os.path.join(args.run_dir, "kills.csv"))
    dumps = {}
    for age_my in [int(a) for a in args.ages.split(",")]:
        dumps[age_my] = d1(args.run_dir, age_my, plates, args.old_my)

    d2(args.run_dir, bins, kills, plates, dumps)
    d3(plates)
    _, first = load_pghp(os.path.join(args.run_dir, f"state_{int(args.ages.split(',')[0]):04d}.pghp"))
    d4(plates, kills, causes, first.shape[0])


if __name__ == "__main__":
    main()
