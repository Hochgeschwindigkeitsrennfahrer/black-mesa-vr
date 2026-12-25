#!/usr/bin/env python3
"""Bake the glove cuff rings of Juniez's Classic Weapons Pack into src/vr_classic_cuff.h.

The pack (Workshop 2332773947) draws its glove (material ld_hands_mat) open at
the wrist: the HEV armour (ld_hands_metal, on HEV_Forearm_R/L) closed it, and
the mod folds that armour away with the forearm. The open edge of each glove
is one 26-vertex ring, weighted half to the wrist and half to HEV_Forearm
(every v_*_classic.mdl but the .357, whose right arm is rigid on R_Wrist).
The mod fans that ring into a cap and skins it like the glove
(BmHands::ClassicCuffCaps), so the hand is closed where the glove ends
(user 2026-12-06: left wrist open, the right a black disc beside it).

usage: python3 -I tools/bake_classic_cuff.py <v_mp5_classic.mdl> [out.h]
(the .mdl/.vvd/.dx90.vtx from the pack's 0_classic_weapons_pack.vpk: tools/vpk.py)
"""
import collections
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mdl_anim as ma  # noqa: E402


def arms_triangles(model, vvd, vtx):
    """Triangles of the "arms" bodypart's selected model 0, LOD 0: [(v0, v1, v2)] with
    v = (pos, ((bone, weight), ...)), Source winding."""
    I = model.I
    VI = lambda o: struct.unpack_from('<i', vvd, o)[0]
    XI = lambda o: struct.unpack_from('<i', vtx, o)[0]
    nfix, fixs, vds = VI(48), VI(52), VI(56)
    order = None
    if nfix:
        order = []
        for k in range(nfix):
            lod, src, num = struct.unpack_from('<3i', vvd, fixs + k * 12)
            if lod >= 0:
                order.extend(range(src, src + num))
    bpo_x = XI(32)
    for bpi, bp in enumerate(model.bodyparts):
        if bp['name'].lower() != 'arms':
            continue
        o = bp['ofs']
        mo = o + I(o + 12)                  # model 0
        nmesh, meshidx, vidx = I(mo + 72), I(mo + 76), I(mo + 84)
        base = vidx // 48
        bx = bpo_x + bpi * 8
        mx = bx + XI(bx + 4)
        lx = mx + XI(mx + 4)
        mesho = XI(lx + 4)
        tris = []

        def vert(q):
            vq = order[q] if order else q
            vv = vds + vq * 48
            w = struct.unpack_from('<3f', vvd, vv)
            b = struct.unpack_from('<3B', vvd, vv + 12)
            n = vvd[vv + 15]
            pos = struct.unpack_from('<3f', vvd, vv + 16)
            return (pos, tuple((model.bones[b[k]]['name'], w[k]) for k in range(n) if w[k] > 0))

        for me in range(nmesh):
            vofs = I(o + I(o + 12) + meshidx + me * 116 + 12)
            mx2 = lx + mesho + me * 9
            nsg, sgo = XI(mx2), XI(mx2 + 4)
            for g in range(nsg):
                sg = mx2 + sgo + g * 25
                nv, vo, ni, io = struct.unpack_from('<4i', vtx, sg)
                ids = []
                for t in range(ni):
                    vi = struct.unpack_from('<H', vtx, sg + io + 2 * t)[0]
                    ids.append(base + vofs + struct.unpack_from('<H', vtx, sg + vo + vi * 9 + 4)[0])
                for t in range(0, len(ids) - 2, 3):
                    tris.append((me, vert(ids[t]), vert(ids[t + 1]), vert(ids[t + 2])))
        return tris
    raise SystemExit('no arms bodypart')


def rings(tris, side):
    """Open edge loops of the glove (mesh 1) touching <side>_Wrist and HEV_Forearm_<side>,
    ordered as the triangles run (edge a -> b)."""
    key = lambda p: tuple(round(x, 3) for x in p)
    edges = collections.Counter()
    directed = {}
    info = {}
    for me, *vs in tris:
        if me != 1:
            continue
        for e in range(3):
            a, b = vs[e], vs[(e + 1) % 3]
            ka, kb = key(a[0]), key(b[0])
            if ka == kb:
                continue
            edges[frozenset((ka, kb))] += 1
            directed[(ka, kb)] = True
            info[ka], info[kb] = a, b
    nxt = {}
    for (ka, kb) in directed:
        if edges[frozenset((ka, kb))] == 1:
            nxt[ka] = kb
    out = []
    seen = set()
    for s in nxt:
        if s in seen:
            continue
        loop, at = [], s
        while at in nxt and at not in seen:
            seen.add(at)
            loop.append(at)
            at = nxt[at]
        if at != s:
            continue
        names = {n for k in loop for n, w in info[k][1]}
        if side + '_Wrist' in names and 'HEV_Forearm_' + side in names and len(loop) >= 8:
            out.append([info[k] for k in loop])
    return out


def rows(m):
    return ', '.join('%.5ff' % m[r][c] for r in range(3) for c in range(4))


def main(argv):
    path = argv[1]
    out = argv[2] if len(argv) > 2 else os.path.join(os.path.dirname(__file__), '..', 'src', 'vr_classic_cuff.h')
    model = ma.Model(path)
    tris = arms_triangles(model, open(path[:-4] + '.vvd', 'rb').read(), open(path[:-4] + '.dx90.vtx', 'rb').read())
    bind = model.bind()
    body = []
    for si, side in enumerate('LR'):
        rs = rings(tris, side)
        if len(rs) != 1:
            raise SystemExit('%s: %d cuff rings, expected 1' % (side, len(rs)))
        ring = rs[0]
        ws = collections.Counter(tuple(sorted(v[1])) for v in ring)
        print(side, len(ring), 'vertices, weights', ws.most_common(2))
        wrist = side + '_Wrist'
        wrist_w = sum(dict(v[1]).get(wrist, 0.0) for v in ring) / len(ring)
        other = {n for v in ring for n, w in v[1]} - {wrist}
        if other != {'HEV_Forearm_' + side}:
            raise SystemExit('%s ring weighted to %s' % (side, sorted(other)))
        body.append('        { // %s\n            %.3ff, // wrist weight (rest: HEV_Forearm_%s)\n' % (side, wrist_w, side))
        body.append('            { %s },\n' % rows(bind[model.bone(wrist)]))
        body.append('            { %s },\n' % rows(bind[model.bone('HEV_Forearm_' + side)]))
        body.append('            {\n')
        for v in ring:
            body.append('                { %.4ff, %.4ff, %.4ff },\n' % v[0])
        body.append('            },\n        },\n')
        n = len(ring)
    with open(out, 'w', newline='\n') as f:
        f.write('// Generated by tools/bake_classic_cuff.py from %s. Do not edit.\n' % os.path.basename(path))
        f.write('// Glove cuff ring of each hand of Juniez\'s Classic Weapons Pack (open edge of\n')
        f.write('// ld_hands_mat, model bind space, model units, in triangle order) with the\n')
        f.write('// bind matrices (3x4 rows) of the two bones it is skinned to.\n')
        f.write('#pragma once\n\nnamespace ClassicCuff\n{\n')
        f.write('    inline constexpr int kRing = %d;\n' % n)
        f.write('    struct Side { float wristWeight; float wristBind[12]; float hevBind[12]; float ring[kRing][3]; };\n')
        f.write('    inline constexpr Side kSides[2] = {\n')
        f.write(''.join(body))
        f.write('    };\n}\n')
    print('->', out)


if __name__ == '__main__':
    main(sys.argv)
