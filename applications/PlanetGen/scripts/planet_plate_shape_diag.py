"""Plate-shape diagnostic for one PlanetGenLoom batch run made with --diag-dir and --diag-dump-every.

usage: planet_plate_shape_diag.py RUN_DIR --min-plate-share=0.005

Reads every state_<My>.pghp (visible owner of each world cell) and plates.csv (cell counts per step). Per plate and
dump it measures:
  cap_ratio   compactness (4 pi A / P^2) divided by that of a spherical cap of the same cell count on the same grid.
              1 is cap-like; small is ragged or long. The ratio removes the staircase bias of 4-neighbour perimeters.
  elong       A / (pi r_in^2), r_in = the largest distance from any plate cell to the plate's own edge. A cap is ~1;
              a sliver of width w and length L is ~ 4 L / (pi w).
  wrap        resultant length of the plate's unit vectors over that of a cap of the same area. 1 is cap-like; near 0
              the plate spreads around the sphere (a belt, a ring, or a C around a continent).
  pieces      connected pieces of >= 64 cells, and the share of the largest.
  encloses    area (share of sphere) of other ground that the plate surrounds completely (the plate is a ring).
  coarse      cap_ratio at order 5 (majority owner of each 8x8 block): shape without cell-scale edge roughness.
  hull_fill   plate area over the area of its spherical convex hull. A C shape around a continent or a bent belt
              scores low; a cap scores ~1.
  straight    local straightness of the boundaries: around sampled boundary cells, the window of nearest cells of
              the same boundary (~STRAIGHT_WINDOW_KM of line) and its rms distance from the best-fit great circle.
              The rms of a perfect great-circle cut on the same grid is the reference; a window within 1.5x of it
              (and spanning >= 70% of the window length, so it is a line and not a blob) counts as straight.
  cont        continental fragments (4-connected continental cells of one plate, >= 64 cells): count, and the count
              and area of fragments with elong > 4 (slivers).
Then the rift events: each plate that appears in plates.csv with >= 1% of the sphere, measured at the first dump
after its birth, with the parent (the plate that lost the most cells in that step).
"""
import argparse
import csv
import glob
import math
import os
import re
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components
from scipy.spatial import Delaunay
from planet_healpix_analysis import PGHP_FLAG_ALIVE, PGHP_FLAG_CONTINENTAL, get_healpix_geometry, load_pghp

RADIUS_KM = 6370.0
COARSE_DROP = 3
STRAIGHT_WINDOW_KM = 1000.0
STRAIGHT_STRIDE = 6
NO_PLATE = 255
MIN_PIECE_CELLS = 64


def geometry(order):
    z, phi, neighbors = get_healpix_geometry(order)
    sin_theta = np.sqrt(np.maximum(1.0 - z * z, 0.0))
    pos = np.stack([sin_theta * np.cos(phi), sin_theta * np.sin(phi), z], axis=1)
    rows = np.repeat(np.arange(neighbors.shape[0]), neighbors.shape[1])
    cols = neighbors.ravel()
    keep = (cols >= 0) & (rows < cols)
    return pos, neighbors, rows[keep], cols[keep]


def components(n, rows, cols, edge_mask):
    graph = coo_matrix((np.ones(int(edge_mask.sum()), dtype=np.int8), (rows[edge_mask], cols[edge_mask])), shape=(n, n))
    return connected_components(graph, directed=False)


def cap_compactness(pos, neighbors, center, cells):
    """4 pi A / P^2 (in cell units) of the cap of `cells` cells around `center` on this grid."""
    order = np.argsort(-(pos @ center))
    inside = np.zeros(pos.shape[0], dtype=bool)
    inside[order[:cells]] = True
    other = neighbors[inside]
    perimeter = np.count_nonzero((other >= 0) & ~inside[np.maximum(other, 0)])
    return 4.0 * math.pi * cells / max(perimeter, 1) ** 2


