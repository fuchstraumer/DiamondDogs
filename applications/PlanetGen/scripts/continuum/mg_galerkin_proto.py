"""Galerkin multigrid prototype for the sphere velocity solve (float64).

Usage: python mg_galerkin_proto.py <fine dump dir> <coarser dump dirs, one per order, down to order 1>
Each dir holds solve_dump/ from PlanetContinuumSphere --dump-solve-step=N; only the fine one needs a real state.

Probes the exact operator of mg_sphere_proto.py into a sparse matrix (distance-2 colouring), builds
A_{k+1} = P^T A_k P with the bilinear prolongation, and runs BiCGStab preconditioned with a V(2,2) cycle: block
Jacobi on every level, a direct solve on the coarsest. The GPU does the same with 2x2 blocks in tangent frames
(continuum/README.md, "Velocity Solver"); here the vectors are 3D, and a penalty on the normal direction makes the
blocks invertible without changing the tangent solution.
"""
import os
import sys
import time

import numpy as np
import scipy.sparse as sp

import mg_sphere_proto as P

P.TRANSFER = "bilinear"


def probe_matrix(mesh, m, a, C):
    n = mesh.N
    rows = np.repeat(np.arange(n), 5)
    cols = np.concatenate([np.arange(n)[:, None], mesh.nb], axis=1).reshape(-1)
    a1 = sp.csr_matrix((np.ones(rows.size), (rows, cols)), shape=(n, n))
    a2 = (a1 @ a1).tocsr()
    a2.data[:] = 1
    a4 = (a2 @ a2).tocsr()
    colour = -np.ones(n, dtype=np.int64)

    for i in range(n):
        used = set(colour[a4.indices[a4.indptr[i]:a4.indptr[i + 1]]].tolist())
        c = 0

        while c in used:
            c += 1

        colour[i] = c

    pattern = a2.tocoo()
    vals, rr, cc = [], [], []

    for c in range(colour.max() + 1):
        for k in range(3):
            e = np.zeros((n, 3))
            e[colour == c, k] = 1.0
            y = P.apply_A(mesh, e, m, a, C)
            hit = colour[pattern.col] == c
            j = pattern.row[hit]
            i = pattern.col[hit]

            for l in range(3):
                rr.append(3 * j + l)
                cc.append(3 * i + k)
                vals.append(y[j, l])

    A = sp.csr_matrix((np.concatenate(vals), (np.concatenate(rr), np.concatenate(cc))), shape=(3 * n, 3 * n))
    diag_scale = np.array([np.abs(A.diagonal()[3 * i:3 * i + 3]).mean() if m[i] > 0 else 1.0 for i in range(n)])
    normal = sp.block_diag([sp.csr_matrix(np.outer(mesh.r[i], mesh.r[i]) * diag_scale[i]) for i in range(n)])
    return (A + normal + sp.diags(np.repeat(1.0 - m, 3))).tocsr(), colour.max() + 1


def block_inverse(Ak):
    n = Ak.shape[0] // 3
    D = np.zeros((n, 3, 3))
    coo = Ak.tocoo()
    same = (coo.row // 3) == (coo.col // 3)
    D[coo.row[same] // 3, coo.row[same] % 3, coo.col[same] % 3] = coo.data[same]
    return np.linalg.inv(D + 1e-30 * np.eye(3))


def main(fine, coarse, omega):
    d = os.path.join(fine, "solve_dump")
    mesh = P.Mesh(d)
    co = P.fine_coefficients(mesh, d)
    t0 = time.time()
    A0, colours = probe_matrix(mesh, co["m"], co["a"], co["C"])
    levels = [P.Level(mesh, co["m"], co["a"], co["C"])]

    for cd in coarse:
        levels.append(P.coarsen(levels[-1], P.Mesh(os.path.join(cd, "solve_dump"))))
        levels[-1].P, levels[-1].R = P.bilinear_P(levels[-2], levels[-1])

    Am, Pm = [A0], []

    for L in levels[1:]:
        P3 = sp.kron(L.P, sp.eye(3), format="csr")
        Pm.append(P3)
        Ac = (P3.T @ Am[-1] @ P3).tocsr()
        empty = np.asarray(abs(Ac).sum(axis=1)).ravel() == 0
        Am.append((Ac + sp.diags(empty.astype(float))).tocsr())

    Dinv = [block_inverse(Ak) for Ak in Am]
    coarsest = Am[-1].toarray()
    print(f"order {mesh.meta['order']}, {colours} colours, {len(Am)} levels, setup {time.time() - t0:.0f}s", flush=True)

    def smooth(k, x, b):
        for _ in range(2):
            r = (b - Am[k] @ x).reshape(-1, 3)
            x = x + omega * np.einsum("nij,nj->ni", Dinv[k], r).reshape(-1)

        return x

    def vcycle(k, b):
        if k == len(Am) - 1:
            return np.linalg.solve(coarsest, b)

        x = smooth(k, np.zeros_like(b), b)
        x = x + Pm[k] @ vcycle(k + 1, Pm[k].T @ (b - Am[k] @ x))
        return smooth(k, x, b)

    b = co["f"].reshape(-1)
    x = np.zeros_like(b)
    r = b.copy()
    r0 = r.copy()
    rho = alpha = w = 1.0
    v = np.zeros_like(b)
    p = np.zeros_like(b)
    hist = [1.0]

    for _ in range(80):
        rho_new = r0 @ r
        beta = (rho_new / rho) * (alpha / w)
        rho = rho_new
        p = r + beta * (p - w * v)
        ph = vcycle(0, p)
        v = A0 @ ph
        alpha = rho / (r0 @ v)
        s = r - alpha * v
        sh = vcycle(0, s)
        t = A0 @ sh
        w = (t @ s) / (t @ t)
        x = x + alpha * ph + w * sh
        r = s - w * t
        hist.append(np.linalg.norm(r) / np.linalg.norm(b))

        if hist[-1] < 1e-3:
            break

    vel = P.proj(x.reshape(-1, 3), mesh.r) * co["m"][:, None]
    print(f"block Jacobi {omega}: {len(hist) - 1} iterations, true relative residual "
          f"{P.rel_resid(levels[0], vel, co['f']):.1e}, largest {max(hist):.1e}")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2:], 0.5)
