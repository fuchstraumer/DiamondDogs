"""Multigrid prototype for the sphere velocity solve (Opus, 2026-12-06).

Reads the solve state that PlanetContinuumSphere writes with --dump-solve-step=N (mesh, T, edot, trait, drive, PT
velocity) and solves the same discrete operator as ContinuumSphere.slang (PrepCellsCS, PrepForceCS, PtCellGradCS,
PtEdgeTractionCS, PtUpdateCS) with a geometric multigrid V-cycle on the nested HEALPix hierarchy (children of coarse
cell J are fine cells 4J..4J+3).

usage: python mg_sphere_proto.py <fine dump dir> <coarse mesh dump dirs, fine to coarse...>
"""
import json
import os
import sys
import time
import numpy as np

SIGN_MASK = np.uint32(0x80000000)
IDX_MASK = np.uint32(0x7FFFFFFF)


# ---------- mesh ----------
def load_f32(d, name, cols):
    a = np.fromfile(os.path.join(d, name), dtype=np.float32).astype(np.float64)
    return a.reshape(-1, cols) if cols > 1 else a


def tangent_basis(n):
    s = np.where(n[:, 2] >= 0.0, 1.0, -1.0)
    a = -1.0 / (s + n[:, 2])
    b = n[:, 0] * n[:, 1] * a
    b1 = np.stack([1.0 + s * n[:, 0] ** 2 * a, s * b, -s * n[:, 0]], axis=1)
    b2 = np.stack([b, s + n[:, 1] ** 2 * a, -n[:, 1]], axis=1)
    return b1, b2


class Mesh:
    def __init__(self, d):
        self.meta = json.load(open(os.path.join(d, "meta.json")))
        cp = load_f32(d, "cell_pos.f32", 4)
        self.r = cp[:, :3] / np.linalg.norm(cp[:, :3], axis=1, keepdims=True)
        self.inv_area = cp[:, 3]
        self.N = len(cp)
        ce = np.fromfile(os.path.join(d, "cell_edges.u32"), dtype=np.uint32).reshape(-1, 4)
        self.ce = (ce & IDX_MASK).astype(np.int64)
        self.sg = np.where((ce & SIGN_MASK) != 0, -1.0, 1.0)
        self.ec = np.fromfile(os.path.join(d, "edge_cells.u32"), dtype=np.uint32).reshape(-1, 2).astype(np.int64)
        nl = load_f32(d, "edge_normal_len.f32", 4)
        md = load_f32(d, "edge_mid_dist.f32", 4)
        self.n = nl[:, :3]; self.elen = nl[:, 3]
        self.mid = md[:, :3]; self.dist = md[:, 3]
        self.t = np.cross(self.mid, self.n)
        self.b1, self.b2 = tangent_basis(self.r)
        self.nb = np.where(self.ec[self.ce, 0] == np.arange(self.N)[:, None], self.ec[self.ce, 1], self.ec[self.ce, 0])


def proj(v, r):
    return v - np.sum(v * r, axis=1, keepdims=True) * r


# ---------- coefficients (PrepCellsCS, PrepForceCS) ----------
def fine_coefficients(mesh, d):
    M = mesh.meta
    T = load_f32(d, "thickness.f32", 1); edot = load_f32(d, "edot.f32", 1); trait = load_f32(d, "trait.f32", 1)
    m = (T > M["eps_km"]).astype(np.float64)
    th = np.clip(T / M["t0_km"], 0.0, 1.0); ex = np.maximum(T - M["t0_km"], 0.0)
    a = (th + M["a_floor"]) * m
    tv = np.where(T > 1e-6, np.clip(trait / np.maximum(T, 1e-30), -1.0, 1.0), 0.0)
    ts = np.exp2(M["trait_log2_span"] * tv) if M["trait_log2_span"] > 0 else np.ones_like(T)
    ductile = np.where(T > M["rupture_km"], th, 0.0)
    if "damage_w" in M:
        dmg = load_f32(d, "damage.f32", 1)
        dv = np.where(T > 1e-6, np.maximum(dmg / np.maximum(T, 1e-30), 0.0), 0.0)
        x = np.clip((dv - M["damage_w"]) / (2.0 * M["damage_w"]), 0.0, 1.0)
        soft = M["damage_max"] ** (x * x * (3.0 - 2.0 * x))
    else:
        soft = 1.0 + edot / M["edot_y"]
    C = M["lc_km"] ** 2 * ductile * ts / (1.0 + ex / M["exw_km"]) / soft
    C = np.maximum(C, M["lmin_km"] ** 2) * m
    gpe = M["kg_over_a0"] * np.maximum(T * T - M["t0_km"] ** 2, 0.0)
    drive = load_f32(d, "drive.f32", 4)[:, :3]
    grad = np.zeros((mesh.N, 3))
    for k in range(4):
        e = mesh.ce[:, k]; nb = mesh.nb[:, k]
        jump = 0.5 * (gpe[nb] - gpe) * (0.5 * (m + m[nb]))
        grad += (mesh.elen[e] * jump)[:, None] * (mesh.n[e] * mesh.sg[:, k][:, None])
    grad *= mesh.inv_area[:, None]
    f = proj(a[:, None] * drive - grad, mesh.r) * m[:, None]
    vel_pt = load_f32(d, "vel_pt.f32", 4)[:, :3]
    return dict(m=m, a=a, C=C, f=f, T=T, vel_pt=vel_pt)


