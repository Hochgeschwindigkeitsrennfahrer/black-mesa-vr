#!/usr/bin/env python3
"""Gun outline for the VR wall check (src/vr_gun_collision.cpp, kGunShapes).

Poses each v_<weapon>.mdl at its idle (as tools/vm_autopose_ref.py), skins the vertices of the gun bodypart only
(not "arms"), and fits a few swept-box segments to them in model space (x forward, y left, z up, model units).
The engine traces only world-axis boxes; a cube of half size r swept from a to b contains the capsule (a, b, r) at
any gun angle, so the fit covers the vertices with capsules: a spine along the barrel, then one capsule per biggest
uncovered part (grip, magazine, pump, stock) until <1% of the vertices stick out.

    python3 -I tools/gun_collision_shape.py DIR             # DIR holds models/weapons/v_*.mdl + .vvd
    python3 -I tools/gun_collision_shape.py DIR --cpp       # a first kGunShapes table (the shipped one is thinner, by hand)
    python3 -I tools/gun_collision_shape.py DIR --check     # score the shipped kGunShapes against the meshes
    python3 -I tools/gun_collision_shape.py DIR --slices W  # x-slices of one weapon (fitting by eye)
    python3 -I tools/gun_collision_shape.py DIR --parts N   # capsules per gun (default 2: barrel + grip/magazine)
    python3 -I tools/gun_collision_shape.py DIR --crowbar   # check kCrowbarParts (vr_gun_collision.cpp) against the mesh

The crowbar has thin parts written by hand instead, which follow its mesh (needs the .dx90.vtx too).
"""
import os
import re
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mdl_anim import Model, mul, xform  # noqa: E402
from vm_autopose_ref import WEAPONS, idle_seq, attachments  # noqa: E402

SLICE = 2.0        # model units per x-slice
MIN_PTS = 6        # slices with fewer vertices are ignored (stray bits)


