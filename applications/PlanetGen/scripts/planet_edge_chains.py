"""E1 offline boundary-chain extractor, tracker, and stability diagnostic for PlanetGen .pghp dumps.

Tests whether plate-boundary chains extracted from the HEALPix grid are stable enough frame-to-frame
to carry persistent identity and state (Kind, Polarity, hysteresis timer, SlabLengthKm) before E2 GPU work.

Usage:
  python planet_edge_chains.py RUN_DIR [--min-chain-cells=4] [--class-km-my=5.0]
                                       [--hysteresis-my=10.0] [--overlay-out=DIR]
                                       [--overlay-times=50,100,150,200]
"""

from __future__ import annotations

import argparse
import csv
import glob
import json
import math
import os
import re
import sys
from collections import defaultdict
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from PIL import Image, ImageDraw
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

from planet_healpix_analysis import get_healpix_geometry, load_pghp

RADIUS_KM = 6370.0
NO_PLATE = 255

KIND_SLOW = 0
KIND_RIDGE = 1
KIND_TRENCH = 2
KIND_TRANSFORM = 3
KIND_NAMES = ("Slow", "Ridge", "Trench", "Transform")
TRANSFORM_DEADBAND_SIN = 0.34202  # sin(20 deg), matching Boundaries/Classify.slang
KIND_COLORS = (
    (160, 160, 170),  # Slow: gray
    (0, 235, 255),    # Ridge: cyan
    (255, 65, 55),    # Trench: red
    (255, 215, 45),   # Transform: yellow
)


def read_plates_csv(path: str) -> dict[int, dict[int, dict[str, float]]]:
    out: dict[int, dict[int, dict[str, float]]] = defaultdict(dict)
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            step = int(row["step"])
            plate = int(row["plate"])
            out[step][plate] = {key: float(value) for key, value in row.items()}
    return out


def nearest_step_plates(plates: dict[int, dict[int, dict[str, float]]], time_my: float) -> dict[int, dict[str, float]]:
    best_step = min(plates, key=lambda s: abs(next(iter(plates[s].values()))["time_my"] - time_my))
    return {plate: row for plate, row in plates[best_step].items() if row["cells"] > 0}


def build_omegas(plates_at_step: dict[int, dict[str, float]]) -> np.ndarray:
    omegas = np.zeros((256, 3), dtype=np.float64)
    for plate, row in plates_at_step.items():
        rate = row["speed_km_my"] / RADIUS_KM
        omegas[plate] = np.array([row["pole_x"], row["pole_y"], row["pole_z"]], dtype=np.float64) * rate
    return omegas


def build_unit_vectors(order: int) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    z, phi, neighbors = get_healpix_geometry(order)
    sin_theta = np.sqrt(np.maximum(1.0 - z * z, 0.0))
    pos = np.stack([sin_theta * np.cos(phi), sin_theta * np.sin(phi), z], axis=1)
    return pos, z, phi, neighbors


def build_8neighbors_for_subset(
    cells: np.ndarray,
    neighbors4: np.ndarray,
    pos: np.ndarray,
    diag_cos_min: float,
) -> tuple[np.ndarray, np.ndarray]:
    """Return undirected 8-neighbor index pairs (i, j) within `cells` (0 <= i < j < len(cells))."""
    m = cells.size
    if m <= 1:
        return np.empty(0, dtype=np.int32), np.empty(0, dtype=np.int32)

    n_total = neighbors4.shape[0]
    local_id = np.full(n_total, -1, dtype=np.int32)
    local_id[cells] = np.arange(m, dtype=np.int32)

    # 1-hop cardinal neighbors
    n1 = neighbors4[cells]  # (m, 4)
    src1 = np.repeat(np.arange(m, dtype=np.int32), 4)
    dst1_global = n1.ravel()
    valid1 = dst1_global >= 0
    dst1 = np.full(dst1_global.size, -1, dtype=np.int32)
    dst1[valid1] = local_id[dst1_global[valid1]]
    keep1 = (dst1 >= 0) & (src1 < dst1)
    rows1 = src1[keep1]
    cols1 = dst1[keep1]

    # 2-hop neighbors filtered by chord distance <= 1.70 * cell_km (exact diagonal neighbors)
    valid_n1 = n1 >= 0
    safe_n1 = np.where(valid_n1, n1, 0)
    n2 = neighbors4[safe_n1]  # (m, 4, 4)
    n2 = np.where(valid_n1[:, :, None], n2, -1)
    src2 = np.repeat(np.arange(m, dtype=np.int32), 16)
    dst2_global = n2.ravel()
    valid2 = dst2_global >= 0
    dst2 = np.full(dst2_global.size, -1, dtype=np.int32)
    dst2[valid2] = local_id[dst2_global[valid2]]
    cand2 = (dst2 >= 0) & (src2 < dst2)
    r2 = src2[cand2]
    c2 = dst2[cand2]
    if r2.size > 0:
        dots = (pos[cells[r2]] * pos[cells[c2]]).sum(axis=1)
        keep2 = dots >= diag_cos_min
        r2 = r2[keep2]
        c2 = c2[keep2]

    rows = np.concatenate([rows1, r2])
    cols = np.concatenate([cols1, c2])
    return rows, cols