# ---------- operator: A v = a v - div(tau(v)) on land cells ----------
def harmonic(cA, cB):
    s = cA + cB
    return np.where(s > 1e-12, 2.0 * cA * cB / np.where(s > 1e-12, s, 1.0), 0.0)


def cell_grad(mesh, v, m):
    G = np.zeros((mesh.N, 4))
    for k in range(4):
        e = mesh.ce[:, k]; nb = mesh.nb[:, k]
        dv = 0.5 * (v[nb] - v) * m[nb][:, None]
        nOut = mesh.n[e] * mesh.sg[:, k][:, None]
        n1 = np.sum(nOut * mesh.b1, axis=1) * mesh.elen[e]
        n2 = np.sum(nOut * mesh.b2, axis=1) * mesh.elen[e]
        dv1 = np.sum(dv * mesh.b1, axis=1); dv2 = np.sum(dv * mesh.b2, axis=1)
        G += np.stack([dv1 * n1, dv1 * n2, dv2 * n1, dv2 * n2], axis=1)
    return G * (mesh.inv_area * m)[:, None]


def grad_along(mesh, G, cells, direction):
    b1 = mesh.b1[cells]; b2 = mesh.b2[cells]; g = G[cells]
    d1 = np.sum(direction * b1, axis=1); d2 = np.sum(direction * b2, axis=1)
    return b1 * (g[:, 0] * d1 + g[:, 1] * d2)[:, None] + b2 * (g[:, 2] * d1 + g[:, 3] * d2)[:, None]


def apply_A(mesh, v, m, a, C):
    G = cell_grad(mesh, v, m)
    A_, B_ = mesh.ec[:, 0], mesh.ec[:, 1]
    both = m[A_] * m[B_]
    ce = harmonic(C[A_], C[B_])
    dVdn = (v[B_] - v[A_]) / mesh.dist[:, None]
    dvn_dn = np.sum(dVdn * mesh.n, axis=1); dvt_dn = np.sum(dVdn * mesh.t, axis=1)
    dVdt = 0.5 * (grad_along(mesh, G, A_, mesh.t) + grad_along(mesh, G, B_, mesh.t))
    dvn_dt = np.sum(dVdt * mesh.n, axis=1); dvt_dt = np.sum(dVdt * mesh.t, axis=1)
    tNN = 2.0 * ce * (2.0 * dvn_dn + dvt_dt); tNT = ce * (dvt_dn + dvn_dt)
    tr = (mesh.elen * both)[:, None] * (tNN[:, None] * mesh.n + tNT[:, None] * mesh.t)
    div = np.zeros((mesh.N, 3))
    for k in range(4):
        div += mesh.sg[:, k][:, None] * tr[mesh.ce[:, k]]
    div = proj(div * mesh.inv_area[:, None], mesh.r)
    return proj(a[:, None] * v - div, mesh.r) * m[:, None]


def jacobi_diag(mesh, m, a, C):
    vd = np.zeros(mesh.N)
    for k in range(4):
        e = mesh.ce[:, k]; nb = mesh.nb[:, k]
        vd += m[nb] * 4.0 * harmonic(C, C[nb]) * mesh.elen[e] / mesh.dist[e]
    vd *= mesh.inv_area
    return np.maximum(a + 2.0 * vd, 1e-6)


