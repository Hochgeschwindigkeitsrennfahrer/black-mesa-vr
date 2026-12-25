#!/usr/bin/env python3
# mdl_preview.py: quick untextured contact sheet of game models, straight from
# the VPKs (Black Mesa bms/ + hl2/ + installed workshop addons). One row per
# model: both sides, plus a close-up of its other body groups (door handles:
# orange) or, when it has none, of both vertical edges at mid height (handles
# built into the mesh sit at the latch edge).
#
#   python3 -I tools/mdl_preview.py OUT.png MODEL[@BODY] ...
#   python3 -I tools/mdl_preview.py OUT.png --list FILE   (lines: "<label> <model> [body]", # = comment)
#
# BODY = model index picked in every body part after the first (default 1;
# prop_door_rotating's "hardware" key: 1 = handle, 2 = push bar). Body part
# 0 uses its first non-empty model. LOD0 only, flat shading, painter's
# sorting (matplotlib): good enough to see shapes, not a renderer.
# Needs numpy + matplotlib.
import argparse, glob, os, struct, sys
import numpy as np
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
from mpl_toolkits.mplot3d.art3d import Poly3DCollection
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vpk

STEAM = os.path.expanduser('~/.local/share/Steam/steamapps')

def index(game_root, workshop):
    vpks = sorted(glob.glob(os.path.join(game_root, 'bms', '*_dir.vpk'))) \
        + sorted(glob.glob(os.path.join(game_root, 'hl2', '*_dir.vpk'))) \
        + sorted(glob.glob(os.path.join(workshop, '**', '*_dir.vpk'), recursive=True))
    idx = {}
    for p in vpks:
        try:
            ents, dirend, d = vpk.read_dir(p)
        except Exception as ex:
            print('skip', p, ex); continue
        for k in ents:
            if k.startswith('models/') and k.endswith(('.mdl', '.vvd', '.dx90.vtx')):
                idx.setdefault(k, (p, ents, dirend, d))
    return idx

def i32(b, o): return struct.unpack_from('<i', b, o)[0]

def load(idx, model, body=1):
    """Vertices (n,3), triangles (m,3), body part per triangle (m,)."""
    def rd(n):
        p, ents, dirend, d = idx[n]
        return vpk.get(p, ents, dirend, d, n)
    base = model[:-4]
    mdl, vvd, vtx = rd(model), rd(base + '.vvd'), rd(base + '.dx90.vtx')
    # VVD: LOD0 vertices (through the fixup table when there is one); 48-byte vertex, position at +16.
    nfix, fixofs, vdat = i32(vvd, 48), i32(vvd, 52), i32(vvd, 56)
    pos = lambda i: struct.unpack_from('<3f', vvd, vdat + i * 48 + 16)
    if nfix:
        ids = []
        for f in range(nfix):
            lod, src, n = struct.unpack_from('<iii', vvd, fixofs + f * 12)
            if lod >= 0: ids += range(src, src + n)
    else:
        ids = range(i32(vvd, 16))
    verts = np.array([pos(i) for i in ids])
    # MDL (studiohdr numbodyparts @232): bodypart 16 B, model 148 B, mesh 116 B.
    nbp, bpi = i32(mdl, 232), i32(mdl, 236)
    vbp, vbpo = i32(vtx, 28), i32(vtx, 32)   # VTX v7 header
    tris, part = [], []
    for b in range(min(nbp, vbp)):
        mb = bpi + b * 16; nmod, modi = i32(mdl, mb + 4), i32(mdl, mb + 12)
        xb = vbpo + b * 8; xnm, xmo = i32(vtx, xb), i32(vtx, xb + 4)
        nonempty = [k for k in range(min(nmod, xnm)) if i32(mdl, mb + modi + k * 148 + 72) > 0]
        if not nonempty: continue
        m = body if (b > 0 and body in nonempty) else nonempty[0]
        mm = mb + modi + m * 148
        nmesh, meshi, mvi = i32(mdl, mm + 72), i32(mdl, mm + 76), i32(mdl, mm + 84) // 48
        xm = xb + xmo + m * 8
        xl = xm + i32(vtx, xm + 4)                    # LOD0
        xnmesh, xmesho = i32(vtx, xl), i32(vtx, xl + 4)
        for s in range(min(nmesh, xnmesh)):
            voff = i32(mdl, mm + meshi + s * 116 + 12)
            xme = xl + xmesho + s * 9
            nsg, sgo = i32(vtx, xme), i32(vtx, xme + 4)
            sgsize = 25   # strip group header; 33 on engines with topology fields
            if nsg:
                nvt, vto, ni, io = struct.unpack_from('<iiii', vtx, xme + sgo)
                if not (0 < nvt < 65536 and 0 < ni < 1 << 20 and xme + sgo + io + ni * 2 <= len(vtx)):
                    sgsize = 33
            for g in range(nsg):
                sg = xme + sgo + g * sgsize
                nvt, vto, ni, io = struct.unpack_from('<iiii', vtx, sg)
                orig = [struct.unpack_from('<H', vtx, sg + vto + k * 9 + 4)[0] for k in range(nvt)]
                ind = struct.unpack_from('<%dH' % ni, vtx, sg + io)
                for t in range(0, ni - 2, 3):   # triangle lists
                    tri = [mvi + voff + orig[ind[t + j]] for j in range(3)]
                    if max(tri) < len(verts):
                        tris.append(tri); part.append(b)
    return verts, np.array(tris), np.array(part)