def gun_points(m):
    """Posed (idle) model-space positions of the gun bodypart's vertices."""
    vvd = open(m.path[:-4] + '.vvd', 'rb').read()
    VI = lambda o: struct.unpack_from('<i', vvd, o)[0]
    nfix, fixs, vds = VI(48), VI(52), VI(56)
    order = None
    if nfix:
        order = []
        for k in range(nfix):
            lod, src, num = struct.unpack_from('<3i', vvd, fixs + k * 12)
            if lod >= 0:
                order.extend(range(src, src + num))
    P = m.pose(idle_seq(m), 0.0)
    skin = [mul(P[k], b['poseToBone']) for k, b in enumerate(m.bones)]
    d, I = m.d, m.I
    pts = []
    for bp in m.bodyparts:
        if bp['name'].lower() == 'arms':
            continue
        o = bp['ofs']
        mi = I(o + 12)
        # First model of the bodypart = the default body.
        mo = o + mi
        nverts, vidx = I(mo + 80), I(mo + 84)
        for q in range(vidx // 48, vidx // 48 + nverts):
            vq = order[q] if order else q
            vo = vds + vq * 48
            w = struct.unpack_from('<3f', vvd, vo)
            bb = struct.unpack_from('<3B', vvd, vo + 12)
            n = vvd[vo + 15]
            v = struct.unpack_from('<3f', vvd, vo + 16)
            acc = [0.0, 0.0, 0.0]
            tw = 0.0
            for k in range(n):
                if w[k] <= 0:
                    continue
                p = xform(skin[bb[k]], v)
                for i in range(3):
                    acc[i] += p[i] * w[k]
                tw += w[k]
            if tw > 0:
                pts.append(tuple(a / tw for a in acc))
    return pts


def slices(pts):
    lo = min(p[0] for p in pts)
    out = {}
    for p in pts:
        out.setdefault(int((p[0] - lo) // SLICE), []).append(p)
    res = []
    for k in sorted(out):
        s = out[k]
        if len(s) < MIN_PTS:
            continue
        res.append((lo + k * SLICE, lo + (k + 1) * SLICE,
                    min(p[1] for p in s), max(p[1] for p in s), min(p[2] for p in s), max(p[2] for p in s), len(s)))
    return res


def seg_dist(P, a, b):
    """Euclidean distance of points P (N x 3) to segment a-b."""
    d = b - a
    L2 = float(d @ d)
    t = np.zeros(len(P)) if L2 < 1e-9 else np.clip((P - a) @ d / L2, 0.0, 1.0)
    return np.linalg.norm(P - (a + t[:, None] * d), axis=1)


def union_excess(P, caps):
    """Per point: how far outside the nearest capsule (<= 0 = inside)."""
    ex = np.full(len(P), np.inf)
    for a, b, r in caps:
        ex = np.minimum(ex, seg_dist(P, np.array(a), np.array(b)) - r)
    return ex


def clusters(P, cell=2.0):
    """Connected groups of points on a grid (26-neighbour), largest first."""
    keys = [tuple(k) for k in np.floor(P / cell).astype(int)]
    cells = {}
    for i, k in enumerate(keys):
        cells.setdefault(k, []).append(i)
    seen, out = set(), []
    for k in cells:
        if k in seen:
            continue
        stack, grp = [k], []
        seen.add(k)
        while stack:
            c = stack.pop()
            grp.extend(cells[c])
            for dx in (-1, 0, 1):
                for dy in (-1, 0, 1):
                    for dz in (-1, 0, 1):
                        n = (c[0] + dx, c[1] + dy, c[2] + dz)
                        if n in cells and n not in seen:
                            seen.add(n)
                            stack.append(n)
        out.append(np.array(grp))
    return sorted(out, key=len, reverse=True)


def capsule_for(Q, r_max):
    """Capsule along the principal axis of Q: radius = 95th percentile distance to the axis (clamped), ends at the
    2nd / 98th percentile projections pulled in by the radius."""
    c = Q.mean(axis=0)
    _, _, vt = np.linalg.svd(Q - c, full_matrices=False)
    ax = vt[0]
    t = (Q - c) @ ax
    perp = np.linalg.norm((Q - c) - t[:, None] * ax, axis=1)
    r = float(np.clip(np.percentile(perp, 95), 1.0, r_max))
    t0, t1 = np.percentile(t, 2), np.percentile(t, 98)
    if t1 - t0 > 2 * r:
        t0, t1 = t0 + r, t1 - r
    else:
        t0 = t1 = (t0 + t1) * 0.5
    return (c + ax * t0, c + ax * t1, r)


def fit(pts, r_spine=3.5, r_part=6.0, tol=0.75, max_caps=2, done=0.01):
    """Capsules (a, b, r) covering the gun: a spine along x through the front 60% (barrel), then capsules for what
    sticks out more than tol (default one: grip / magazine / pump together; user 2026-12-04: two parts per gun,
    performance over the last few %)."""
    P = np.array(pts)
    if len(P) > 8000:
        P = P[np.random.default_rng(1).choice(len(P), 8000, replace=False)]
    x0, x1 = P[:, 0].min(), P[:, 0].max()
    front = P[P[:, 0] >= x0 + (x1 - x0) * 0.4]
    yc, zc = np.median(front[:, 1]), np.median(front[:, 2])
    perp = np.hypot(front[:, 1] - yc, front[:, 2] - zc)
    r = float(np.clip(np.percentile(perp, 90), 1.0, r_spine))
    # Spine ends: the gun's x range where it is near the line, pulled in by r.
    near = P[np.hypot(P[:, 1] - yc, P[:, 2] - zc) <= r + tol]
    sx0, sx1 = (near[:, 0].min(), near[:, 0].max()) if len(near) else (x0, x1)
    caps = [(np.array([sx0 + r, yc, zc]), np.array([max(sx0 + r, sx1 - r), yc, zc]), r)]
    while len(caps) < max_caps:
        ex = union_excess(P, caps)
        out = P[ex > tol]
        if len(out) <= done * len(P):
            break
        # Last part: everything still out (grip + magazine together); before
        # that the biggest connected piece.
        grp = np.arange(len(out)) if len(caps) == max_caps - 1 else clusters(out)[0]
        if len(grp) < 10:
            break
        cap = capsule_for(out[grp], r_part)
        # A capsule that takes in under 5% of what sticks out: the rest is scattered, stop.
        if (union_excess(out, [cap]) <= tol).mean() < 0.05:
            break
        caps.append(cap)
    return [(tuple(float(v) for v in a), tuple(float(v) for v in b), float(r)) for a, b, r in caps]


def coverage(pts, caps, tol=0.75):
    P = np.array(pts)
    ex = union_excess(P, caps)
    return float((ex <= tol).mean()), float(ex.max())


# ---- the crowbar's parts against its mesh ----
VOXEL = 0.4


PARKED = ('speed_loader',)


def gun_mesh(m, keep=lambda name: name != 'arms', posed=True):
    """(vertices, triangles) of the default body of the wanted bodyparts, LOD 0, at the idle pose (or the bind pose)."""
    base = m.path[:-4]
    vvd, vtx = open(base + '.vvd', 'rb').read(), open(base + '.dx90.vtx', 'rb').read()
    VI = lambda o: struct.unpack_from('<i', vvd, o)[0]
    XI = lambda o: struct.unpack_from('<i', vtx, o)[0]
    nfix, fixs, vds = VI(48), VI(52), VI(56)
    if nfix:
        ids = []
        for k in range(nfix):
            lod, src, num = struct.unpack_from('<3i', vvd, fixs + k * 12)
            if lod >= 0:
                ids.append(np.arange(src, src + num))
        ids = np.concatenate(ids)
    else:
        ids = np.arange(VI(16))
    raw = np.frombuffer(vvd, np.uint8)[vds:vds + (int(ids.max()) + 1) * 48].reshape(-1, 48)[ids]
    w = raw[:, 0:12].copy().view('<f4').reshape(-1, 3)
    bb, nb = raw[:, 12:15], raw[:, 15]
    v = raw[:, 16:28].copy().view('<f4').reshape(-1, 3).astype(float)
    if posed:
        P = m.pose(idle_seq(m), 0.0)
        skin = np.array([np.array(mul(P[k], b['poseToBone']))[:3] for k, b in enumerate(m.bones)])
        acc, tw = np.zeros_like(v), np.zeros(len(v))
        for k in range(3):
            use = (k < nb) & (w[:, k] > 0)
            S = skin[bb[use, k]]
            acc[use] += (np.einsum('nij,nj->ni', S[:, :, :3], v[use]) + S[:, :, 3]) * w[use, k:k + 1]
            tw[use] += w[use, k]
        v = acc / np.maximum(tw, 1e-6)[:, None]
    d, I = m.d, m.I
    tris = []
    for b, bp in enumerate(m.bodyparts):
        if not keep(bp['name'].lower()):
            continue
        mm = bp['ofs'] + I(bp['ofs'] + 12)
        nmesh, meshi, mvi = I(mm + 72), I(mm + 76), I(mm + 84) // 48
        xb = XI(32) + b * 8
        xm = xb + XI(xb + 4)
        xl = xm + XI(xm + 4)
        for s in range(min(nmesh, XI(xl))):
            voff = I(mm + meshi + s * 116 + 12)
            xme = xl + XI(xl + 4) + s * 9
            nsg, sgo = XI(xme), XI(xme + 4)
            size = 25   # strip group header; 33 with the topology fields
            if nsg:
                nvt, _, ni, io = struct.unpack_from('<iiii', vtx, xme + sgo)
                if not (0 < nvt < 65536 and 0 < ni < 1 << 20 and xme + sgo + io + ni * 2 <= len(vtx)):
                    size = 33
            for g in range(nsg):
                sg = xme + sgo + g * size
                nvt, vto, ni, io = struct.unpack_from('<iiii', vtx, sg)
                orig = np.array([struct.unpack_from('<H', vtx, sg + vto + k * 9 + 4)[0] for k in range(nvt)])
                ind = np.frombuffer(vtx, '<u2', ni, sg + io)[:ni // 3 * 3]
                tris.append(mvi + voff + orig[ind].reshape(-1, 3))
    t = np.concatenate(tris)
    t = t[(t < len(v)).all(axis=1)]
    # Reload pieces the idle pose parks out of sight under the gun (the .357's speed loader).
    parked = np.array([b['name'].lower() in PARKED for b in m.bones])
    return v, t[~parked[bb[t[:, 0], 0]]]


def surface(v, t, n=60000):
    """n points spread evenly over the triangles (big flat faces have few vertices)."""
    A, B, C = v[t[:, 0]], v[t[:, 1]], v[t[:, 2]]
    area = np.linalg.norm(np.cross(B - A, C - A), axis=1)
    rng = np.random.default_rng(1)
    k = rng.choice(len(t), n, p=area / area.sum())
    r1, r2 = np.sqrt(rng.random(n))[:, None], rng.random(n)[:, None]
    return (1 - r1) * A[k] + r1 * (1 - r2) * B[k] + r1 * r2 * C[k]


def solid(S, h=VOXEL, pad=8, close=0):
    """Voxel grid of the mesh filled in: (inside mask, origin). Outside = what a flood from the corner reaches.
    close: holes up to twice this many voxels are shut first (tubes and shells that are open in the mesh)."""
    pad += close
    lo = S.min(axis=0) - pad * h
    dim = np.ceil((S.max(axis=0) - lo) / h).astype(int) + pad
    shell = np.zeros(dim, bool)
    shell[tuple(((S - lo) / h).astype(int).T)] = True
    wall = shell
    for _ in range(close):
        wall = grow(wall)
    out = np.zeros(dim, bool)
    out[0, 0, 0] = True
    while True:
        g = grow(out) & ~wall
        if (g == out).all():
            break
        out = g
    for _ in range(close):
        out = grow(out) & ~shell
    return ~out, lo


def grow(m):
    g = m.copy()
    for ax in range(3):
        a, b = [slice(None)] * 3, [slice(None)] * 3
        a[ax], b[ax] = slice(1, None), slice(None, -1)
        g[tuple(a)] |= m[tuple(b)]
        g[tuple(b)] |= m[tuple(a)]
    return g


def fine_error(S, caps):
    """(share of the surface within 0.5 of a capsule, 95 % / worst gap; 95 % / worst that a capsule sticks out)."""
    ex = np.maximum(0, union_excess(S, caps))
    rng = np.random.default_rng(3)
    over = []
    inside, lo = solid(S)
    for a, b, r in caps:
        a, b = np.array(a), np.array(b)
        u = rng.normal(size=(1500, 3))
        u /= np.linalg.norm(u, axis=1)[:, None]
        q = a + (b - a) * rng.random((1500, 1)) + u * r
        q = q[np.abs(seg_dist(q, a, b) - r) < 0.02]
        k = ((q - lo) / VOXEL).astype(int)
        ok = ((k >= 0) & (k < inside.shape)).all(axis=1)
        q = q[~ok | ~inside[tuple(np.where(ok[:, None], k, 0).T)]]
        T = S[::12]
        for i in range(0, len(q), 400):
            over.append(np.linalg.norm(q[i:i + 400, None] - T[None], axis=2).min(axis=1))
    over = np.concatenate(over) if over else np.zeros(1)
    return ((ex <= 0.5).mean(), np.percentile(ex, 95), ex.max(), np.percentile(over, 95), over.max())


# Mirror of kCrowbarParts (src/vr_gun_collision.cpp): bone crowbar_new, y z of the centreline (x ~0.05) and the half
# thickness there; the claw is the end at +z.
CROWBAR = [((2.86, -13.15), (2.05, -12.2), 0.30), ((1.95, -12.1), (1.50, -10.9), 0.40), ((1.45, -10.7), (1.57, 0.0), 0.42),
           ((1.57, 0.0), (1.67, 10.4), 0.42), ((1.67, 10.4), (1.38, 11.9), 0.42), ((1.38, 11.9), (0.62, 12.7), 0.42),
           ((0.62, 12.7), (-0.45, 12.92), 0.42), ((-0.45, 12.92), (-1.45, 12.4), 0.42), ((-1.45, 12.4), (-2.2, 11.6), 0.36),
           ((-2.2, 11.6), (-2.85, 10.85), 0.28)]


def crowbar(root):
    m = Model(os.path.join(root, 'models', 'weapons', 'v_crowbar.mdl'))
    v, t = gun_mesh(m, posed=False)
    T = np.array(m.bones[m.bone('crowbar_new')]['poseToBone'])[:3]
    S = surface(v @ T[:, :3].T + T[:, 3], t)
    new = [((0.05, *a), (0.05, *b), r) for a, b, r in CROWBAR]
    old = [((0, 1.5, -12.25), (0, 1.5, 12.25), 1.25), ((0, 1.0, 11.5), (0, -2.2, 11.0), 1.0)]
    pocket = np.array([(0.05, y, z) for y in np.arange(-2.4, 1.1, 0.1) for z in np.arange(10.4, 12.4, 0.1)])
    pocket = pocket[np.array([np.linalg.norm(S - p, axis=1).min() for p in pocket]) > 0.45]
    for name, caps in (('old', old), ('new', new)):
        e = fine_error(S, caps)
        free = (union_excess(pocket, caps) > 0).mean()
        print('%s: %d parts, surface within 0.5: %.1f%% (worst %.2f out); sticks out of the mesh: 95%% %.2f, worst %.2f;'
              ' hook pocket open: %.0f%%' % (name, len(caps), e[0] * 100, e[2], e[3], e[4], free * 100))


def shipped():
    """kGunShapes as it stands in src/vr_gun_collision.cpp: key -> capsules."""
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'vr_gun_collision.cpp')).read()
    src = src[src.index('kGunShapes[] = {'):]
    src = src[:src.index('\n    };')]
    out = {}
    for key, body in re.findall(r'\{ "(\w+)", \d+, \{(.*?)\n    \} \}', src, re.S):
        v = [[float(x) for x in re.findall(r'-?[\d.]+(?=f)', ln)] for ln in body.strip().splitlines()]
        out[key] = [(q[:3], q[3:6], q[6]) for q in v]
    return out


def check(root):
    """Per gun: share of the surface inside (+0.75), the worst point out, and the air taken in beside the gun."""
    rng = np.random.default_rng(2)
    table = shipped()
    for key, name in WEAPONS:
        if key not in table:
            continue
        S = surface(*gun_mesh(Model(os.path.join(root, 'models', 'weapons', name + '.mdl'))), 20000)
        ex = union_excess(S, table[key])
        lo, hi = S.min(axis=0) - 8, S.max(axis=0) + 8
        A = lo + (hi - lo) * rng.random((60000, 3))
        A = A[union_excess(A, table[key]) < 0]
        full, o = solid(S, h=0.5, close=1)
        k = ((A - o) / 0.5).astype(int)
        ok = ((k >= 0) & (k < full.shape)).all(axis=1)
        air = (~ok | ~full[tuple(np.where(ok[:, None], k, 0).T)]).sum() * np.prod(hi - lo) / 60000
        print('%-8s %d parts, %5.1f%% inside, worst %4.1f out, air %5.0f cubic units' % (
            key, len(table[key]), (ex <= 0.75).mean() * 100, ex.max(), air))


def main(argv):
    root = argv[1]
    if '--crowbar' in argv:
        return crowbar(root)
    if '--check' in argv:
        return check(root)
    cpp = '--cpp' in argv
    parts = int(argv[argv.index('--parts') + 1]) if '--parts' in argv else 2
    if '--slices' in argv:
        w = argv[argv.index('--slices') + 1]
        m = Model(os.path.join(root, 'models', 'weapons', 'v_%s.mdl' % w))
        pts = gun_points(m)
        for s in slices(pts):
            print('x %7.2f..%7.2f  y %7.2f..%7.2f  z %7.2f..%7.2f  n %d' % s)
        return
    for key, name in WEAPONS:
        path = os.path.join(root, 'models', 'weapons', name + '.mdl')
        if not os.path.exists(path):
            continue
        m = Model(path)
        pts = gun_points(m)
        lo = [min(p[i] for p in pts) for i in range(3)]
        hi = [max(p[i] for p in pts) for i in range(3)]
        att = attachments(m)
        segs = fit(pts, max_caps=parts)
        cov, worst = coverage(pts, segs)
        if cpp:
            print('    // %s: %d verts, %.1f%% inside (+0.75), worst %.1f units out' % (name, len(pts), cov * 100, worst))
            print('    { "%s", %d, {' % (key, len(segs)))
            for a, b, h in segs:
                print('        { { %.1ff, %.1ff, %.1ff }, { %.1ff, %.1ff, %.1ff }, %.1ff },' % (*a, *b, h))
            print('    } },')
            continue
        print('%-8s %5d verts  x %7.2f..%7.2f  y %7.2f..%7.2f  z %7.2f..%7.2f  attachments %s' % (
            key, len(pts), lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], ','.join(sorted(att))))
        print('         %d capsules, %.1f%% of vertices inside (+0.75), worst %.1f out' % (len(segs), cov * 100, worst))
        for a, b, h in segs:
            print('         cap (%6.1f %6.1f %6.1f) -> (%6.1f %6.1f %6.1f) r %.1f' % (*a, *b, h))


if __name__ == '__main__':
    main(sys.argv)