# ---------- hierarchy ----------
class Level:
    def __init__(self, mesh, m, a, C):
        self.mesh, self.m, self.a, self.C = mesh, m, a, C
        self.D = jacobi_diag(mesh, m, a, C)


def coarsen(fine, coarse_mesh):
    """Rediscretized coarse coefficients. A coarse cell is land when any of its 4 children is land; its drag and
    viscosity are the means over its land children. The majority rule needs fewer iterations on typical states (6 and
    8 at o5 and o6 against 8 and 11), but it drops small islands and slivers from the coarse grid: their near-rigid
    motion is then left to Jacobi, which barely damps it at o8, and the o8 Earth scene at 190 My stalls (11 iterations
    in float64, a stall in float32; "any" needs 6)."""
    mc = fine.m.reshape(-1, 4)
    m = (mc.max(axis=1) > 0).astype(np.float64)
    n = np.maximum(mc.sum(axis=1), 1.0)
    a = fine.a.reshape(-1, 4).sum(axis=1) / n * m
    C = fine.C.reshape(-1, 4).sum(axis=1) / n * m
    return Level(coarse_mesh, m, a, C)


# Transfer operators. "constant": each child takes its parent's value; restriction is the mean of the 4 children.
# "bilinear": each child interpolates from the 4 nearest coarse cells (parent first) with weights 9/16, 3/16, 3/16,
# 1/16 over land coarse cells only; restriction is the transpose, normalized per coarse cell.
TRANSFER = "bilinear"


def bilinear_P(fine, coarse):
    import scipy.sparse as sp
    cm = coarse.mesh
    Nf = fine.mesh.N
    parent = np.arange(Nf) // 4
    cand = [parent[:, None], cm.nb[parent]]
    cand.append(cm.nb[cm.nb[parent]].reshape(Nf, -1))
    cand = np.concatenate(cand, axis=1)
    d = np.linalg.norm(cm.r[cand] - fine.mesh.r[:, None, :], axis=2)
    d[:, 0] = -1.0
    order = np.argsort(d, axis=1)
    picked = np.take_along_axis(cand, order, axis=1)
    rows, cols, vals = [], [], []
    for j in range(Nf):
        seen = []
        for c in picked[j]:
            if c not in seen:
                seen.append(c)
            if len(seen) == 4:
                break
        w = np.array([9.0, 3.0, 3.0, 1.0]) / 16.0 * coarse.m[seen]
        if w.sum() <= 0.0:
            continue
        w /= w.sum()
        rows += [j] * 4; cols += seen; vals += list(w)
    P = sp.csr_matrix((vals, (rows, cols)), shape=(Nf, cm.N))
    P = sp.diags(fine.m) @ P
    colsum = np.asarray(P.sum(axis=0)).ravel()
    R = sp.diags(np.where(colsum > 0, 1.0 / np.maximum(colsum, 1e-30), 0.0)) @ P.T.tocsr()
    return P.tocsr(), R.tocsr()


def restrict(fine, coarse, r):
    if TRANSFER == "bilinear":
        return proj(coarse.R @ r, coarse.mesh.r) * coarse.m[:, None]
    rc = r.reshape(-1, 4, 3).mean(axis=1)
    return proj(rc, coarse.mesh.r) * coarse.m[:, None]


def prolong(coarse, fine, e):
    if TRANSFER == "bilinear":
        return proj(coarse.P @ e, fine.mesh.r) * fine.m[:, None]
    ef = np.repeat(e, 4, axis=0)
    return proj(ef, fine.mesh.r) * fine.m[:, None]


def smooth(L, v, f, sweeps, omega):
    for _ in range(sweeps):
        r = f - apply_A(L.mesh, v, L.m, L.a, L.C)
        v = v + omega * r / L.D[:, None]
    return v


def vcycle(levels, k, v, f, nu, omega, coarse_sweeps):
    L = levels[k]
    if k == len(levels) - 1:
        return smooth(L, v, f, coarse_sweeps, omega)
    v = smooth(L, v, f, nu, omega)
    r = f - apply_A(L.mesh, v, L.m, L.a, L.C)
    rc = restrict(L, levels[k + 1], r)
    ec = vcycle(levels, k + 1, np.zeros_like(rc), rc, nu, omega, coarse_sweeps)
    v = v + prolong(levels[k + 1], L, ec)
    return smooth(L, v, f, nu, omega)


