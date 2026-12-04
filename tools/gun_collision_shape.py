#!/usr/bin/env python3
"""Gun outline for the VR wall check (src/vr_gun_collision.cpp, kGunShapes).

Poses each v_<weapon>.mdl at its idle (as tools/vm_autopose_ref.py), skins the vertices of the gun bodypart only
(not "arms"), and fits a few swept-box segments to them in model space (x forward, y left, z up, model units).
The engine traces only world-axis boxes; a cube of half size r swept from a to b contains the capsule (a, b, r) at
any gun angle, so the fit covers the vertices with capsules: a spine along the barrel, then one capsule per biggest
uncovered part (grip, magazine, pump, stock) until <1% of the vertices stick out.

    python3 -I tools/gun_collision_shape.py DIR             # DIR holds models/weapons/v_*.mdl + .vvd
    python3 -I tools/gun_collision_shape.py DIR --cpp       # kGunShapes table
    python3 -I tools/gun_collision_shape.py DIR --slices W  # x-slices of one weapon (fitting by eye)
    python3 -I tools/gun_collision_shape.py DIR --parts N   # capsules per gun (default 2: barrel + grip/magazine)
"""
import os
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


def main(argv):
    root = argv[1]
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