def draw(ax, v, t, part, elev, azim, title, box=None):
    P = v[t]
    n = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]); n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-9
    e, a = np.radians(elev), np.radians(azim)
    view = np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)])
    light = view * 0.7 + np.array([0, 0, 0.7]); light /= np.linalg.norm(light)
    sh = 0.25 + 0.75 * np.abs(n @ light)
    keep = np.ones(len(P), bool)
    if box is not None:
        keep = np.all((P.min(1) <= box[1]) & (P.max(1) >= box[0]), axis=1)
    col = np.where((part > 0)[:, None], np.c_[sh * 1.0, sh * 0.55, sh * 0.1], np.c_[sh * 0.8, sh * 0.8, sh * 0.85])
    ax.add_collection3d(Poly3DCollection(P[keep], facecolors=col[keep], edgecolors='none'))
    lo, hi = box if box is not None else (v.min(0), v.max(0)); c = (lo + hi) / 2; r = (hi - lo).max() / 2
    ax.set_xlim(c[0] - r, c[0] + r); ax.set_ylim(c[1] - r, c[1] + r); ax.set_zlim(c[2] - r, c[2] + r)
    ax.set_box_aspect((1, 1, 1)); ax.view_init(elev, azim); ax.set_proj_type('ortho'); ax.axis('off')
    ax.set_title(title, fontsize=9)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('models', nargs='*', help='MODEL[@BODY]')
    ap.add_argument('--list', help='file with "<label> <model> [body]" lines')
    ap.add_argument('--game-root', default=os.path.join(STEAM, 'common', 'Black Mesa'))
    ap.add_argument('--workshop', default=os.path.join(STEAM, 'workshop', 'content', '362890'))
    a = ap.parse_args()
    rows = []   # (label, model, body)
    for s in a.models:
        m, _, b = s.partition('@'); rows.append(('', m.lower(), int(b or 1)))
    if a.list:
        for l in open(a.list):
            f = l.split()
            if f and not f[0].startswith('#'):
                rows.append((f[0], f[1].lower(), int(f[2]) if len(f) > 2 else 1))
    if not rows: ap.error('no models')
    idx = index(a.game_root, a.workshop)
    fig = plt.figure(figsize=(16, 5 * len(rows)))
    for i, (label, m, body) in enumerate(rows):
        try:
            v, t, part = load(idx, m, body)
        except Exception as ex:
            print('FAIL', m, repr(ex)); continue
        print('%s: %d verts, %d tris' % (m, len(v), len(t)))
        ext = v.max(0) - v.min(0); face = 0 if ext[0] < ext[1] else 90   # face the thin axis
        hv = v[t[part > 0].ravel()] if (part > 0).any() else None
        head = '%d. %s  body %d' % (i + 1, m.replace('models/', ''), body) + ('  (%s)' % label if label else '')
        for j, az in enumerate((face + 30, face + 210)):
            draw(fig.add_subplot(len(rows), 4, i * 4 + j + 1, projection='3d'), v, t, part, 8, az, head if j == 0 else 'other side')
            if hv is None:
                # No handle body part: handles are built into the mesh, at an edge
                # (a door's latch side). Close-up of the long horizontal axis' edge j,
                # mid height, seen from the side that shows it.
                lo, hi = v.min(0), v.max(0); c = (lo + hi) / 2
                long = 1 if face == 0 else 0
                c[long] = (lo, hi)[j][long]
                box = (c - np.array([14, 14, 24]), c + np.array([14, 14, 24]))
                title = 'close-up: %s edge' % ('min', 'max')[j]
            else:
                box = (hv.min(0) - 3, hv.max(0) + 3); title = 'close-up'
            draw(fig.add_subplot(len(rows), 4, i * 4 + j + 3, projection='3d'), v, t, part, 8, az, title, box)
    plt.tight_layout(); plt.savefig(a.out, dpi=80)
    print('wrote', a.out)

if __name__ == '__main__':
    main()