def hull_fill(pos_coarse, mine_coarse):
    """Share of the spherical convex hull of the plate (coarse cells) that the plate fills."""
    points = pos_coarse[mine_coarse]
    if points.shape[0] < 8:
        return 1.0
    mean = points.mean(axis=0)
    if np.linalg.norm(mean) < 0.2:
        return float("nan")
    # the conic hull of the points: a direction d is inside when a short step along d is inside hull(points + origin)
    hull = Delaunay(np.vstack([points, np.zeros((1, 3))]))
    inside = hull.find_simplex(pos_coarse * 1.0e-3) >= 0
    return float(mine_coarse.sum() / max(inside.sum(), 1))


def local_line_rms(pos, cells, labels, window, stride):
    """For every stride-th boundary cell: the rms distance (km) of its `window` nearest boundary cells of the same
    chain from their best-fit great circle, and the span (km) of that window."""
    from scipy.spatial import cKDTree
    rms_all = []
    span_all = []
    order = np.argsort(labels, kind="stable")
    cells = cells[order]
    labels = labels[order]
    starts = np.flatnonzero(np.r_[True, labels[1:] != labels[:-1]])
    ends = np.r_[starts[1:], cells.size]
    for start, end in zip(starts, ends):
        chain = cells[start:end]
        if chain.size < window:
            continue
        pts = pos[chain]
        tree = cKDTree(pts)
        centres = pts[::stride]
        _, idx = tree.query(centres, k=window)
        group = pts[idx]
        cov = np.einsum("nki,nkj->nij", group, group) / window
        big = np.sqrt(np.maximum(np.linalg.eigvalsh(cov)[:, 0], 0.0)) * RADIUS_KM
        small_count = max(window // 4, 4)
        near = group[:, :small_count, :]
        cov_small = np.einsum("nki,nkj->nij", near, near) / small_count
        small = np.sqrt(np.maximum(np.linalg.eigvalsh(cov_small)[:, 0], 0.0)) * RADIUS_KM
        # the bend at the large scale, with the cell-scale roughness (seen by the small window) removed
        rms_all.append(np.sqrt(np.maximum(big ** 2 - small ** 2, 0.0)))
        span_all.append(np.linalg.norm(group - group[:, :1, :], axis=2).max(axis=1) * RADIUS_KM)
    if not rms_all:
        return np.zeros(0), np.zeros(0)
    return np.concatenate(rms_all), np.concatenate(span_all)


def boundary_chains(owner, neighbors, rows, cols):
    """Boundary cells (owner touches another plate) and a label per cell: the (owner, lowest other plate) pair. A
    staircase line touches only diagonally, so 4-connected chains break it up; the nearest-cell window keeps the
    test local instead."""
    nb = np.maximum(neighbors, 0)
    other = np.where((neighbors >= 0) & (owner[nb] != owner[:, None]), owner[nb], 10_000).min(axis=1)
    on_edge = (other < 10_000) & (owner != NO_PLATE) & (other != NO_PLATE)
    cells = np.flatnonzero(on_edge)
    return cells, owner[cells] * 256 + other[cells]


def straight_reference(pos, neighbors, rows, cols, window, stride):
    """The local rms of a perfect great-circle cut on this grid (the floor that grid staircase noise sets)."""
    normal = np.array([0.3, -0.5, 0.81])
    normal /= np.linalg.norm(normal)
    owner = (pos @ normal > 0).astype(np.int32)
    cells, labels = boundary_chains(owner, neighbors, rows, cols)
    rms, _ = local_line_rms(pos, cells, labels, window, stride)
    return float(np.median(rms))


def straight_boundaries(owner, pos, neighbors, rows, cols, cell_km):
    """Local straightness of all boundaries: (rms array km, span array km) over sampled boundary cells."""
    window = max(int(STRAIGHT_WINDOW_KM / cell_km), 8)
    cells, labels = boundary_chains(owner, neighbors, rows, cols)
    return local_line_rms(pos, cells, labels, window, STRAIGHT_STRIDE)


def edge_distance(owner, neighbors):
    """Hops from each cell to the nearest cell of its own plate that touches another owner."""
    n = owner.shape[0]
    nb = np.maximum(neighbors, 0)
    touches = ((neighbors >= 0) & (owner[nb] != owner[:, None])).any(axis=1)
    dist = np.full(n, -1, dtype=np.int32)
    frontier = np.flatnonzero(touches)
    dist[frontier] = 0
    hop = 0
    while frontier.size:
        hop += 1
        cand = neighbors[frontier]
        src = np.repeat(frontier, neighbors.shape[1])
        cand = cand.ravel()
        ok = (cand >= 0)
        cand = cand[ok]
        src = src[ok]
        ok = (dist[cand] < 0) & (owner[cand] == owner[src])
        fresh = np.unique(cand[ok])
        dist[fresh] = hop
        frontier = fresh
    return dist


def measure(path, geo, coarse_geo, min_cells):
    header, cells = load_pghp(path)
    pos, neighbors, rows, cols = geo
    pos_c, neighbors_c, _, _ = coarse_geo
    n = header["point_count"]
    cell_km = math.sqrt(4.0 * math.pi / n) * RADIUS_KM
    owner = np.where((cells["flags"] & PGHP_FLAG_ALIVE) != 0, cells["owner_plate"], NO_PLATE).astype(np.int32)

    same = owner[rows] == owner[cols]
    _, labels = components(n, rows, cols, same)
    dist = edge_distance(owner, neighbors)
    nb = np.maximum(neighbors, 0)
    boundary_edges = ((neighbors >= 0) & (owner[nb] != owner[:, None])).sum(axis=1)

    # majority owner of each coarse block (nested order: a block is 4^COARSE_DROP consecutive cells)
    block = 4 ** COARSE_DROP
    blocks = owner.reshape(-1, block)
    counts = np.zeros((blocks.shape[0], 256), dtype=np.int32)
    np.add.at(counts, (np.repeat(np.arange(blocks.shape[0]), block), blocks.ravel()), 1)
    owner_c = counts.argmax(axis=1)
    nb_c = np.maximum(neighbors_c, 0)
    boundary_c = ((neighbors_c >= 0) & (owner_c[nb_c] != owner_c[:, None])).sum(axis=1)

    # continental fragments: 4-connected continental cells of one plate
    continental = (owner != NO_PLATE) & ((cells["flags"] & PGHP_FLAG_CONTINENTAL) != 0)
    cont_same = continental[rows] & continental[cols] & same
    _, cont_labels = components(n, rows, cols, cont_same)
    cont_dist = edge_distance(np.where(continental, cont_labels, -1), neighbors)
    frag_max_dist = np.zeros(int(cont_labels.max()) + 1, dtype=np.int32)
    np.maximum.at(frag_max_dist, cont_labels[continental], cont_dist[continental])

    out = {"_straight": straight_boundaries(owner, pos, neighbors, rows, cols, cell_km)}
    for plate in np.unique(owner):
        if plate == NO_PLATE:
            continue
        mine = owner == plate
        area = int(mine.sum())
        if area < min_cells:
            continue
        perimeter = int(boundary_edges[mine].sum())
        mean = pos[mine].mean(axis=0)
        resultant = float(np.linalg.norm(mean))
        center = mean / max(resultant, 1e-12)
        share = area / n
        cap = cap_compactness(pos, neighbors, center, area)
        r_in = (int(dist[mine].max()) + 0.5) * cell_km
        piece_sizes = np.bincount(labels[mine])
        piece_sizes = piece_sizes[piece_sizes >= MIN_PIECE_CELLS]

        not_mine = ~mine
        _, outside = components(n, rows, cols, not_mine[rows] & not_mine[cols])
        outside_sizes = np.bincount(outside[not_mine])
        enclosed = int(outside_sizes.sum() - outside_sizes.max()) if outside_sizes.size > 1 else 0

        mine_c = owner_c == plate
        area_c = int(mine_c.sum())
        coarse = 1.0
        if area_c >= 8:
            mean_c = pos_c[mine_c].mean(axis=0)
            cap_c = cap_compactness(pos_c, neighbors_c, mean_c / max(np.linalg.norm(mean_c), 1e-12), area_c)
            coarse = (4.0 * math.pi * area_c / max(int(boundary_c[mine_c].sum()), 1) ** 2) / cap_c

        frag_labels = cont_labels[mine & continental]
        frag_sizes = np.bincount(frag_labels) if frag_labels.size else np.zeros(0, dtype=np.int64)
        frags = np.flatnonzero(frag_sizes >= MIN_PIECE_CELLS)
        slivers = 0
        sliver_cells = 0
        for frag in frags:
            frag_r = (int(frag_max_dist[frag]) + 0.5) * cell_km
            if (frag_sizes[frag] * cell_km ** 2) / (math.pi * frag_r ** 2) > 4.0:
                slivers += 1
                sliver_cells += int(frag_sizes[frag])

        out[int(plate)] = {
            "coarse": coarse,
            "hull_fill": hull_fill(pos_c, mine_c),
            "cont_frags": int(frags.size),
            "cont_slivers": slivers,
            "cont_sliver_share": sliver_cells / n,
            "share": share,
            "cap_ratio": (4.0 * math.pi * area / max(perimeter, 1) ** 2) / cap,
            "elong": (area * cell_km ** 2) / (math.pi * r_in ** 2),
            "wrap": resultant / max(1.0 - share, 1e-6),
            "pieces": int(piece_sizes.size),
            "largest": float(piece_sizes.max() / area) if piece_sizes.size else 1.0,
            "encloses": enclosed / n,
            "r_in_km": r_in,
        }
    return header["time_my"], out


def read_counts(path):
    out = defaultdict(dict)
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            out[int(row["step"])][int(row["plate"])] = (int(row["cells"]), float(row["time_my"]))
    return out


def flagged(m):
    return {
        "ragged": m["cap_ratio"] < 0.5,
        "coarse<0.6": m["coarse"] < 0.6,
        "hull<0.7": m["hull_fill"] < 0.7,
        "sliver": m["elong"] > 4.0,
        "wrap": m["wrap"] < 0.5,
        "split": m["pieces"] > 1,
        "ring": m["encloses"] > 0.002,
    }


def main():
    parser = argparse.ArgumentParser(description="Plate-shape diagnostic for one --diag-dir run.")
    parser.add_argument("run_dir")
    parser.add_argument("--min-plate-share", type=float, required=True)
    args = parser.parse_args()

    paths = sorted(glob.glob(os.path.join(args.run_dir, "state_*.pghp")),
                   key=lambda p: int(re.search(r"state_(\d+)", p).group(1)))
    header, _ = load_pghp(paths[0])
    geo = geometry(header["order"])
    coarse_geo = geometry(header["order"] - COARSE_DROP)
    min_cells = int(args.min_plate_share * header["point_count"])

    series = []
    for path in paths:
        series.append(measure(path, geo, coarse_geo, min_cells))

    names = ("ragged", "coarse<0.6", "hull<0.7", "sliver", "wrap", "split", "ring")
    print(f"plates >= {100 * args.min_plate_share:.1f}% of the sphere. Flags: ragged cap_ratio < 0.5, sliver elong > 4, "
          "wrap < 0.5, split = more than one piece, ring = encloses > 0.2% of the sphere.")
    print("time   plates  " + "  ".join(f"{name:>13s}" for name in names) +
          "   median cap coarse hull elong | cont frags slivers (area%)")
    totals = {name: [] for name in names}
    straight_series = []
    for time_my, plates in series:
        straight_series.append((time_my,) + plates.pop("_straight"))
        counts = {name: 0 for name in names}
        areas = {name: 0.0 for name in names}
        for m in plates.values():
            for name, hit in flagged(m).items():
                if hit:
                    counts[name] += 1
                    areas[name] += m["share"]
        for name in names:
            totals[name].append(areas[name])
        if int(round(time_my)) % 50 == 0:
            med = lambda key: np.median([m[key] for m in plates.values()])
            print(f"{time_my:5.0f} {len(plates):7d}  " +
                  "  ".join(f"{counts[name]:3d} ({100 * areas[name]:4.1f}%)" for name in names) +
                  f"   {med('cap_ratio'):10.2f} {med('coarse'):6.2f} {np.nanmedian([m['hull_fill'] for m in plates.values()]):4.2f}"
                  f" {med('elong'):5.1f} | {sum(m['cont_frags'] for m in plates.values()):10d}"
                  f" {sum(m['cont_slivers'] for m in plates.values()):7d}"
                  f" ({100 * sum(m['cont_sliver_share'] for m in plates.values()):4.1f}%)")
    print("mean area share flagged over all dumps: " +
          ", ".join(f"{name} {100 * np.mean(totals[name]):.1f}%" for name in names))

    cell_km = math.sqrt(4.0 * math.pi / header["point_count"]) * RADIUS_KM
    window = max(int(STRAIGHT_WINDOW_KM / cell_km), 8)
    reference = straight_reference(geo[0], geo[1], geo[2], geo[3], window, STRAIGHT_STRIDE)
    print()
    limit = max(2.0 * reference, 8.0)
    print(f"straight boundaries: bend = sqrt(rms(~{window * cell_km:.0f} km window)^2 - rms(1/4 window)^2) about the "
          f"best-fit great circle; a perfect cut on this grid gives {reference:.1f} km; straight = bend < {limit:.1f} km "
          f"(sagitta < ~{3 * limit:.0f} km over the window) and span >= 70%")
    print("time   windows   straight %   bend p10   bend p50 km")
    shares = []
    for time_my, rms, span in straight_series:
        line = span >= 0.7 * window * cell_km
        hit = line & (rms < limit)
        shares.append(hit.mean() if rms.size else 0.0)
        if int(round(time_my)) % 50 == 0 and rms.size:
            print(f"{time_my:5.0f} {rms.size:9d} {100 * hit.mean():12.1f} {np.quantile(rms, 0.1):10.1f} {np.median(rms):10.1f}")
    print(f"mean straight share: {100 * np.mean(shares):.1f}%")

    counts = read_counts(os.path.join(args.run_dir, "plates.csv"))
    steps = sorted(counts)
    n = header["point_count"]
    print("\nrift births (>= 1% of the sphere), measured at the first dump after the birth:")
    print("  time  child share cap coarse hull elong pcs slv | parent share cap coarse hull elong pcs slv")
    prev = counts[steps[0]]
    births = []
    for step in steps[1:]:
        now = counts[step]
        for plate, (cells, time_my) in now.items():
            if cells >= 0.01 * n and prev.get(plate, (0, 0))[0] == 0:
                losses = {p: prev[p][0] - now.get(p, (0, 0))[0] for p in prev if p != plate}
                parent = max(losses, key=losses.get)
                births.append((time_my, plate, parent))
        prev = now

    child_flags = defaultdict(int)
    for time_my, child, parent in births:
        after = [s for s in series if s[0] >= time_my - 1e-3]
        if not after:
            continue
        dump_time, plates = after[0]
        c = plates.get(child)
        p = plates.get(parent)
        def cols(m):
            if m is None:
                return "   (not visible)          "
            return (f"{100 * m['share']:5.1f}% {m['cap_ratio']:4.2f} {m['coarse']:6.2f} {m['hull_fill']:4.2f} "
                    f"{m['elong']:5.1f} {m['pieces']:3d} {m['cont_slivers']:3d}")
        print(f"{time_my:6.1f}  {child:2d} {cols(c)} | {parent:2d} {cols(p)}   (dump {dump_time:.0f})")
        for m in (c, p):
            if m is None:
                continue
            for name, hit in flagged(m).items():
                child_flags[name] += int(hit)
            child_flags["cont_sliver"] += int(m["cont_slivers"] > 0)
    print(f"rift halves flagged ({2 * len(births)} halves): " + ", ".join(f"{k} {v}" for k, v in child_flags.items()))


if __name__ == "__main__":
    main()