def precond(levels, r, nu, omega, coarse_sweeps):
    return vcycle(levels, 0, np.zeros_like(r), r, nu, omega, coarse_sweeps)


def dot(x, y):
    return float(np.sum(x * y))


def pcg(levels, f, x, tol, max_it, nu, omega, coarse_sweeps):
    L = levels[0]; bn = np.linalg.norm(f)
    r = f - apply_A(L.mesh, x, L.m, L.a, L.C); z = precond(levels, r, nu, omega, coarse_sweeps); p = z.copy()
    rz = dot(r, z); hist = [np.linalg.norm(r) / bn]
    for _ in range(max_it):
        Ap = apply_A(L.mesh, p, L.m, L.a, L.C)
        alpha = rz / dot(p, Ap); x = x + alpha * p; r = r - alpha * Ap
        hist.append(np.linalg.norm(r) / bn)
        if hist[-1] < tol:
            break
        z = precond(levels, r, nu, omega, coarse_sweeps); rz_new = dot(r, z)
        p = z + (rz_new / rz) * p; rz = rz_new
    return x, hist


def bicgstab(levels, f, x, tol, max_it, nu, omega, coarse_sweeps):
    L = levels[0]; bn = np.linalg.norm(f)
    r = f - apply_A(L.mesh, x, L.m, L.a, L.C); r0 = r.copy(); rho = alpha = w = 1.0
    v = np.zeros_like(f); p = np.zeros_like(f); hist = [np.linalg.norm(r) / bn]
    for _ in range(max_it):
        rho_new = dot(r0, r); beta = (rho_new / rho) * (alpha / w); rho = rho_new
        p = r + beta * (p - w * v)
        ph = precond(levels, p, nu, omega, coarse_sweeps); v = apply_A(L.mesh, ph, L.m, L.a, L.C)
        alpha = rho / dot(r0, v); s_ = r - alpha * v
        sh = precond(levels, s_, nu, omega, coarse_sweeps); t = apply_A(L.mesh, sh, L.m, L.a, L.C)
        w = dot(t, s_) / dot(t, t); x = x + alpha * ph + w * sh; r = s_ - w * t
        hist.append(np.linalg.norm(r) / bn)
        if hist[-1] < tol:
            break
    return x, hist


def rel_resid(L, v, f):
    return np.linalg.norm(f - apply_A(L.mesh, v, L.m, L.a, L.C)) / max(np.linalg.norm(f), 1e-300)


def main(fine_dir, coarse_dirs):
    mesh = Mesh(os.path.join(fine_dir, "solve_dump"))
    co = fine_coefficients(mesh, os.path.join(fine_dir, "solve_dump"))
    levels = [Level(mesh, co["m"], co["a"], co["C"])]
    for d in coarse_dirs:
        levels.append(coarsen(levels[-1], Mesh(os.path.join(d, "solve_dump"))))
        if TRANSFER == "bilinear":
            levels[-1].P, levels[-1].R = bilinear_P(levels[-2], levels[-1])
    f = co["f"]
    L0 = levels[0]
    print("order %d  cells %d  land %.1f%%  levels %d" % (mesh.meta["order"], mesh.N, 100 * L0.m.mean(), len(levels)))
    print("  GPU PT velocity: rel resid %.2e (GPU said %.2e after %d iters)"
          % (rel_resid(L0, co["vel_pt"], f), mesh.meta["pt_rel_resid"], mesh.meta["pt_iters"]))
    for name, solver in (("BiCGStab", bicgstab),):
        t0 = time.time()
        v, hist = solver(levels, f, np.zeros_like(f), 1e-6, 40, 2, 0.9, 60)
        k3 = next((i for i, h in enumerate(hist) if h < 1e-3), None)
        print("  %-8s V(2,2) precond: iters to 1e-3 = %s, to 1e-6 = %s  (%.1fs)  final %.1e"
              % (name, k3, len(hist) - 1 if hist[-1] < 1e-6 else None, time.time() - t0, hist[-1]))
    return dict(order=mesh.meta["order"], v=v, co=co, mesh=mesh, levels=levels)


if __name__ == "__main__":
    TRANSFER = os.environ.get("MG_TRANSFER", "bilinear")
    print("transfer:", TRANSFER)
    main(sys.argv[1], sys.argv[2:])