def build_4neighbors_for_subset(cells: np.ndarray, neighbors4: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    m = cells.size
    if m <= 1:
        return np.empty(0, dtype=np.int32), np.empty(0, dtype=np.int32)
    local_id = np.full(neighbors4.shape[0], -1, dtype=np.int32)
    local_id[cells] = np.arange(m, dtype=np.int32)
    n1 = neighbors4[cells]
    src1 = np.repeat(np.arange(m, dtype=np.int32), 4)
    dst1_global = n1.ravel()
    valid1 = dst1_global >= 0
    dst1 = np.full(dst1_global.size, -1, dtype=np.int32)
    dst1[valid1] = local_id[dst1_global[valid1]]
    keep1 = (dst1 >= 0) & (src1 < dst1)
    return src1[keep1], dst1[keep1]


def classify_velocity(closing: float, rel_speed: float, thresh_km_my: float) -> int:
    if rel_speed <= thresh_km_my:
        return KIND_SLOW
    if abs(closing) < TRANSFORM_DEADBAND_SIN * rel_speed:
        return KIND_TRANSFORM
    if closing > 0.0:
        return KIND_TRENCH
    return KIND_RIDGE


@dataclass
class ExtractedChain:
    pair: tuple[int, int]
    root_pixel: int
    cells: np.ndarray
    edge_count: int
    length_km: float
    mean_closing: float
    mean_tangent: float
    std_closing: float
    frac_conv: float
    frac_div: float
    frac_trans: float
    frac_slow: float
    inst_kind: int
    cell_agreement: float
    is_hinge_mixed: bool
    # Assigned during tracking:
    track_id: int = -1
    hyst_kind: int = KIND_SLOW
    age_my: float = 0.0


@dataclass
class TrackState:
    track_id: int
    pair: tuple[int, int]
    born_my: float
    last_seen_my: float
    last_cells: np.ndarray
    hyst_kind: int
    pending_kind: int
    pending_since_my: float
    last_sign: int  # +1 closing (>3), -1 opening (<-3), 0 neutral
    reversals: int = 0
    hyst_changes: int = 0
    max_cells: int = 0
    seen_dumps: int = 0
    split_children: int = 0


def extract_chains_for_dump(
    owner: np.ndarray,
    pos: np.ndarray,
    neighbors4: np.ndarray,
    omegas: np.ndarray,
    cell_km: float,
    class_thresh: float,
    min_chain_cells: int,
) -> dict:
    """Extract boundary chains (8-conn multi-pair), plus 4-conn and single-pair-per-cell ablations."""
    n = owner.shape[0]
    cell_angle = cell_km / RADIUS_KM
    diag_cos_min = math.cos(1.70 * cell_angle)

    # Directed 4-neighbor boundary edges (u -> v where owner[u] != owner[v])
    u_list = []
    v_list = []
    for d in range(4):
        other = neighbors4[:, d]
        valid = other >= 0
        cells = np.flatnonzero(valid)
        other = other[valid]
        a = owner[cells]
        b = owner[other]
        diff = (a != b) & (a != NO_PLATE) & (b != NO_PLATE)
        u_list.append(cells[diff])
        v_list.append(other[diff])

    u_all = np.concatenate(u_list)
    v_all = np.concatenate(v_list)
    a_all = owner[u_all].astype(np.int32)
    b_all = owner[v_all].astype(np.int32)

    # Junction detection: cells whose self + 4-neighbors have >= 3 distinct valid plates
    # Vectorized over boundary cells only
    boundary_cells_unique = np.unique(u_all)
    nb_plates = np.full((boundary_cells_unique.size, 5), NO_PLATE, dtype=np.int32)
    nb_plates[:, 0] = owner[boundary_cells_unique]
    nb4 = neighbors4[boundary_cells_unique]
    for d in range(4):
        valid = nb4[:, d] >= 0
        nb_plates[valid, d + 1] = owner[nb4[valid, d]]
    nb_sorted = np.sort(nb_plates, axis=1)
    distinct = np.ones(boundary_cells_unique.size, dtype=np.int32)
    for k in range(1, 5):
        distinct += (nb_sorted[:, k] != nb_sorted[:, k - 1]) & (nb_sorted[:, k] != NO_PLATE)
    junction_cells = boundary_cells_unique[distinct >= 3]

    # Keep canonical orientation: only edges where owner[u] < owner[v] (one per undirected grid edge)
    canon = a_all < b_all
    u_ed = u_all[canon]
    v_ed = v_all[canon]
    p_lo = a_all[canon]
    p_hi = b_all[canon]
    pair_key = (p_lo << 8) | p_hi

    # Raw 4-neighbor normals (from p_lo toward p_hi), then 2-hop smooth along same pair to remove Manhattan staircase
    pu = pos[u_ed]
    raw_normal = pos[v_ed] - pu
    raw_normal -= (raw_normal * pu).sum(axis=1, keepdims=True) * pu
    raw_normal /= np.maximum(np.linalg.norm(raw_normal, axis=1, keepdims=True), 1e-12)

    # Accumulate smoothed normal per (pair, cell) over 4-neighbors of u_ed & v_ed
    # Simple fast smoothing: average raw_normal of edges sharing u_ed or v_ed, then 1 hop on neighbors4
    sum_n = np.zeros((n, 3), dtype=np.float64)
    np.add.at(sum_n, u_ed, raw_normal)
    np.add.at(sum_n, v_ed, raw_normal)
    # 1-hop box filter over 4-neighbors of boundary cells
    smooth_u = sum_n[u_ed].copy()
    nb_u = neighbors4[u_ed]
    for d in range(4):
        valid = nb_u[:, d] >= 0
        # Only mix neighbors that belong to the same pair (owner is p_lo or p_hi)
        nb_c = np.where(valid, nb_u[:, d], 0)
        nb_own = owner[nb_c]
        same_pair = valid & ((nb_own == p_lo) | (nb_own == p_hi))
        smooth_u[same_pair] += sum_n[nb_c[same_pair]]
    smooth_u -= (smooth_u * pu).sum(axis=1, keepdims=True) * pu
    norm_len = np.linalg.norm(smooth_u, axis=1, keepdims=True)
    normal = np.where(norm_len > 1e-9, smooth_u / np.maximum(norm_len, 1e-12), raw_normal)

    v_lo = np.cross(omegas[p_lo], pu) * RADIUS_KM
    v_hi = np.cross(omegas[p_hi], pu) * RADIUS_KM
    rel = v_lo - v_hi
    rel_speed = np.linalg.norm(rel, axis=1)
    closing = (rel * normal).sum(axis=1)
    tangent = np.linalg.norm(rel - closing[:, None] * normal, axis=1)

    is_slow = rel_speed <= class_thresh
    is_trans = (~is_slow) & (np.abs(closing) < TRANSFORM_DEADBAND_SIN * rel_speed)
    is_conv = (~is_slow) & (~is_trans) & (closing > 0.0)
    is_div = (~is_slow) & (~is_trans) & (closing < 0.0)

    edge_kind = np.full(u_ed.size, KIND_SLOW, dtype=np.int8)
    edge_kind[is_conv] = KIND_TRENCH
    edge_kind[is_div] = KIND_RIDGE
    edge_kind[is_trans] = KIND_TRANSFORM

    # Single-pair-per-cell ablation (assign each boundary cell u_all to its smallest pair_key)
    all_lo = np.minimum(a_all, b_all)
    all_hi = np.maximum(a_all, b_all)
    all_pkey = (all_lo << 8) | all_hi
    single_pair_for_cell = np.full(n, 0x7FFFFFFF, dtype=np.int32)
    np.minimum.at(single_pair_for_cell, u_all, all_pkey)

    # Group undirected edges by pair_key
    order_pk = np.argsort(pair_key, kind="stable")
    pk_sorted = pair_key[order_pk]
    starts = np.flatnonzero(np.r_[True, pk_sorted[1:] != pk_sorted[:-1]])
    ends = np.r_[starts[1:], pk_sorted.size]

    chains: list[ExtractedChain] = []
    chains_4conn_count = 0
    chains_8conn_all_count = 0
    chains_single_pair_count = 0

    for s, e in zip(starts, ends):
        idx = order_pk[s:e]
        pk = int(pk_sorted[s])
        pair = (pk >> 8, pk & 0xFF)
        eu = u_ed[idx]
        ev = v_ed[idx]
        pair_cells = np.unique(np.concatenate([eu, ev]))

        # 8-connected CCL on pair_cells
        r8, c8 = build_8neighbors_for_subset(pair_cells, neighbors4, pos, diag_cos_min)
        g8 = coo_matrix((np.ones(r8.size, dtype=np.int8), (r8, c8)), shape=(pair_cells.size, pair_cells.size))
        n_comp8, labels8 = connected_components(g8, directed=False)
        chains_8conn_all_count += int(n_comp8)

        # 4-connected ablation
        r4, c4 = build_4neighbors_for_subset(pair_cells, neighbors4)
        g4 = coo_matrix((np.ones(r4.size, dtype=np.int8), (r4, c4)), shape=(pair_cells.size, pair_cells.size))
        n_comp4, _ = connected_components(g4, directed=False)
        chains_4conn_count += int(n_comp4)

        # Single-pair-per-cell ablation (8-conn on cells whose single assigned pair == pk)
        sp_cells = pair_cells[single_pair_for_cell[pair_cells] == pk]
        if sp_cells.size > 0:
            rsp, csp = build_8neighbors_for_subset(sp_cells, neighbors4, pos, diag_cos_min)
            gsp = coo_matrix((np.ones(rsp.size, dtype=np.int8), (rsp, csp)), shape=(sp_cells.size, sp_cells.size))
            n_sp, _ = connected_components(gsp, directed=False)
            chains_single_pair_count += int(n_sp)

        # Map each edge in idx to its 8-conn component via eu (both eu and ev are in pair_cells and 4-adjacent!)
        local_pos = np.searchsorted(pair_cells, eu)
        edge_comp = labels8[local_pos]

        for cid in range(n_comp8):
            comp_cells = pair_cells[labels8 == cid]
            if comp_cells.size < min_chain_cells:
                continue
            em = edge_comp == cid
            ec = int(np.count_nonzero(em))
            if ec == 0:
                continue
            cl_vals = closing[idx[em]]
            tg_vals = tangent[idx[em]]
            rs_vals = rel_speed[idx[em]]
            kd_vals = edge_kind[idx[em]]

            mean_cl = float(cl_vals.mean())
            mean_tg = float(tg_vals.mean())
            mean_rs = float(rs_vals.mean())
            std_cl = float(cl_vals.std())
            f_conv = float(np.mean(kd_vals == KIND_TRENCH))
            f_div = float(np.mean(kd_vals == KIND_RIDGE))
            f_trans = float(np.mean(kd_vals == KIND_TRANSFORM))
            f_slow = float(np.mean(kd_vals == KIND_SLOW))
            inst_k = classify_velocity(mean_cl, mean_rs, class_thresh)
            agree = float(np.mean(kd_vals == inst_k))
            hinge_mixed = (f_conv >= 0.20) and (f_div >= 0.20)

            chains.append(
                ExtractedChain(
                    pair=pair,
                    root_pixel=int(comp_cells.min()),
                    cells=comp_cells,
                    edge_count=ec,
                    length_km=0.5 * comp_cells.size * cell_km,
                    mean_closing=mean_cl,
                    mean_tangent=mean_tg,
                    std_closing=std_cl,
                    frac_conv=f_conv,
                    frac_div=f_div,
                    frac_trans=f_trans,
                    frac_slow=f_slow,
                    inst_kind=inst_k,
                    cell_agreement=agree,
                    is_hinge_mixed=hinge_mixed,
                )
            )

    # Sort deterministically by (pair, root_pixel)
    chains.sort(key=lambda c: (c.pair, c.root_pixel))

    return {
        "chains": chains,
        "junction_cells": junction_cells,
        "total_boundary_cells": int(boundary_cells_unique.size),
        "total_boundary_edges": int(u_ed.size),
        "n_comp_8conn_all": chains_8conn_all_count,
        "n_comp_4conn_all": chains_4conn_count,
        "n_comp_single_pair_8conn": chains_single_pair_count,
    }


def dilate_cells(cells: np.ndarray, neighbors4: np.ndarray, hops: int) -> np.ndarray:
    frontier = cells
    visited = set(cells.tolist())
    for _ in range(hops):
        nb = neighbors4[frontier].ravel()
        nb = nb[nb >= 0]
        if nb.size == 0:
            break
        nb = np.unique(nb)
        new_nodes = [int(x) for x in nb if int(x) not in visited]
        if not new_nodes:
            break
        visited.update(new_nodes)
        frontier = np.array(new_nodes, dtype=np.int32)
    return np.fromiter(visited, dtype=np.int32, count=len(visited))


def render_overlay_png(
    out_path: str,
    owner: np.ndarray,
    z: np.ndarray,
    phi: np.ndarray,
    chains: list[ExtractedChain],
    junctions: np.ndarray,
    time_my: float,
    width: int = 1600,
    height: int = 800,
) -> None:
    """Render a 2-panel equirectangular PNG: top = chain hysteresis kind, bottom = persistent track ID."""
    # Map every HEALPix cell to pixel (x, y)
    lat = np.arcsin(np.clip(z, -1.0, 1.0))  # [-pi/2, pi/2]
    lon = np.where(phi > math.pi, phi - 2.0 * math.pi, phi)  # [-pi, pi]
    px = np.clip(((lon + math.pi) / (2.0 * math.pi) * width).astype(np.int32), 0, width - 1)
    py = np.clip(((0.5 * math.pi - lat) / math.pi * height).astype(np.int32), 0, height - 1)

    # Muted plate background
    rng = np.random.default_rng(12345)
    plate_palette = rng.integers(32, 92, size=(256, 3), dtype=np.uint8)
    plate_palette[NO_PLATE] = (18, 18, 22)

    bg = np.full((height, width, 3), 18, dtype=np.uint8)
    bg[py, px] = plate_palette[owner]

    panel_kind = bg.copy()
    panel_id = bg.copy()

    # Deterministic bright palette for track IDs
    def id_color(tid: int) -> tuple[int, int, int]:
        h = (tid * 2654435761) & 0xFFFFFFFF
        r = 80 + (h & 0x7F) * 175 // 127
        g = 80 + ((h >> 8) & 0x7F) * 175 // 127
        b = 80 + ((h >> 16) & 0x7F) * 175 // 127
        return (int(r), int(g), int(b))

    def stamp_points(img: np.ndarray, cells: np.ndarray, color: tuple[int, int, int], radius: int = 1) -> None:
        xs = px[cells]
        ys = py[cells]
        for dy in range(-radius, radius + 1):
            yy = np.clip(ys + dy, 0, height - 1)
            for dx in range(-radius, radius + 1):
                xx = (xs + dx) % width
                img[yy, xx] = color

    for ch in chains:
        stamp_points(panel_kind, ch.cells, KIND_COLORS[ch.hyst_kind], radius=1)
        stamp_points(panel_id, ch.cells, id_color(ch.track_id), radius=1)

    if junctions.size > 0:
        stamp_points(panel_kind, junctions, (255, 255, 255), radius=2)
        stamp_points(panel_id, junctions, (255, 255, 255), radius=2)

    combined = np.vstack([panel_kind, panel_id])
    im = Image.fromarray(combined, mode="RGB")
    draw = ImageDraw.Draw(im)
    draw.rectangle([8, 8, 620, 34], fill=(10, 10, 14))
    draw.text(
        (14, 14),
        f"t={time_my:.0f} My | TOP: Chain Kind (Cyan=Ridge Red=Trench Yel=Trans Gray=Slow) | White=Junctions",
        fill=(240, 240, 240),
    )
    draw.rectangle([8, height + 8, 520, height + 34], fill=(10, 10, 14))
    draw.text(
        (14, height + 14),
        f"t={time_my:.0f} My | BOTTOM: Persistent Chain Track ID (color = ID, {len(chains)} chains)",
        fill=(240, 240, 240),
    )
    im.save(out_path)


def run_e1(args: argparse.Namespace) -> int:
    run_dir = args.run_dir
    plates_path = os.path.join(run_dir, "plates.csv")
    if not os.path.isfile(plates_path):
        print(f"ERROR: missing {plates_path}", file=sys.stderr)
        return 1

    dump_paths = sorted(glob.glob(os.path.join(run_dir, "state_*.pghp")))
    if not dump_paths:
        print(f"ERROR: no state_*.pghp dumps in {run_dir}", file=sys.stderr)
        return 1

    plates = read_plates_csv(plates_path)
    first_hdr, _ = load_pghp(dump_paths[0])
    order = first_hdr["order"]
    n_points = first_hdr["point_count"]
    cell_km = math.sqrt(4.0 * math.pi / n_points) * RADIUS_KM
    pos, z, phi, neighbors4 = build_unit_vectors(order)

    overlay_times = set()
    if args.overlay_out and args.overlay_times:
        os.makedirs(args.overlay_out, exist_ok=True)
        for tok in args.overlay_times.split(","):
            tok = tok.strip()
            if tok:
                overlay_times.add(int(tok))

    next_track_id = 1
    active_tracks: dict[int, TrackState] = {}
    all_tracks: dict[int, TrackState] = {}

    # Aggregate stats across all dumps
    total_dumps = 0
    prev_time_my: float | None = None
    dump_chain_counts = []
    dump_covered_frac = []
    dump_8conn_all = []
    dump_4conn_all = []
    dump_sp_8conn = []
    dump_junction_counts = []
    dump_cell_agree = []
    dump_hinge_frac = []
    dump_hinge_edge_share = []
    dump_age_ge20_share = []
    dump_age_ge50_share = []
    dump_age_ge100_share = []

    total_births = 0
    total_deaths = 0
    total_splits = 0
    total_merges = 0
    total_matched = 0

    # Pair-level reversals (comparable to D3 pair_flips)
    pair_last_sign: dict[tuple[int, int], int] = {}
    pair_reversals = 0
    pairs_seen: set[tuple[int, int]] = set()

    for path in dump_paths:
        hdr, cells_data = load_pghp(path)
        time_my = float(hdr["time_my"])
        owner = cells_data["owner_plate"]
        at_step = nearest_step_plates(plates, time_my)
        omegas = build_omegas(at_step)

        res = extract_chains_for_dump(
            owner=owner,
            pos=pos,
            neighbors4=neighbors4,
            omegas=omegas,
            cell_km=cell_km,
            class_thresh=args.class_km_my,
            min_chain_cells=args.min_chain_cells,
        )
        chains: list[ExtractedChain] = res["chains"]
        dt_my = (time_my - prev_time_my) if prev_time_my is not None else 0.0
        dilate_hops = (
            args.dilate_hops
            if args.dilate_hops > 0
            else max(2, int(math.ceil(max(dt_my, 1.0) * 65.0 / cell_km)))
        )

        # Group previous active tracks by plate pair
        prev_by_pair: dict[tuple[int, int], list[TrackState]] = defaultdict(list)
        for tr in active_tracks.values():
            prev_by_pair[tr.pair].append(tr)

        # Match current chains against previous tracks of the same pair
        # Map prev_track_id -> list of (chain_idx, overlap_cells)
        claims: dict[int, list[tuple[int, int]]] = defaultdict(list)
        chain_overlaps_multi = 0

        # Pre-dilate previous tracks only for pairs present in current dump
        cur_pairs = {ch.pair for ch in chains}
        dilated_prev: dict[int, np.ndarray] = {}
        for pair in cur_pairs:
            for tr in prev_by_pair.get(pair, ()):
                dilated_prev[tr.track_id] = dilate_cells(tr.last_cells, neighbors4, dilate_hops)

        for ci, ch in enumerate(chains):
            prev_list = prev_by_pair.get(ch.pair, ())
            if not prev_list:
                continue
            best_tid = -1
            best_ov = 0
            overlapped_prev = 0
            cur_set = ch.cells
            for tr in prev_list:
                dil = dilated_prev[tr.track_id]
                ov = int(np.intersect1d(cur_set, dil, assume_unique=True).size)
                if ov > 0:
                    overlapped_prev += 1
                    if ov > best_ov or (ov == best_ov and tr.track_id < best_tid):
                        best_ov = ov
                        best_tid = tr.track_id
            if overlapped_prev >= 2:
                chain_overlaps_multi += 1
            if best_tid >= 0:
                claims[best_tid].append((ci, best_ov))

        new_active: dict[int, TrackState] = {}
        assigned = [False] * len(chains)
        splits_here = 0
        births_here = 0
        matched_here = 0

        # Resolve claims (largest child keeps parent ID; tie-break by root_pixel)
        for prev_tid, claimants in sorted(claims.items()):
            parent = active_tracks[prev_tid]
            claimants.sort(key=lambda item: (-chains[item[0]].cells.size, chains[item[0]].root_pixel))
            if len(claimants) > 1:
                splits_here += len(claimants) - 1
                parent.split_children += len(claimants) - 1

            for rank, (ci, _ov) in enumerate(claimants):
                ch = chains[ci]
                assigned[ci] = True
                if rank == 0:
                    # Inherit parent track
                    tr = parent
                    matched_here += 1
                else:
                    # Split child: new ID inheriting parent's hysteresis kind
                    tid = next_track_id
                    next_track_id += 1
                    tr = TrackState(
                        track_id=tid,
                        pair=ch.pair,
                        born_my=time_my,
                        last_seen_my=time_my,
                        last_cells=ch.cells,
                        hyst_kind=parent.hyst_kind,
                        pending_kind=parent.hyst_kind,
                        pending_since_my=time_my,
                        last_sign=parent.last_sign,
                    )
                    all_tracks[tid] = tr
                    births_here += 1

                # Update hysteresis kind (never Ridge -> Trench directly if locking enabled)
                if ch.inst_kind != tr.hyst_kind:
                    if ch.inst_kind != tr.pending_kind:
                        tr.pending_kind = ch.inst_kind
                        tr.pending_since_my = time_my
                    elif (time_my - tr.pending_since_my) >= args.hysteresis_my:
                        tr.hyst_kind = ch.inst_kind
                        tr.hyst_changes += 1
                else:
                    tr.pending_kind = tr.hyst_kind
                    tr.pending_since_my = time_my

                # Sign reversal check (|mean_closing| > 3 km/My)
                cur_sign = 1 if ch.mean_closing > 3.0 else (-1 if ch.mean_closing < -3.0 else 0)
                if cur_sign != 0:
                    if tr.last_sign != 0 and cur_sign != tr.last_sign:
                        tr.reversals += 1
                    tr.last_sign = cur_sign

                tr.last_seen_my = time_my
                tr.last_cells = ch.cells
                tr.max_cells = max(tr.max_cells, int(ch.cells.size))
                tr.seen_dumps += 1
                new_active[tr.track_id] = tr

                ch.track_id = tr.track_id
                ch.hyst_kind = tr.hyst_kind
                ch.age_my = time_my - tr.born_my

        # Unmatched chains -> brand-new tracks
        for ci, ch in enumerate(chains):
            if assigned[ci]:
                continue
            tid = next_track_id
            next_track_id += 1
            cur_sign = 1 if ch.mean_closing > 3.0 else (-1 if ch.mean_closing < -3.0 else 0)
            tr = TrackState(
                track_id=tid,
                pair=ch.pair,
                born_my=time_my,
                last_seen_my=time_my,
                last_cells=ch.cells,
                hyst_kind=ch.inst_kind,
                pending_kind=ch.inst_kind,
                pending_since_my=time_my,
                last_sign=cur_sign,
                max_cells=int(ch.cells.size),
                seen_dumps=1,
            )
            all_tracks[tid] = tr
            new_active[tid] = tr
            ch.track_id = tid
            ch.hyst_kind = ch.inst_kind
            ch.age_my = 0.0
            births_here += 1

        deaths_here = sum(1 for tid in active_tracks if tid not in new_active)
        if prev_time_my is not None:
            total_births += births_here
            total_deaths += deaths_here
            total_splits += splits_here
            total_merges += chain_overlaps_multi
            total_matched += matched_here

        active_tracks = new_active
        prev_time_my = time_my
        total_dumps += 1

        # Pair-level mean normal speed reversals (comparable to D3 pair_flips)
        pair_cl_sum: dict[tuple[int, int], float] = defaultdict(float)
        pair_ec_sum: dict[tuple[int, int], int] = defaultdict(int)
        for ch in chains:
            pair_cl_sum[ch.pair] += ch.mean_closing * ch.edge_count
            pair_ec_sum[ch.pair] += ch.edge_count
        for pair, ec in pair_ec_sum.items():
            pairs_seen.add(pair)
            mean_p_cl = pair_cl_sum[pair] / max(ec, 1)
            ps = 1 if mean_p_cl > 3.0 else (-1 if mean_p_cl < -3.0 else 0)
            if ps != 0:
                if pair in pair_last_sign and pair_last_sign[pair] != ps:
                    pair_reversals += 1
                pair_last_sign[pair] = ps

        # Per-dump summary stats
        covered_cells = len({int(x) for ch in chains for x in ch.cells})
        tot_edges = sum(ch.edge_count for ch in chains)
        dump_chain_counts.append(len(chains))
        dump_covered_frac.append(covered_cells / max(res["total_boundary_cells"], 1))
        dump_8conn_all.append(res["n_comp_8conn_all"])
        dump_4conn_all.append(res["n_comp_4conn_all"])
        dump_sp_8conn.append(res["n_comp_single_pair_8conn"])
        dump_junction_counts.append(int(res["junction_cells"].size))
        if tot_edges > 0:
            dump_cell_agree.append(sum(ch.cell_agreement * ch.edge_count for ch in chains) / tot_edges)
            dump_hinge_frac.append(sum(1 for ch in chains if ch.is_hinge_mixed) / max(len(chains), 1))
            dump_hinge_edge_share.append(sum(ch.edge_count for ch in chains if ch.is_hinge_mixed) / tot_edges)
            if time_my >= 20.0:
                dump_age_ge20_share.append(sum(ch.edge_count for ch in chains if ch.age_my >= 20.0) / tot_edges)
            if time_my >= 50.0:
                dump_age_ge50_share.append(sum(ch.edge_count for ch in chains if ch.age_my >= 50.0) / tot_edges)
            if time_my >= 100.0:
                dump_age_ge100_share.append(sum(ch.edge_count for ch in chains if ch.age_my >= 100.0) / tot_edges)

        if int(round(time_my)) in overlay_times and args.overlay_out:
            out_png = os.path.join(args.overlay_out, f"chains_t{int(round(time_my)):04d}.png")
            render_overlay_png(out_png, owner, z, phi, chains, res["junction_cells"], time_my)

    # Lifespan stats across all tracks (filtering to tracks that reached >= 16 cells, i.e., real chains)
    all_lifespans = np.array([tr.last_seen_my - tr.born_my for tr in all_tracks.values()], dtype=np.float64)
    big_tracks = [tr for tr in all_tracks.values() if tr.max_cells >= 16]
    big_lifespans = np.array([tr.last_seen_my - tr.born_my for tr in big_tracks], dtype=np.float64)
    chain_reversals_total = sum(tr.reversals for tr in all_tracks.values())
    hyst_changes_total = sum(tr.hyst_changes for tr in all_tracks.values())

    def pct(arr: np.ndarray, q: float) -> float:
        return float(np.percentile(arr, q)) if arr.size else 0.0

    print(f"=== E1 Edge Chain Stability Report: {run_dir} ===")
    print(f"Order: {order} ({n_points} cells, {cell_km:.1f} km/cell) | Dumps: {total_dumps} (dt={dt_my:.1f} My)")
    print(f"Params: min_chain_cells={args.min_chain_cells}, class_thresh={args.class_km_my} km/My, hysteresis={args.hysteresis_my} My")
    print("")
    print("[1] Extraction & Connectivity Ablation (per dump median / max):")
    print(f"  Active chains (>= {args.min_chain_cells} cells): {np.median(dump_chain_counts):.1f} / {max(dump_chain_counts)} "
          f"(covers {100.0 * np.median(dump_covered_frac):.1f}% of boundary cells)")
    print(f"  Junction cells (>= 3 plates):     {np.median(dump_junction_counts):.1f} / {max(dump_junction_counts)}")
    print(f"  8-conn multi-pair components:     {np.median(dump_8conn_all):.1f} (baseline)")
    print(f"  4-conn multi-pair components:     {np.median(dump_4conn_all):.1f} "
          f"({np.median(dump_4conn_all) / max(np.median(dump_8conn_all), 1.0):.2f}x fragmentation vs 8-conn)")
    print(f"  8-conn single-pair-per-cell:      {np.median(dump_sp_8conn):.1f} "
          f"({np.median(dump_sp_8conn) - np.median(dump_8conn_all):+.1f} extra fragments from junction drops)")
    print("")
    print("[2] Persistent ID Survival & Churn:")
    print(f"  Total tracks created: {len(all_tracks)} (substantial >=16 cells: {len(big_tracks)})")
    print(f"  Step transitions: matched={total_matched}, births={total_births}, deaths={total_deaths}, "
          f"splits={total_splits}, merges={total_merges}")
    print(f"  All-track lifespan (My):         p50={pct(all_lifespans, 50):.1f}, p75={pct(all_lifespans, 75):.1f}, "
          f"p90={pct(all_lifespans, 90):.1f}, max={all_lifespans.max() if all_lifespans.size else 0:.1f}")
    print(f"  Substantial (>=16c) lifespan:    p50={pct(big_lifespans, 50):.1f}, p75={pct(big_lifespans, 75):.1f}, "
          f"p90={pct(big_lifespans, 90):.1f}, max={big_lifespans.max() if big_lifespans.size else 0:.1f}")
    if dump_age_ge20_share:
        print(f"  Boundary length on ID >= 20 My:  {100.0 * np.median(dump_age_ge20_share):.1f}% (median after t>=20)")
    if dump_age_ge50_share:
        print(f"  Boundary length on ID >= 50 My:  {100.0 * np.median(dump_age_ge50_share):.1f}% (median after t>=50)")
    if dump_age_ge100_share:
        print(f"  Boundary length on ID >= 100 My: {100.0 * np.median(dump_age_ge100_share):.1f}% (median after t>=100)")
    print("")
    print("[3] Classification Coherence, Reversals & Hinge Flips:")
    print(f"  Per-edge agreement with chain inst_kind: {100.0 * np.median(dump_cell_agree):.1f}% (median)")
    print(f"  Hinge-mixed chains (>=20% conv AND >=20% div): {100.0 * np.median(dump_hinge_frac):.1f}% of chains "
          f"({100.0 * np.median(dump_hinge_edge_share):.1f}% of boundary length)")
    print(f"  Chain open<->close reversals:    {chain_reversals_total} across {len(all_tracks)} tracks "
          f"(hysteresis kind changes: {hyst_changes_total})")
    print(f"  Pair open<->close reversals:     {pair_reversals} across {len(pairs_seen)} plate pairs (D3 pair_flips)")

    if args.overlay_out:
        summary = {
            "run_dir": run_dir,
            "order": order,
            "dumps": total_dumps,
            "dt_my": dt_my,
            "median_chains": float(np.median(dump_chain_counts)),
            "median_covered_frac": float(np.median(dump_covered_frac)),
            "median_8conn": float(np.median(dump_8conn_all)),
            "median_4conn": float(np.median(dump_4conn_all)),
            "median_single_pair_8conn": float(np.median(dump_sp_8conn)),
            "total_tracks": len(all_tracks),
            "big_tracks": len(big_tracks),
            "big_lifespan_p50_my": pct(big_lifespans, 50),
            "big_lifespan_p75_my": pct(big_lifespans, 75),
            "big_lifespan_p90_my": pct(big_lifespans, 90),
            "age_ge20_share": float(np.median(dump_age_ge20_share)) if dump_age_ge20_share else 0.0,
            "age_ge50_share": float(np.median(dump_age_ge50_share)) if dump_age_ge50_share else 0.0,
            "age_ge100_share": float(np.median(dump_age_ge100_share)) if dump_age_ge100_share else 0.0,
            "cell_agreement": float(np.median(dump_cell_agree)),
            "hinge_edge_share": float(np.median(dump_hinge_edge_share)),
            "chain_reversals": chain_reversals_total,
            "pair_reversals": pair_reversals,
            "pairs_seen": len(pairs_seen),
        }
        with open(os.path.join(args.overlay_out, "e1_summary.json"), "w") as f:
            json.dump(summary, f, indent=2)
        print(f"\nOverlays & summary written to {args.overlay_out}")

    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="E1 offline boundary-chain extractor & tracker")
    parser.add_argument("run_dir", help="Directory containing plates.csv and state_*.pghp")
    parser.add_argument("--min-chain-cells", type=int, default=4)
    parser.add_argument("--class-km-my", type=float, default=5.0)
    parser.add_argument("--hysteresis-my", type=float, default=10.0)
    parser.add_argument("--dilate-hops", type=int, default=0, help="0 = auto from dt and cell size")
    parser.add_argument("--overlay-out", type=str, default="")
    parser.add_argument("--overlay-times", type=str, default="50,100,150,200,300,400")
    return run_e1(parser.parse_args())


if __name__ == "__main__":
    raise SystemExit(main())
