#!/usr/bin/env python3
"""Find the Black Mesa shotgun's handle and ejection-port slide in v_shotgun's .vtx (src/vr_shotgun_bolt_patch.cpp).

Both are separate mesh islands skinned to bone_gun (no stock clip moves them). The mod moves them with the pump
by giving their .vtx vertices bone_breach's hardware bone id at load (LoadModel hook). This prints the strip-group
vertex index ranges and the checks the C++ table needs.

    python3 -I tools/shotgun_bolt_verts.py MODELS_DIR/v_shotgun.mdl     # needs .vvd and .dx90.vtx beside it
    (extract with: python3 -I tools/vpk.py ".../bms/bms_models_dir.vpk" models/weapons/v_shotgun.mdl,... OUTDIR)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mdl_anim as ma  # noqa: E402

# Islands kept: bone_gun-only triangles whose box (bone_gun frame, model units) lies inside this one: the slide
# (x 5.52..10.55) and the handle on its stem (x 9.02..9.57, z up to 1.65), right side of the receiver.
BOX_LO = (5.0, -1.0, -0.7)
BOX_HI = (11.0, 0.7, 1.7)


def main(path):
    m = ma.Model(path)
    vvd = open(path[:-4] + '.vvd', 'rb').read()
    vtx = open(path[:-4] + '.dx90.vtx', 'rb').read()
    I = lambda b, o: struct.unpack_from('<i', b, o)[0]  # noqa: E731
    nfix, fixs, vds = I(vvd, 48), I(vvd, 52), I(vvd, 56)
    order = []
    for k in range(nfix):
        lod, src, num = struct.unpack_from('<3i', vvd, fixs + k * 12)
        if lod >= 0:
            order.extend(range(src, src + num))

    def vert(q):
        o = vds + (order[q] if order else q) * 48
        w = struct.unpack_from('<3f', vvd, o)
        bb = struct.unpack_from('<3B', vvd, o + 12)
        return struct.unpack_from('<3f', vvd, o + 16), {bb[k] for k in range(vvd[o + 15]) if w[k] > 0}

    # .vtx: body part 0, model 0, LOD 0, mesh 0, strip group 0 (the gun: one strip, hardware skinned).
    bpo = I(vtx, 32)
    mdlbp = m.bodyparts[0]
    mo = mdlbp['ofs'] + m.I(mdlbp['ofs'] + 12)
    vidx, meshidx = m.I(mo + 84), m.I(mo + 76)
    vmodel = bpo + I(vtx, bpo + 4)
    vlod = vmodel + I(vtx, vmodel + 4)
    mh = vlod + I(vtx, vlod + 4)
    sg = mh + I(vtx, mh + 4)
    nv, vo, ni, io, ns, so = struct.unpack_from('<6i', vtx, sg)
    st = sg + so
    nbsc, bsco = struct.unpack_from('<2i', vtx, st + 19)
    bsc = [struct.unpack_from('<2i', vtx, st + bsco + q * 8) for q in range(nbsc)]
    voff = m.I(mo + meshidx + 12)
    gidx = [vidx // 48 + voff + struct.unpack_from('<H', vtx, sg + vo + k * 9 + 4)[0] for k in range(nv)]
    idx = struct.unpack_from('<%dH' % ni, vtx, sg + io)

    gun, breach = m.bone('bone_gun'), m.bone('bone_breach')
    ginv = ma.inv(m.bind()[gun])
    parent = {}

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    tris = []
    for t in range(0, ni, 3):
        ks = [idx[t + j] for j in range(3)]
        bones = set()
        for k in ks:
            bones |= vert(gidx[k])[1]
        if bones != {gun}:
            continue
        keys = []
        for k in ks:
            p = ma.xform(ginv, vert(gidx[k])[0])
            keys.append(tuple(round(c, 3) for c in p))
            parent.setdefault(keys[-1], keys[-1])
        parent[find(keys[0])] = find(keys[1])
        parent[find(keys[1])] = find(keys[2])
        tris.append((keys, ks))
    isl = {}
    for keys, ks in tris:
        d = isl.setdefault(find(keys[0]), {'n': 0, 'lo': [1e9] * 3, 'hi': [-1e9] * 3, 'v': set()})
        d['n'] += 1
        d['v'] |= set(ks)
        for key in keys:
            for i in range(3):
                d['lo'][i] = min(d['lo'][i], key[i])
                d['hi'][i] = max(d['hi'][i], key[i])
    sel = set()
    for d in isl.values():
        if all(BOX_LO[i] <= d['lo'][i] and d['hi'][i] <= BOX_HI[i] for i in range(3)) and d['n'] > 20:
            print('island: %d tris, %d verts, x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f' % (
                d['n'], len(d['v']), d['lo'][0], d['hi'][0], d['lo'][1], d['hi'][1], d['lo'][2], d['hi'][2]))
            sel |= d['v']
    mixed = sum(1 for t in range(0, ni, 3) if 0 < sum(idx[t + j] in sel for j in range(3)) < 3)
    ranges = []
    for k in sorted(sel):
        if ranges and ranges[-1][1] == k - 1:
            ranges[-1][1] = k
        else:
            ranges.append([k, k])
    hw = {b: h for h, b in bsc}
    print('mdl checksum %#010x, strip group verts %d, flags %#x, bone states %s, triangles mixing in/out %d' % (
        m.I(8) & 0xffffffff, nv, vtx[sg + 24], [(h, m.bones[b]['name']) for h, b in bsc], mixed))
    print('vertices %d, hw id bone_gun %d -> bone_breach %d' % (len(sel), hw[gun], hw[breach]))
    print('    static constexpr VertRange kRanges[] = {')
    print('\n'.join('        { %d, %d },' % (a, b) for a, b in ranges))
    print('    };')


if __name__ == '__main__':
    main(sys.argv[1])
